// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/capture/video/ohos/video_capture_device_ohos.h"

#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <native_window/graphic_error_code.h>
#include <ohcamera/camera.h>
#include <ohcamera/camera_device.h>
#include <ohcamera/camera_input.h>
#include <ohcamera/camera_manager.h>
#include <ohcamera/capture_session.h>
#include <ohcamera/preview_output.h>
#include <window_manager/oh_display_info.h>
#include <window_manager/oh_display_manager.h>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/stringprintf.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "media/base/video_frame.h"
#include "media/capture/mojom/image_capture_types.h"
#include "media/capture/video/blob_utils.h"
#include "media/capture/video/ohos/camera_frame_layout_ohos.h"
#include "media/capture/video/video_capture_buffer_handle.h"
#include "third_party/libyuv/include/libyuv/planar_functions.h"
#include "third_party/libyuv/include/libyuv/rotate.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"

namespace media {

class CaptureDelegateOhos;

namespace {

constexpr int kFenceWaitTimeoutMs = 500;
constexpr int kFenceWaitSliceMs = 20;
constexpr float kDefaultFrameRate = 30.0f;
constexpr char kCameraPermission[] = "ohos.permission.CAMERA";

bool HasCameraPermission() {
  using CheckSelfPermission = bool (*)(const char*);
  static CheckSelfPermission check_permission = []() {
    void* library =
        dlopen("libability_access_control.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
      LOG(ERROR) << "OHOS camera: failed to load ability_access_control";
      return static_cast<CheckSelfPermission>(nullptr);
    }
    return reinterpret_cast<CheckSelfPermission>(
        dlsym(library, "OH_AT_CheckSelfPermission"));
  }();
  return check_permission && check_permission(kCameraPermission);
}

bool WaitForFence(int fence_fd, const std::atomic<bool>& stop_requested) {
  if (fence_fd < 0) {
    return true;
  }
  const base::TimeTicks deadline =
      base::TimeTicks::Now() + base::Milliseconds(kFenceWaitTimeoutMs);
  bool ready = false;
  while (!stop_requested.load(std::memory_order_acquire)) {
    const int64_t remaining_ms =
        (deadline - base::TimeTicks::Now()).InMilliseconds();
    if (remaining_ms <= 0) {
      break;
    }
    const int slice_ms =
        static_cast<int>(std::min<int64_t>(remaining_ms, kFenceWaitSliceMs));
    pollfd descriptor = {.fd = fence_fd, .events = POLLIN, .revents = 0};
    const int result = poll(&descriptor, 1, slice_ms);
    if (result > 0) {
      ready = (descriptor.revents & POLLIN) &&
              !(descriptor.revents & (POLLERR | POLLNVAL | POLLHUP));
      break;
    }
    if (result < 0 && errno != EINTR) {
      break;
    }
  }
  close(fence_fd);
  return ready;
}

int DisplayRotationDegrees() {
  NativeDisplayManager_Rotation rotation = DISPLAY_MANAGER_ROTATION_0;
  if (OH_NativeDisplayManager_GetDefaultDisplayRotation(&rotation) !=
      DISPLAY_MANAGER_OK) {
    return 0;
  }
  switch (rotation) {
    case DISPLAY_MANAGER_ROTATION_90:
      return 90;
    case DISPLAY_MANAGER_ROTATION_180:
      return 180;
    case DISPLAY_MANAGER_ROTATION_270:
      return 270;
    case DISPLAY_MANAGER_ROTATION_0:
    default:
      return 0;
  }
}

int ComputeFallbackRotation(int sensor_orientation,
                            Camera_Position position,
                            int display_degrees) {
  if (position == CAMERA_POSITION_FRONT) {
    return (sensor_orientation + display_degrees) % 360;
  }
  return (sensor_orientation - display_degrees + 360) % 360;
}

gfx::ColorSpace ColorSpaceFromOhos(OH_NativeBuffer_ColorSpace color_space) {
  switch (color_space) {
    case OH_COLORSPACE_BT709_LIMIT:
      return gfx::ColorSpace::CreateREC709();
    case OH_COLORSPACE_BT709_FULL:
      return gfx::ColorSpace(gfx::ColorSpace::PrimaryID::BT709,
                             gfx::ColorSpace::TransferID::BT709,
                             gfx::ColorSpace::MatrixID::BT709,
                             gfx::ColorSpace::RangeID::FULL);
    case OH_COLORSPACE_BT601_EBU_LIMIT:
    case OH_COLORSPACE_BT601_SMPTE_C_LIMIT:
      return gfx::ColorSpace::CreateREC601();
    case OH_COLORSPACE_BT601_EBU_FULL:
    case OH_COLORSPACE_BT601_SMPTE_C_FULL:
      return gfx::ColorSpace(gfx::ColorSpace::PrimaryID::SMPTE170M,
                             gfx::ColorSpace::TransferID::SMPTE170M,
                             gfx::ColorSpace::MatrixID::SMPTE170M,
                             gfx::ColorSpace::RangeID::FULL);
    case OH_COLORSPACE_SRGB_FULL:
    case OH_COLORSPACE_SRGB_LIMIT:
      return gfx::ColorSpace::CreateSRGB();
    case OH_COLORSPACE_P3_FULL:
    case OH_COLORSPACE_P3_LIMIT:
      return gfx::ColorSpace::CreateDisplayP3D65();
    default:
      return gfx::ColorSpace::CreateREC709();
  }
}

struct FrameSignal : public base::RefCountedThreadSafe<FrameSignal> {
  FrameSignal(scoped_refptr<base::SingleThreadTaskRunner> runner,
              base::WeakPtr<CaptureDelegateOhos> target)
      : task_runner(std::move(runner)), delegate(std::move(target)) {}

  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  base::WeakPtr<CaptureDelegateOhos> delegate;
  std::atomic<bool> task_pending{false};
  std::atomic<int64_t> latest_frame_time_us{0};

 private:
  friend class base::RefCountedThreadSafe<FrameSignal>;
  ~FrameSignal() = default;
};

class FrameSignalRegistry {
 public:
  static FrameSignalRegistry& Get() {
    static base::NoDestructor<FrameSignalRegistry> instance;
    return *instance;
  }

  uintptr_t Register(scoped_refptr<FrameSignal> signal) {
    base::AutoLock lock(lock_);
    const uintptr_t token = next_token_++;
    signals_[token] = std::move(signal);
    return token;
  }

  void Unregister(uintptr_t token) {
    if (token == 0) {
      return;
    }
    base::AutoLock lock(lock_);
    signals_.erase(token);
  }

  scoped_refptr<FrameSignal> Lookup(uintptr_t token) {
    if (token == 0) {
      return nullptr;
    }
    base::AutoLock lock(lock_);
    auto it = signals_.find(token);
    return it == signals_.end() ? nullptr : it->second;
  }

 private:
  base::Lock lock_;
  uintptr_t next_token_ GUARDED_BY(lock_) = 1;
  std::map<uintptr_t, scoped_refptr<FrameSignal>> signals_ GUARDED_BY(lock_);
};

class CameraCallbackRegistry {
 public:
  static CameraCallbackRegistry& Get() {
    static base::NoDestructor<CameraCallbackRegistry> instance;
    return *instance;
  }

  void Register(const void* handle, scoped_refptr<FrameSignal> signal) {
    if (!handle) {
      return;
    }
    base::AutoLock lock(lock_);
    entries_[handle] = std::move(signal);
  }

  void Unregister(const void* handle) {
    if (!handle) {
      return;
    }
    base::AutoLock lock(lock_);
    entries_.erase(handle);
  }

  scoped_refptr<FrameSignal> Lookup(const void* handle) {
    if (!handle) {
      return nullptr;
    }
    base::AutoLock lock(lock_);
    auto it = entries_.find(handle);
    return it == entries_.end() ? nullptr : it->second;
  }

 private:
  base::Lock lock_;
  std::map<const void*, scoped_refptr<FrameSignal>> entries_ GUARDED_BY(lock_);
};

class DisplayChangeRegistry {
 public:
  static DisplayChangeRegistry& Get() {
    static base::NoDestructor<DisplayChangeRegistry> instance;
    return *instance;
  }

  bool Register(scoped_refptr<FrameSignal> signal);
  void Unregister(const FrameSignal* signal);

 private:
  static void OnDisplayChanged(uint64_t display_id);
  void NotifyAll();

  base::Lock lock_;
  std::vector<scoped_refptr<FrameSignal>> listeners_ GUARDED_BY(lock_);
  bool registered_ GUARDED_BY(lock_) = false;
  uint32_t listener_index_ GUARDED_BY(lock_) = 0;
};

std::optional<mojom::MeteringMode> ToMojomFocusMode(Camera_FocusMode mode) {
  switch (mode) {
    case FOCUS_MODE_MANUAL:
      return mojom::MeteringMode::MANUAL;
    case FOCUS_MODE_AUTO:
      return mojom::MeteringMode::SINGLE_SHOT;
    case FOCUS_MODE_CONTINUOUS_AUTO:
      return mojom::MeteringMode::CONTINUOUS;
    default:
      return std::nullopt;
  }
}

std::optional<mojom::MeteringMode> ToMojomExposureMode(
    Camera_ExposureMode mode) {
  switch (mode) {
    case EXPOSURE_MODE_LOCKED:
      return mojom::MeteringMode::MANUAL;
    case EXPOSURE_MODE_AUTO:
      return mojom::MeteringMode::SINGLE_SHOT;
    case EXPOSURE_MODE_CONTINUOUS_AUTO:
      return mojom::MeteringMode::CONTINUOUS;
    default:
      return std::nullopt;
  }
}

}  // namespace

class CaptureDelegateOhos {
 public:
  CaptureDelegateOhos(
      VideoCaptureDeviceDescriptor descriptor,
      VideoCaptureParams params,
      scoped_refptr<base::SingleThreadTaskRunner> capture_task_runner)
      : descriptor_(std::move(descriptor)),
        params_(std::move(params)),
        capture_task_runner_(std::move(capture_task_runner)) {}

  CaptureDelegateOhos(const CaptureDelegateOhos&) = delete;
  CaptureDelegateOhos& operator=(const CaptureDelegateOhos&) = delete;

  ~CaptureDelegateOhos() { ReleaseResources(); }

  void AllocateAndStart(std::unique_ptr<VideoCaptureDevice::Client> client) {
    client_ = std::move(client);
    if (!client_) {
      return;
    }
    if (!HasCameraPermission()) {
      client_->OnError(VideoCaptureError::kWebRtcStartCaptureFailed, FROM_HERE,
                       "HarmonyOS camera permission was not granted");
      return;
    }
    if (!InitializeCamera()) {
      ReleaseResources();
      if (client_) {
        client_->OnError(VideoCaptureError::kWebRtcStartCaptureFailed,
                         FROM_HERE,
                         "CameraKit failed to start the OHOS camera");
      }
      return;
    }
    first_reference_time_ = base::TimeTicks();
    last_reference_time_ = base::TimeTicks();
    client_->OnStarted();
  }

  void StopAndDeAllocate() {
    stop_requested_.store(true, std::memory_order_release);
    ReleaseResources();
    client_.reset();
  }

  void InvalidateBuffers() {
    if (client_) {
      client_->InvalidateBuffers();
    }
  }

  void GetPhotoState(VideoCaptureDevice::GetPhotoStateCallback callback) {
    if (!session_ || !started_) {
      std::move(callback).Run(mojo::CreateEmptyPhotoState());
      return;
    }
    mojom::PhotoStatePtr photo_state = mojo::CreateEmptyPhotoState();

    float min_zoom = 1.0f;
    float max_zoom = 1.0f;
    float current_zoom = 1.0f;
    if (OH_CaptureSession_GetZoomRatioRange(session_, &min_zoom, &max_zoom) ==
            CAMERA_OK &&
        max_zoom > min_zoom) {
      photo_state->zoom->min = min_zoom;
      photo_state->zoom->max = max_zoom;
      photo_state->zoom->step = 0.1;
      if (OH_CaptureSession_GetZoomRatio(session_, &current_zoom) ==
          CAMERA_OK) {
        photo_state->zoom->current = current_zoom;
      } else {
        photo_state->zoom->current = min_zoom;
      }
    }

    bool has_flash = false;
    if (OH_CaptureSession_HasFlash(session_, &has_flash) == CAMERA_OK &&
        has_flash) {
      bool supports_torch = false;
      if (OH_CaptureSession_IsFlashModeSupported(
              session_, FLASH_MODE_ALWAYS_OPEN, &supports_torch) == CAMERA_OK &&
          supports_torch) {
        photo_state->supports_torch = true;
      }
      for (auto [ohos_mode, mojom_mode] : {
               std::make_pair(FLASH_MODE_CLOSE, mojom::FillLightMode::OFF),
               std::make_pair(FLASH_MODE_AUTO, mojom::FillLightMode::AUTO),
               std::make_pair(FLASH_MODE_OPEN, mojom::FillLightMode::FLASH),
           }) {
        bool supported = false;
        if (OH_CaptureSession_IsFlashModeSupported(session_, ohos_mode,
                                                   &supported) == CAMERA_OK &&
            supported) {
          photo_state->fill_light_mode.push_back(mojom_mode);
        }
      }
      Camera_FlashMode active_flash = FLASH_MODE_CLOSE;
      if (OH_CaptureSession_GetFlashMode(session_, &active_flash) ==
          CAMERA_OK) {
        photo_state->torch = (active_flash == FLASH_MODE_ALWAYS_OPEN);
      }
    }

    for (auto ohos_focus :
         {FOCUS_MODE_MANUAL, FOCUS_MODE_AUTO, FOCUS_MODE_CONTINUOUS_AUTO}) {
      bool supported = false;
      if (OH_CaptureSession_IsFocusModeSupported(session_, ohos_focus,
                                                 &supported) == CAMERA_OK &&
          supported) {
        if (auto mode = ToMojomFocusMode(ohos_focus)) {
          photo_state->supported_focus_modes.push_back(*mode);
        }
      }
    }
    Camera_FocusMode active_focus = FOCUS_MODE_AUTO;
    if (OH_CaptureSession_GetFocusMode(session_, &active_focus) == CAMERA_OK) {
      if (auto mode = ToMojomFocusMode(active_focus)) {
        photo_state->current_focus_mode = *mode;
      }
    }

    for (auto ohos_exposure : {EXPOSURE_MODE_LOCKED, EXPOSURE_MODE_AUTO,
                               EXPOSURE_MODE_CONTINUOUS_AUTO}) {
      bool supported = false;
      if (OH_CaptureSession_IsExposureModeSupported(session_, ohos_exposure,
                                                    &supported) == CAMERA_OK &&
          supported) {
        if (auto mode = ToMojomExposureMode(ohos_exposure)) {
          photo_state->supported_exposure_modes.push_back(*mode);
        }
      }
    }
    Camera_ExposureMode active_exposure = EXPOSURE_MODE_CONTINUOUS_AUTO;
    if (OH_CaptureSession_GetExposureMode(session_, &active_exposure) ==
        CAMERA_OK) {
      if (auto mode = ToMojomExposureMode(active_exposure)) {
        photo_state->current_exposure_mode = *mode;
      }
    }

    int width = active_width_;
    int height = active_height_;
    if (rotation_ == 90 || rotation_ == 270) {
      std::swap(width, height);
    }
    if (width > 0 && height > 0) {
      photo_state->width->min = width;
      photo_state->width->max = width;
      photo_state->width->current = width;
      photo_state->width->step = 0;
      photo_state->height->min = height;
      photo_state->height->max = height;
      photo_state->height->current = height;
      photo_state->height->step = 0;
    }

    std::move(callback).Run(std::move(photo_state));
  }

  void SetPhotoOptions(mojom::PhotoSettingsPtr settings,
                       VideoCaptureDevice::SetPhotoOptionsCallback callback) {
    if (!session_ || !started_ || !settings) {
      std::move(callback).Run(false);
      return;
    }
    if (settings->has_zoom) {
      OH_CaptureSession_SetZoomRatio(session_,
                                     static_cast<float>(settings->zoom));
    }
    if (settings->has_torch) {
      OH_CaptureSession_SetFlashMode(
          session_,
          settings->torch ? FLASH_MODE_ALWAYS_OPEN : FLASH_MODE_CLOSE);
    } else if (settings->has_fill_light_mode) {
      Camera_FlashMode flash_mode = FLASH_MODE_CLOSE;
      switch (settings->fill_light_mode) {
        case mojom::FillLightMode::AUTO:
          flash_mode = FLASH_MODE_AUTO;
          break;
        case mojom::FillLightMode::FLASH:
          flash_mode = FLASH_MODE_OPEN;
          break;
        case mojom::FillLightMode::OFF:
        default:
          flash_mode = FLASH_MODE_CLOSE;
          break;
      }
      OH_CaptureSession_SetFlashMode(session_, flash_mode);
    }
    if (settings->has_focus_mode) {
      switch (settings->focus_mode) {
        case mojom::MeteringMode::MANUAL:
          OH_CaptureSession_SetFocusMode(session_, FOCUS_MODE_MANUAL);
          break;
        case mojom::MeteringMode::SINGLE_SHOT:
          OH_CaptureSession_SetFocusMode(session_, FOCUS_MODE_AUTO);
          break;
        case mojom::MeteringMode::CONTINUOUS:
          OH_CaptureSession_SetFocusMode(session_, FOCUS_MODE_CONTINUOUS_AUTO);
          break;
        case mojom::MeteringMode::NONE:
          break;
      }
    }
    if (settings->has_exposure_mode) {
      switch (settings->exposure_mode) {
        case mojom::MeteringMode::MANUAL:
          OH_CaptureSession_SetExposureMode(session_, EXPOSURE_MODE_LOCKED);
          break;
        case mojom::MeteringMode::SINGLE_SHOT:
          OH_CaptureSession_SetExposureMode(session_, EXPOSURE_MODE_AUTO);
          break;
        case mojom::MeteringMode::CONTINUOUS:
          OH_CaptureSession_SetExposureMode(session_,
                                            EXPOSURE_MODE_CONTINUOUS_AUTO);
          break;
        case mojom::MeteringMode::NONE:
          break;
      }
    }
    std::move(callback).Run(true);
  }

  void TakePhoto(VideoCaptureDevice::TakePhotoCallback callback) {
    if (!session_ || !started_ || !callback) {
      return;
    }
    pending_take_photo_callbacks_.push_back(std::move(callback));
  }

  void OnDisplayChanged() { UpdateRotation(); }

  void HandleCameraRuntimeError(Camera_ErrorCode error_code) {
    if (!started_ || stop_requested_.load(std::memory_order_acquire)) {
      return;
    }
    LOG(ERROR) << "OHOS camera runtime error: " << error_code;
    ReleaseResources();
    if (client_) {
      client_->OnError(
          VideoCaptureError::kWebRtcStartCaptureFailed, FROM_HERE,
          base::StringPrintf("CameraKit error: %d", error_code));
    }
  }

  void ProcessFrame() {
    if (frame_signal_) {
      frame_signal_->task_pending.store(false, std::memory_order_release);
    }
    if (!client_ || !native_image_ || !started_ ||
        stop_requested_.load(std::memory_order_acquire)) {
      return;
    }

    auto release_window_buffer = [this](OHNativeWindowBuffer* window_buffer) {
      OH_NativeImage_ReleaseNativeWindowBuffer(native_image_, window_buffer,
                                               -1);
      // Matches the single explicit OH_NativeWindow_NativeObjectReference
      // taken after AcquireNativeWindowBuffer. Do not double-unreference on a
      // failed ReleaseNativeWindowBuffer call.
      OH_NativeWindow_NativeObjectUnreference(window_buffer);
    };

    OHNativeWindowBuffer* latest_buffer = nullptr;
    int latest_fence = -1;
    while (!stop_requested_.load(std::memory_order_acquire)) {
      OHNativeWindowBuffer* candidate = nullptr;
      int candidate_fence = -1;
      if (OH_NativeImage_AcquireNativeWindowBuffer(native_image_, &candidate,
                                                   &candidate_fence) != 0 ||
          !candidate) {
        if (candidate_fence >= 0) {
          close(candidate_fence);
        }
        break;
      }
      if (OH_NativeWindow_NativeObjectReference(candidate) != 0) {
        if (candidate_fence >= 0) {
          close(candidate_fence);
        }
        OH_NativeImage_ReleaseNativeWindowBuffer(native_image_, candidate, -1);
        break;
      }
      if (latest_buffer) {
        if (latest_fence >= 0) {
          close(latest_fence);
        }
        release_window_buffer(latest_buffer);
        client_->OnFrameDropped(
            VideoCaptureFrameDropReason::kAndroidThrottling);
      }
      latest_buffer = candidate;
      latest_fence = candidate_fence;
    }

    if (!latest_buffer) {
      return;
    }

    base::TimeTicks capture_time = base::TimeTicks::Now();
    if (frame_signal_) {
      const int64_t signaled_us =
          frame_signal_->latest_frame_time_us.load(std::memory_order_acquire);
      if (signaled_us > 0) {
        const base::TimeTicks signaled =
            base::TimeTicks() + base::Microseconds(signaled_us);
        if ((capture_time - signaled).magnitude() < base::Seconds(2)) {
          capture_time = signaled;
        }
      }
    }
    if (!last_reference_time_.is_null() &&
        capture_time < last_reference_time_) {
      capture_time = last_reference_time_;
    }

    if (!display_listener_registered_) {
      const base::TimeTicks now = base::TimeTicks::Now();
      if (last_rotation_poll_.is_null() ||
          now - last_rotation_poll_ >= base::Milliseconds(500)) {
        last_rotation_poll_ = now;
        UpdateRotation();
      }
    }

    if (!WaitForFence(latest_fence, stop_requested_)) {
      release_window_buffer(latest_buffer);
      return;
    }
    if (stop_requested_.load(std::memory_order_acquire)) {
      release_window_buffer(latest_buffer);
      return;
    }

    OH_NativeBuffer* native_buffer = nullptr;
    if (OH_NativeBuffer_FromNativeWindowBuffer(latest_buffer, &native_buffer) !=
            0 ||
        !native_buffer) {
      release_window_buffer(latest_buffer);
      return;
    }

    OH_NativeBuffer_Config config = {};
    OH_NativeBuffer_GetConfig(native_buffer, &config);
    BufferHandle* buffer_handle =
        OH_NativeWindow_GetBufferHandleFromNative(latest_buffer);
    if (!IsSupportedYuv420Format(config.format) || config.width < 2 ||
        config.height < 2 || !buffer_handle || buffer_handle->size <= 0) {
      client_->OnFrameDropped(
          VideoCaptureFrameDropReason::kDeviceClientFrameHasInvalidFormat);
      release_window_buffer(latest_buffer);
      return;
    }

    OH_NativeBuffer_ColorSpace ohos_color_space = OH_COLORSPACE_NONE;
    if (OH_NativeBuffer_GetColorSpace(native_buffer, &ohos_color_space) != 0) {
      ohos_color_space = OH_COLORSPACE_NONE;
    }
    const gfx::ColorSpace color_space = ColorSpaceFromOhos(ohos_color_space);

    // Crop odd trailing pixel rows/columns down to even 4:2:0 dimensions
    // rather than silently discarding valid frames.
    OH_NativeBuffer_Config even_config = config;
    even_config.width &= ~1;
    even_config.height &= ~1;

    void* mapped_address = nullptr;
    OH_NativeBuffer_Planes planes = {};
    if (OH_NativeBuffer_MapPlanes(native_buffer, &mapped_address, &planes) !=
            0 ||
        !mapped_address || planes.planeCount == 0) {
      release_window_buffer(latest_buffer);
      return;
    }

    if (first_reference_time_.is_null()) {
      first_reference_time_ = capture_time;
    }
    last_reference_time_ = capture_time;

    if (DeliverConverted(mapped_address, buffer_handle, planes, even_config,
                         color_space, capture_time)) {
      OH_NativeBuffer_Unmap(native_buffer);
      release_window_buffer(latest_buffer);
      return;
    }

    const int width = even_config.width;
    const int height = even_config.height;
    const size_t y_size = static_cast<size_t>(width) * height;
    const size_t frame_size = y_size + y_size / 2;
    if (frame_size > static_cast<size_t>(std::numeric_limits<int>::max())) {
      OH_NativeBuffer_Unmap(native_buffer);
      release_window_buffer(latest_buffer);
      return;
    }

    copy_scratch_.resize(frame_size);
    const uint8_t* mapped = static_cast<const uint8_t*>(mapped_address);
    const size_t mapped_size = static_cast<size_t>(buffer_handle->size);
    bool corrected_stride = false;
    std::optional<PlaneLayout> y_layout = ValidatePlane(
        mapped_size, planes.planes[0], width, height, &corrected_stride);
    bool copied = y_layout.has_value() &&
                  CopyPlane(mapped, mapped_size, planes.planes[0], width,
                            height, copy_scratch_.data(), &corrected_stride);

    VideoPixelFormat pixel_format = PIXEL_FORMAT_NV21;
    if (copied && planes.planeCount >= 3) {
      if (planes.planes[1].offset == planes.planes[2].offset) {
        copied = false;
      } else {
        const bool cr_first = IsCrCbFormat(even_config.format);
        const uint32_t first_plane =
            planes.planes[1].offset <= planes.planes[2].offset ? 1u : 2u;
        const uint32_t second_plane = first_plane == 1u ? 2u : 1u;
        const uint32_t u_plane = cr_first ? second_plane : first_plane;
        const uint32_t v_plane = cr_first ? first_plane : second_plane;
        copied =
            CopyPlane(mapped, mapped_size, planes.planes[u_plane], width / 2,
                      height / 2, copy_scratch_.data() + y_size,
                      &corrected_stride) &&
            CopyPlane(mapped, mapped_size, planes.planes[v_plane], width / 2,
                      height / 2, copy_scratch_.data() + y_size + y_size / 4,
                      &corrected_stride);
        pixel_format = PIXEL_FORMAT_I420;
      }
    } else if (copied && planes.planeCount == 2) {
      copied = CopyInterleavedPlane(mapped, mapped_size, planes.planes[1],
                                    width, height / 2,
                                    copy_scratch_.data() + y_size,
                                    &corrected_stride);
      pixel_format = IsCrCbFormat(even_config.format) ? PIXEL_FORMAT_NV21
                                                      : PIXEL_FORMAT_NV12;
    } else if (copied) {
      if (y_layout->offset < mapped_size &&
          y_layout->row_stride <=
              (mapped_size - y_layout->offset) / static_cast<size_t>(height)) {
        OH_NativeBuffer_Plane chroma_plane = {
            .offset =
                y_layout->offset +
                y_layout->row_stride * static_cast<size_t>(height),
            .rowStride = static_cast<uint32_t>(y_layout->row_stride),
            .columnStride = 1,
        };
        copied = CopyInterleavedPlane(mapped, mapped_size, chroma_plane, width,
                                      height / 2,
                                      copy_scratch_.data() + y_size,
                                      &corrected_stride);
        if (copied) {
          pixel_format = IsCrCbFormat(even_config.format) ? PIXEL_FORMAT_NV21
                                                          : PIXEL_FORMAT_NV12;
        }
      } else {
        copied = false;
      }
    }

    OH_NativeBuffer_Unmap(native_buffer);
    release_window_buffer(latest_buffer);
    if (!copied) {
      LOG(ERROR) << "OHOS camera: invalid plane layout for " << width << "x"
                 << height << " buffer of " << mapped_size << " bytes";
      client_->OnFrameDropped(
          VideoCaptureFrameDropReason::kDeviceClientFrameHasInvalidFormat);
      return;
    }
    if (corrected_stride && !logged_stride_correction_) {
      logged_stride_correction_ = true;
      LOG(WARNING) << "OHOS camera: corrected swapped CameraKit YUV strides";
    }

    VideoCaptureFormat format(gfx::Size(width, height), frame_rate_,
                              pixel_format);
    if (!pending_take_photo_callbacks_.empty() &&
        (pixel_format == PIXEL_FORMAT_I420 ||
         pixel_format == PIXEL_FORMAT_NV12)) {
      DeliverPhotoCallbacks(copy_scratch_, format, rotation_);
    }
    client_->OnIncomingCapturedData(
        copy_scratch_, format, color_space, rotation_, false, capture_time,
        capture_time - first_reference_time_, capture_time, std::nullopt);
    LogFirstFrame("copy fallback");
  }

 private:
  void LogFirstFrame(const char* path) {
    if (!logged_first_frame_) {
      logged_first_frame_ = true;
      LOG(WARNING) << "OHOS camera: first frame delivered (" << path << ")";
    }
  }

  void DeliverPhotoCallbacks(base::span<const uint8_t> data,
                             const VideoCaptureFormat& format,
                             int rotation) {
    std::vector<VideoCaptureDevice::TakePhotoCallback> callbacks;
    callbacks.swap(pending_take_photo_callbacks_);
    for (auto& cb : callbacks) {
      if (mojom::BlobPtr blob = RotateAndBlobify(data, format, rotation)) {
        std::move(cb).Run(std::move(blob));
      }
    }
  }

  void UpdateRotation() {
    const int display_degrees = DisplayRotationDegrees();
    if (preview_output_) {
      Camera_ImageRotation image_rotation = IAMGE_ROTATION_0;
      if (OH_PreviewOutput_GetPreviewRotation(
              preview_output_, display_degrees, &image_rotation) == CAMERA_OK) {
        const int angle = static_cast<int>(image_rotation) % 360;
        if (angle == 0 || angle == 90 || angle == 180 || angle == 270) {
          rotation_ = angle;
          return;
        }
      }
    }
    rotation_ = ComputeFallbackRotation(sensor_orientation_, camera_position_,
                                        display_degrees);
  }

  bool DeliverConverted(void* mapped_address,
                        const BufferHandle* buffer_handle,
                        const OH_NativeBuffer_Planes& planes,
                        const OH_NativeBuffer_Config& config,
                        const gfx::ColorSpace& color_space,
                        base::TimeTicks capture_time) {
    const size_t mapped_size = static_cast<size_t>(buffer_handle->size);
    bool corrected_stride = false;
    const std::optional<YuvLayout> layout =
        ResolveYuvLayout(mapped_size, planes, config, &corrected_stride);
    if (!layout) {
      if (!logged_copy_fallback_) {
        logged_copy_fallback_ = true;
        LOG(WARNING) << "OHOS camera: copying frames, layout not convertible "
                     << "in place (planes=" << planes.planeCount
                     << " format=" << config.format << ")";
      }
      return false;
    }
    if (corrected_stride && !logged_stride_correction_) {
      logged_stride_correction_ = true;
      LOG(WARNING) << "OHOS camera: corrected swapped CameraKit YUV strides";
    }

    const int width = config.width;
    const int height = config.height;
    gfx::Size dimensions(width, height);
    if (rotation_ == 90 || rotation_ == 270) {
      dimensions = gfx::Size(height, width);
    }
    // Zero-deinterleave NV12 fast path when sensor frame orientation is already 0
    // and CameraKit supplied interleaved Y + UV planes (U immediately precedes V).
    const bool nv12_fast_path =
        rotation_ == 0 && !IsCrCbFormat(config.format) &&
        layout->u.column_stride == 2 &&
        layout->v.offset == layout->u.offset + 1 &&
        layout->u.row_stride == layout->v.row_stride;
    if (nv12_fast_path) {
      VideoCaptureDevice::Client::Buffer nv12_buffer;
      const VideoCaptureDevice::Client::ReserveResult nv12_reserved =
          client_->ReserveOutputBuffer(dimensions, PIXEL_FORMAT_NV12,
                                       /*frame_feedback_id=*/0, &nv12_buffer,
                                       /*require_new_buffer_id=*/nullptr,
                                       /*retire_old_buffer_id=*/nullptr);
      if (nv12_reserved == VideoCaptureDevice::Client::ReserveResult::kSucceeded) {
        const size_t nv12_y_size = dimensions.GetArea();
        const size_t nv12_uv_size =
            static_cast<size_t>(dimensions.width()) * (dimensions.height() / 2);
        const size_t nv12_frame_size = nv12_y_size + nv12_uv_size;
        int copied_nv12 = -1;
        {
          std::unique_ptr<VideoCaptureBufferHandle> access =
              nv12_buffer.handle_provider->GetHandleForInProcessAccess();
          base::span<uint8_t> destination = access->data();
          if (destination.size() >= nv12_frame_size) {
            const uint8_t* mapped = static_cast<const uint8_t*>(mapped_address);
            uint8_t* dst_y = destination.data();
            libyuv::NV12Copy(
                mapped + layout->y.offset, static_cast<int>(layout->y.row_stride),
                mapped + layout->u.offset, static_cast<int>(layout->u.row_stride),
                dst_y, dimensions.width(), dst_y + nv12_y_size,
                dimensions.width(), width, height);
            copied_nv12 = 0;
            if (!pending_take_photo_callbacks_.empty()) {
              DeliverPhotoCallbacks(
                  destination.first(nv12_frame_size),
                  VideoCaptureFormat(dimensions, frame_rate_, PIXEL_FORMAT_NV12),
                  0);
            }
          }
        }
        if (copied_nv12 == 0) {
          client_->OnIncomingCapturedBufferExt(
              std::move(nv12_buffer),
              VideoCaptureFormat(dimensions, frame_rate_, PIXEL_FORMAT_NV12),
              color_space, capture_time, capture_time - first_reference_time_,
              capture_time, gfx::Rect(dimensions),
              /*additional_metadata=*/std::nullopt);
          LogFirstFrame("pool nv12 fast path");
          return true;
        }
      }
    }
    VideoCaptureDevice::Client::Buffer buffer;
    const VideoCaptureDevice::Client::ReserveResult reserved =
        client_->ReserveOutputBuffer(dimensions, PIXEL_FORMAT_I420,
                                     /*frame_feedback_id=*/0, &buffer,
                                     /*require_new_buffer_id=*/nullptr,
                                     /*retire_old_buffer_id=*/nullptr);
    if (reserved != VideoCaptureDevice::Client::ReserveResult::kSucceeded) {
      client_->OnFrameDropped(
          reserved == VideoCaptureDevice::Client::ReserveResult::
                          kMaxBufferCountExceeded
              ? VideoCaptureFrameDropReason::kBufferPoolMaxBufferCountExceeded
              : VideoCaptureFrameDropReason::kBufferPoolBufferAllocationFailed);
      return true;
    }

    const size_t y_size = dimensions.GetArea();
    const size_t uv_size =
        static_cast<size_t>(dimensions.width() / 2) * (dimensions.height() / 2);
    int converted = -1;
    {
      std::unique_ptr<VideoCaptureBufferHandle> access =
          buffer.handle_provider->GetHandleForInProcessAccess();
      base::span<uint8_t> destination = access->data();
      const size_t frame_size = y_size + 2 * uv_size;
      if (destination.size() >= frame_size) {
        const uint8_t* mapped = static_cast<const uint8_t*>(mapped_address);
        uint8_t* y = destination.data();
        converted = libyuv::Android420ToI420Rotate(
            mapped + layout->y.offset, static_cast<int>(layout->y.row_stride),
            mapped + layout->u.offset, static_cast<int>(layout->u.row_stride),
            mapped + layout->v.offset, static_cast<int>(layout->v.row_stride),
            static_cast<int>(layout->u.column_stride), y, dimensions.width(),
            y + y_size, dimensions.width() / 2, y + y_size + uv_size,
            dimensions.width() / 2, width, height, RotationModeFor(rotation_));
        if (converted == 0 && !pending_take_photo_callbacks_.empty()) {
          DeliverPhotoCallbacks(
              destination.first(frame_size),
              VideoCaptureFormat(dimensions, frame_rate_, PIXEL_FORMAT_I420),
              0);
        }
      }
    }
    if (converted != 0) {
      client_->OnFrameDropped(
          VideoCaptureFrameDropReason::kDeviceClientLibyuvConvertToI420Failed);
      return true;
    }

    client_->OnIncomingCapturedBufferExt(
        std::move(buffer),
        VideoCaptureFormat(dimensions, frame_rate_, PIXEL_FORMAT_I420),
        color_space, capture_time, capture_time - first_reference_time_,
        capture_time, gfx::Rect(dimensions),
        /*additional_metadata=*/std::nullopt);
    LogFirstFrame("pool conversion");
    return true;
  }

  static void OnFrameAvailable(void* context) {
    const uintptr_t token = reinterpret_cast<uintptr_t>(context);
    scoped_refptr<FrameSignal> signal =
        FrameSignalRegistry::Get().Lookup(token);
    if (!signal) {
      return;
    }
    signal->latest_frame_time_us.store(
        base::TimeTicks::Now().since_origin().InMicroseconds(),
        std::memory_order_release);
    bool expected = false;
    if (!signal->task_pending.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
      return;
    }
    if (!signal->task_runner->PostTask(
            FROM_HERE, base::BindOnce(&CaptureDelegateOhos::ProcessFrame,
                                      signal->delegate))) {
      signal->task_pending.store(false, std::memory_order_release);
    }
  }

  static void OnCameraInputError(const Camera_Input* camera_input,
                                 Camera_ErrorCode error_code) {
    if (auto signal = CameraCallbackRegistry::Get().Lookup(camera_input)) {
      signal->task_runner->PostTask(
          FROM_HERE,
          base::BindOnce(&CaptureDelegateOhos::HandleCameraRuntimeError,
                         signal->delegate, error_code));
    }
  }

  static void OnCaptureSessionError(Camera_CaptureSession* session,
                                    Camera_ErrorCode error_code) {
    if (auto signal = CameraCallbackRegistry::Get().Lookup(session)) {
      signal->task_runner->PostTask(
          FROM_HERE,
          base::BindOnce(&CaptureDelegateOhos::HandleCameraRuntimeError,
                         signal->delegate, error_code));
    }
  }

  static void OnPreviewOutputError(Camera_PreviewOutput* preview_output,
                                   Camera_ErrorCode error_code) {
    if (auto signal = CameraCallbackRegistry::Get().Lookup(preview_output)) {
      signal->task_runner->PostTask(
          FROM_HERE,
          base::BindOnce(&CaptureDelegateOhos::HandleCameraRuntimeError,
                         signal->delegate, error_code));
    }
  }

  CameraInput_Callbacks input_callbacks_ = {
      .onError = &CaptureDelegateOhos::OnCameraInputError,
  };
  CaptureSession_Callbacks session_callbacks_ = {
      .onFocusStateChange = nullptr,
      .onError = &CaptureDelegateOhos::OnCaptureSessionError,
  };
  PreviewOutput_Callbacks preview_callbacks_ = {
      .onFrameStart = nullptr,
      .onFrameEnd = nullptr,
      .onError = &CaptureDelegateOhos::OnPreviewOutputError,
  };

  void ConfigureFrameRate(float requested_fps) {
    if (!preview_output_) {
      frame_rate_ = kDefaultFrameRate;
      return;
    }
    const uint32_t target_fps = static_cast<uint32_t>(
        requested_fps > 0.0f ? requested_fps : kDefaultFrameRate);
    Camera_FrameRateRange* ranges = nullptr;
    uint32_t count = 0;
    if (OH_PreviewOutput_GetSupportedFrameRates(preview_output_, &ranges,
                                                &count) == CAMERA_OK &&
        ranges && count > 0) {
      Camera_FrameRateRange best = ranges[0];
      uint32_t best_diff = std::numeric_limits<uint32_t>::max();
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t max_diff =
            ranges[i].max > target_fps ? ranges[i].max - target_fps
                                       : target_fps - ranges[i].max;
        if (max_diff < best_diff) {
          best_diff = max_diff;
          best = ranges[i];
        }
      }
      OH_PreviewOutput_SetFrameRate(preview_output_,
                                    static_cast<int32_t>(best.min),
                                    static_cast<int32_t>(best.max));
      OH_PreviewOutput_DeleteFrameRates(preview_output_, ranges);
    }
    Camera_FrameRateRange active = {};
    if (OH_PreviewOutput_GetActiveFrameRate(preview_output_, &active) ==
            CAMERA_OK &&
        active.max > 0) {
      frame_rate_ = static_cast<float>(active.max);
    } else {
      frame_rate_ = static_cast<float>(target_fps);
    }
  }

  bool InitializeCamera() {
    if (OH_Camera_GetCameraManager(&manager_) != CAMERA_OK || !manager_) {
      return false;
    }

    Camera_Device* cameras = nullptr;
    uint32_t camera_count = 0;
    if (OH_CameraManager_GetSupportedCameras(manager_, &cameras,
                                             &camera_count) != CAMERA_OK ||
        !cameras) {
      return false;
    }

    Camera_Device* selected_camera = nullptr;
    for (uint32_t i = 0; i < camera_count; ++i) {
      if (cameras[i].cameraId && descriptor_.device_id == cameras[i].cameraId) {
        selected_camera = &cameras[i];
        break;
      }
    }
    if (!selected_camera) {
      OH_CameraManager_DeleteSupportedCameras(manager_, cameras, camera_count);
      return false;
    }

    camera_position_ = selected_camera->cameraPosition;
    uint32_t orientation = 0;
    if (OH_CameraDevice_GetCameraOrientation(selected_camera, &orientation) ==
        CAMERA_OK) {
      const int normalized_orientation = static_cast<int>(orientation % 360);
      if (normalized_orientation == 0 || normalized_orientation == 90 ||
          normalized_orientation == 180 || normalized_orientation == 270) {
        sensor_orientation_ = normalized_orientation;
      }
    }
    rotation_ = ComputeFallbackRotation(sensor_orientation_, camera_position_,
                                        DisplayRotationDegrees());

    Camera_OutputCapability* capability = nullptr;
    if (OH_CameraManager_GetSupportedCameraOutputCapability(
            manager_, selected_camera, &capability) != CAMERA_OK ||
        !capability) {
      OH_CameraManager_DeleteSupportedCameras(manager_, cameras, camera_count);
      return false;
    }

    const Camera_Profile* selected_profile = nullptr;
    int64_t best_score = std::numeric_limits<int64_t>::max();
    const int requested_width = params_.requested_format.frame_size.width();
    const int requested_height = params_.requested_format.frame_size.height();
    const bool requested_portrait = requested_height > requested_width;
    for (uint32_t i = 0;
         capability->previewProfiles && i < capability->previewProfilesSize;
         ++i) {
      const Camera_Profile* profile = capability->previewProfiles[i];
      if (!profile || profile->format != CAMERA_FORMAT_YUV_420_SP ||
          profile->size.width == 0 || profile->size.height == 0 ||
          (profile->size.width & 1) || (profile->size.height & 1)) {
        continue;
      }
      int eff_width = static_cast<int>(profile->size.width);
      int eff_height = static_cast<int>(profile->size.height);
      if (rotation_ == 90 || rotation_ == 270) {
        std::swap(eff_width, eff_height);
      }
      const bool eff_portrait = eff_height > eff_width;
      const int64_t orientation_penalty =
          (eff_portrait == requested_portrait ||
           requested_width == requested_height)
              ? 0
              : 100000;
      const int64_t undersize_penalty =
          (eff_width < requested_width || eff_height < requested_height) ? 10000
                                                                         : 0;
      const int64_t distance =
          orientation_penalty + undersize_penalty +
          std::abs(static_cast<int64_t>(eff_width) - requested_width) +
          std::abs(static_cast<int64_t>(eff_height) - requested_height);
      if (distance < best_score) {
        best_score = distance;
        selected_profile = profile;
      }
    }

    bool initialized = false;
    if (selected_profile &&
        OH_CameraManager_CreateCameraInput(manager_, selected_camera,
                                           &camera_input_) == CAMERA_OK &&
        camera_input_) {
      active_width_ = static_cast<int>(selected_profile->size.width);
      active_height_ = static_cast<int>(selected_profile->size.height);

      native_image_ = OH_ConsumerSurface_Create();
      if (native_image_ &&
          OH_ConsumerSurface_SetDefaultUsage(
              native_image_, NATIVEBUFFER_USAGE_CPU_READ |
                                 NATIVEBUFFER_USAGE_CPU_READ_OFTEN) == 0 &&
          OH_ConsumerSurface_SetDefaultSize(
              native_image_, selected_profile->size.width,
              selected_profile->size.height) == 0) {
        uint64_t surface_id = 0;
        if (OH_NativeImage_GetSurfaceId(native_image_, &surface_id) == 0) {
          const std::string surface_id_string = std::to_string(surface_id);
          if (OH_CameraManager_CreatePreviewOutput(
                  manager_, selected_profile, surface_id_string.c_str(),
                  &preview_output_) == CAMERA_OK &&
              preview_output_) {
            frame_signal_ = base::MakeRefCounted<FrameSignal>(
                capture_task_runner_, weak_factory_.GetWeakPtr());
            frame_signal_token_ =
                FrameSignalRegistry::Get().Register(frame_signal_);
            OH_OnFrameAvailableListener listener = {
                .context = reinterpret_cast<void*>(frame_signal_token_),
                .onFrameAvailable = &CaptureDelegateOhos::OnFrameAvailable};

            if (OH_NativeImage_SetOnFrameAvailableListener(native_image_,
                                                           listener) == 0 &&
                OH_CameraInput_Open(camera_input_) == CAMERA_OK &&
                OH_CameraManager_CreateCaptureSession(manager_, &session_) ==
                    CAMERA_OK &&
                session_ &&
                OH_CaptureSession_BeginConfig(session_) == CAMERA_OK &&
                OH_CaptureSession_AddInput(session_, camera_input_) ==
                    CAMERA_OK &&
                OH_CaptureSession_AddPreviewOutput(session_, preview_output_) ==
                    CAMERA_OK &&
                OH_CaptureSession_CommitConfig(session_) == CAMERA_OK) {
              ConfigureFrameRate(params_.requested_format.frame_rate);
              CameraCallbackRegistry::Get().Register(camera_input_,
                                                     frame_signal_);
              OH_CameraInput_RegisterCallback(camera_input_, &input_callbacks_);
              CameraCallbackRegistry::Get().Register(session_, frame_signal_);
              OH_CaptureSession_RegisterCallback(session_, &session_callbacks_);
              CameraCallbackRegistry::Get().Register(preview_output_,
                                                     frame_signal_);
              OH_PreviewOutput_RegisterCallback(preview_output_,
                                                &preview_callbacks_);
              display_listener_registered_ =
                  DisplayChangeRegistry::Get().Register(frame_signal_);
              UpdateRotation();

              if (OH_CaptureSession_Start(session_) == CAMERA_OK) {
                started_ = true;
                initialized = true;
                LOG(WARNING) << "OHOS camera: session started "
                             << selected_profile->size.width << "x"
                             << selected_profile->size.height
                             << " fps=" << frame_rate_
                             << " rotation=" << rotation_;
              }
            }
          }
        }
      }
    }

    OH_CameraManager_DeleteSupportedCameraOutputCapability(manager_,
                                                           capability);
    OH_CameraManager_DeleteSupportedCameras(manager_, cameras, camera_count);
    return initialized;
  }

  void ReleaseResources() {
    if (frame_signal_token_ != 0) {
      FrameSignalRegistry::Get().Unregister(frame_signal_token_);
      frame_signal_token_ = 0;
    }
    if (frame_signal_) {
      DisplayChangeRegistry::Get().Unregister(frame_signal_.get());
    }
    CameraCallbackRegistry::Get().Unregister(session_);
    CameraCallbackRegistry::Get().Unregister(preview_output_);
    CameraCallbackRegistry::Get().Unregister(camera_input_);
    weak_factory_.InvalidateWeakPtrs();

    // Stop the capture session BEFORE detaching and destroying `native_image_`
    // so producer callbacks stop cleanly before buffer-queue teardown.
    if (session_) {
      if (started_) {
        OH_CaptureSession_Stop(session_);
      }
      OH_CaptureSession_UnregisterCallback(session_, &session_callbacks_);
    }
    started_ = false;
    if (preview_output_) {
      OH_PreviewOutput_UnregisterCallback(preview_output_, &preview_callbacks_);
    }
    if (camera_input_) {
      OH_CameraInput_UnregisterCallback(camera_input_, &input_callbacks_);
    }
    if (native_image_) {
      OH_NativeImage_UnsetOnFrameAvailableListener(native_image_);
    }

    if (session_) {
      OH_CaptureSession_Release(session_);
      session_ = nullptr;
    }
    if (preview_output_) {
      OH_PreviewOutput_Release(preview_output_);
      preview_output_ = nullptr;
    }
    if (camera_input_) {
      OH_CameraInput_Release(camera_input_);
      camera_input_ = nullptr;
    }
    if (native_image_) {
      OH_NativeImage_Destroy(&native_image_);
    }
    frame_signal_.reset();
    if (manager_) {
      OH_Camera_DeleteCameraManager(manager_);
      manager_ = nullptr;
    }
    pending_take_photo_callbacks_.clear();
  }

  const VideoCaptureDeviceDescriptor descriptor_;
  const VideoCaptureParams params_;
  const scoped_refptr<base::SingleThreadTaskRunner> capture_task_runner_;
  std::unique_ptr<VideoCaptureDevice::Client> client_;
  Camera_Manager* manager_ = nullptr;
  Camera_Input* camera_input_ = nullptr;
  Camera_CaptureSession* session_ = nullptr;
  Camera_PreviewOutput* preview_output_ = nullptr;
  OH_NativeImage* native_image_ = nullptr;
  scoped_refptr<FrameSignal> frame_signal_;
  uintptr_t frame_signal_token_ = 0;
  std::vector<uint8_t> copy_scratch_;
  std::vector<VideoCaptureDevice::TakePhotoCallback>
      pending_take_photo_callbacks_;
  base::TimeTicks first_reference_time_;
  base::TimeTicks last_reference_time_;
  std::atomic<bool> stop_requested_{false};
  Camera_Position camera_position_ = CAMERA_POSITION_BACK;
  int sensor_orientation_ = 0;
  int active_width_ = 0;
  int active_height_ = 0;
  float frame_rate_ = kDefaultFrameRate;
  int rotation_ = 0;
  bool started_ = false;
  bool display_listener_registered_ = false;
  base::TimeTicks last_rotation_poll_;
  bool logged_stride_correction_ = false;
  bool logged_copy_fallback_ = false;
  bool logged_first_frame_ = false;
  base::WeakPtrFactory<CaptureDelegateOhos> weak_factory_{this};
};

namespace {

bool DisplayChangeRegistry::Register(scoped_refptr<FrameSignal> signal) {
  base::AutoLock lock(lock_);
  listeners_.push_back(std::move(signal));
  if (!registered_) {
    uint32_t index = 0;
    if (OH_NativeDisplayManager_RegisterDisplayChangeListener(
            &DisplayChangeRegistry::OnDisplayChanged, &index) ==
        DISPLAY_MANAGER_OK) {
      listener_index_ = index;
      registered_ = true;
    }
  }
  return registered_;
}

void DisplayChangeRegistry::Unregister(const FrameSignal* signal) {
  bool should_unregister = false;
  uint32_t index_to_remove = 0;
  {
    base::AutoLock lock(lock_);
    std::erase_if(listeners_, [signal](const scoped_refptr<FrameSignal>& item) {
      return item.get() == signal;
    });
    if (listeners_.empty() && registered_) {
      registered_ = false;
      index_to_remove = listener_index_;
      listener_index_ = 0;
      should_unregister = true;
    }
  }
  if (should_unregister) {
    OH_NativeDisplayManager_UnregisterDisplayChangeListener(index_to_remove);
  }
}

// static
void DisplayChangeRegistry::OnDisplayChanged(uint64_t /*display_id*/) {
  DisplayChangeRegistry::Get().NotifyAll();
}

void DisplayChangeRegistry::NotifyAll() {
  std::vector<scoped_refptr<FrameSignal>> snapshot;
  {
    base::AutoLock lock(lock_);
    snapshot = listeners_;
  }
  for (const auto& signal : snapshot) {
    signal->task_runner->PostTask(
        FROM_HERE, base::BindOnce(&CaptureDelegateOhos::OnDisplayChanged,
                                  signal->delegate));
  }
}

}  // namespace

VideoCaptureDeviceOhos::VideoCaptureDeviceOhos(
    const VideoCaptureDeviceDescriptor& device_descriptor)
    : device_descriptor_(device_descriptor) {}

VideoCaptureDeviceOhos::~VideoCaptureDeviceOhos() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (capture_thread_.IsRunning()) {
    StopAndDeAllocate();
  }
}

void VideoCaptureDeviceOhos::AllocateAndStart(
    const VideoCaptureParams& params,
    std::unique_ptr<VideoCaptureDevice::Client> client) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (capture_thread_.IsRunning() || !client) {
    if (client) {
      client->OnError(VideoCaptureError::kWebRtcStartCaptureFailed, FROM_HERE,
                      "OHOS camera is already running");
    }
    return;
  }
  if (!capture_thread_.Start()) {
    client->OnError(VideoCaptureError::kWebRtcStartCaptureFailed, FROM_HERE,
                    "Failed to start the OHOS camera capture thread");
    return;
  }

  capture_delegate_ = std::make_unique<CaptureDelegateOhos>(
      device_descriptor_, params, capture_thread_.task_runner());
  capture_thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&CaptureDelegateOhos::AllocateAndStart,
                                base::Unretained(capture_delegate_.get()),
                                std::move(client)));
}

void VideoCaptureDeviceOhos::StopAndDeAllocate() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capture_thread_.IsRunning()) {
    return;
  }
  if (capture_delegate_) {
    capture_thread_.task_runner()->PostTask(
        FROM_HERE, base::BindOnce(&CaptureDelegateOhos::StopAndDeAllocate,
                                  base::Unretained(capture_delegate_.get())));
    capture_thread_.task_runner()->DeleteSoon(FROM_HERE,
                                              capture_delegate_.release());
  }
  capture_thread_.Stop();
}

void VideoCaptureDeviceOhos::GetPhotoState(GetPhotoStateCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capture_thread_.IsRunning() || !capture_delegate_) {
    return;
  }
  capture_thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&CaptureDelegateOhos::GetPhotoState,
                                base::Unretained(capture_delegate_.get()),
                                std::move(callback)));
}

void VideoCaptureDeviceOhos::SetPhotoOptions(
    mojom::PhotoSettingsPtr settings,
    SetPhotoOptionsCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capture_thread_.IsRunning() || !capture_delegate_) {
    return;
  }
  capture_thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&CaptureDelegateOhos::SetPhotoOptions,
                                base::Unretained(capture_delegate_.get()),
                                std::move(settings), std::move(callback)));
}

void VideoCaptureDeviceOhos::TakePhoto(TakePhotoCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capture_thread_.IsRunning() || !capture_delegate_) {
    return;
  }
  capture_thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&CaptureDelegateOhos::TakePhoto,
                                base::Unretained(capture_delegate_.get()),
                                std::move(callback)));
}

void VideoCaptureDeviceOhos::InvalidateBuffers() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capture_thread_.IsRunning() || !capture_delegate_) {
    return;
  }
  capture_thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&CaptureDelegateOhos::InvalidateBuffers,
                                base::Unretained(capture_delegate_.get())));
}

}  // namespace media
