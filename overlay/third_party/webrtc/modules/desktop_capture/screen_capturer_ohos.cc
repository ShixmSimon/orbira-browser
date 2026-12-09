// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "modules/desktop_capture/desktop_capturer.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avscreen_capture.h>
#include <native_buffer/buffer_common.h>
#include <native_buffer/native_buffer.h>
#include <window_manager/oh_display_manager.h>

#include "modules/desktop_capture/desktop_capture_options.h"
#include "modules/desktop_capture/desktop_frame.h"
#include "modules/desktop_capture/shared_desktop_frame.h"
#include "rtc_base/logging.h"
#include "third_party/libyuv/include/libyuv/convert_argb.h"

namespace webrtc {
namespace {

constexpr int32_t kDefaultCaptureWidth = 1920;
constexpr int32_t kDefaultCaptureHeight = 1080;

struct CaptureSharedState {
  std::mutex mutex;
  std::unique_ptr<SharedDesktopFrame> latest_frame;
  bool has_new_frame = false;
  bool capture_failed = false;
  DesktopVector dpi;
};

class CaptureStateRegistry {
 public:
  static CaptureStateRegistry& Get() {
    static CaptureStateRegistry* instance = new CaptureStateRegistry();
    return *instance;
  }

  uintptr_t Register(std::shared_ptr<CaptureSharedState> state) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uintptr_t token = next_token_++;
    states_[token] = std::move(state);
    return token;
  }

  void Unregister(uintptr_t token) {
    if (token == 0) {
      return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    states_.erase(token);
  }

  std::shared_ptr<CaptureSharedState> Lookup(uintptr_t token) {
    if (token == 0) {
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = states_.find(token);
    return it == states_.end() ? nullptr : it->second;
  }

 private:
  std::mutex mutex_;
  uintptr_t next_token_ = 1;
  std::map<uintptr_t, std::shared_ptr<CaptureSharedState>> states_;
};

class ScreenCapturerOhos final : public DesktopCapturer {
 public:
  ScreenCapturerOhos() : state_(std::make_shared<CaptureSharedState>()) {}
  ScreenCapturerOhos(const ScreenCapturerOhos&) = delete;
  ScreenCapturerOhos& operator=(const ScreenCapturerOhos&) = delete;

  ~ScreenCapturerOhos() override {
    if (callback_token_ != 0) {
      CaptureStateRegistry::Get().Unregister(callback_token_);
      callback_token_ = 0;
    }
    if (!capture_) {
      return;
    }
    if (capture_started_) {
      OH_AVScreenCapture_StopScreenCapture(capture_);
    }
    OH_AVScreenCapture_Release(capture_);
    capture_ = nullptr;
  }

  bool Initialize() {
    if (capture_) {
      return true;
    }
    int32_t width = kDefaultCaptureWidth;
    int32_t height = kDefaultCaptureHeight;
    if (OH_NativeDisplayManager_GetDefaultDisplayWidth(&width) !=
            DISPLAY_MANAGER_OK ||
        OH_NativeDisplayManager_GetDefaultDisplayHeight(&height) !=
            DISPLAY_MANAGER_OK ||
        width <= 0 || height <= 0) {
      width = kDefaultCaptureWidth;
      height = kDefaultCaptureHeight;
    }

    uint64_t display_id = 0;
    if (OH_NativeDisplayManager_GetDefaultDisplayId(&display_id) !=
        DISPLAY_MANAGER_OK) {
      display_id = 0;
    }

    int32_t density_dpi = 0;
    if (OH_NativeDisplayManager_GetDefaultDisplayDensityDpi(&density_dpi) ==
            DISPLAY_MANAGER_OK &&
        density_dpi > 0) {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->dpi.set(density_dpi, density_dpi);
    }

    OH_AVScreenCaptureConfig config = {};
    config.captureMode = OH_CAPTURE_SPECIFIED_SCREEN;
    config.dataType = OH_ORIGINAL_STREAM;
    config.videoInfo.videoCapInfo.displayId = display_id;
    config.videoInfo.videoCapInfo.videoFrameWidth = width;
    config.videoInfo.videoCapInfo.videoFrameHeight = height;
    config.videoInfo.videoCapInfo.videoSource = OH_VIDEO_SOURCE_SURFACE_RGBA;

    capture_ = OH_AVScreenCapture_Create();
    if (!capture_) {
      RTC_LOG(LS_ERROR) << "OH_AVScreenCapture_Create failed";
      return false;
    }
    if (OH_AVScreenCapture_Init(capture_, config) != AV_SCREEN_CAPTURE_ERR_OK) {
      RTC_LOG(LS_ERROR) << "OH_AVScreenCapture_Init failed";
      OH_AVScreenCapture_Release(capture_);
      capture_ = nullptr;
      return false;
    }

    callback_token_ = CaptureStateRegistry::Get().Register(state_);
    void* user_data = reinterpret_cast<void*>(callback_token_);
    if (OH_AVScreenCapture_SetErrorCallback(capture_, &OnError, user_data) !=
            AV_SCREEN_CAPTURE_ERR_OK ||
        OH_AVScreenCapture_SetDataCallback(capture_, &OnBufferAvailable,
                                           user_data) !=
            AV_SCREEN_CAPTURE_ERR_OK ||
        OH_AVScreenCapture_SetStateCallback(capture_, &OnStateChange,
                                            user_data) !=
            AV_SCREEN_CAPTURE_ERR_OK) {
      RTC_LOG(LS_ERROR) << "OH_AVScreenCapture callback setup failed";
      CaptureStateRegistry::Get().Unregister(callback_token_);
      callback_token_ = 0;
      OH_AVScreenCapture_Release(capture_);
      capture_ = nullptr;
      return false;
    }
    return true;
  }

  void Start(Callback* callback) override {
    callback_ = callback;
    if (!callback_) {
      return;
    }
    if (!capture_ && !Initialize()) {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->capture_failed = true;
      return;
    }
    if (capture_started_) {
      return;
    }
    OH_AVScreenCapture_SetMicrophoneEnabled(capture_, false);
    OH_AVScreenCapture_SetCanvasRotation(capture_, true);
    if (auto* strategy = OH_AVScreenCapture_CreateCaptureStrategy()) {
      OH_AVScreenCapture_StrategyForCanvasFollowRotation(strategy, true);
      OH_AVScreenCapture_SetCaptureStrategy(capture_, strategy);
      OH_AVScreenCapture_ReleaseCaptureStrategy(strategy);
    }
    if (OH_AVScreenCapture_StartScreenCapture(capture_) !=
        AV_SCREEN_CAPTURE_ERR_OK) {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->capture_failed = true;
      return;
    }
    capture_started_ = true;
  }

  void CaptureFrame() override {
    if (!callback_) {
      return;
    }

    std::unique_ptr<SharedDesktopFrame> out_frame;
    bool failed = false;
    bool has_new = false;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      failed = state_->capture_failed;
      if (!failed && state_->latest_frame) {
        out_frame = state_->latest_frame->Share();
        has_new = state_->has_new_frame;
        state_->has_new_frame = false;
      }
    }
    if (failed) {
      callback_->OnCaptureResult(Result::ERROR_PERMANENT, nullptr);
      return;
    }
    if (!out_frame) {
      callback_->OnCaptureResult(Result::ERROR_TEMPORARY, nullptr);
      return;
    }

    if (has_new) {
      out_frame->mutable_updated_region()->SetRect(
          DesktopRect::MakeSize(out_frame->size()));
    } else {
      out_frame->mutable_updated_region()->Clear();
    }
    callback_->OnCaptureResult(Result::SUCCESS, std::move(out_frame));
  }

  bool GetSourceList(SourceList* sources) override {
    if (!sources) {
      return false;
    }
    sources->push_back({0});
    return true;
  }

  bool SelectSource(SourceId id) override { return id == 0; }

 private:
  static void OnError(OH_AVScreenCapture* /*capture*/,
                      int32_t error_code,
                      void* user_data) {
    auto state = CaptureStateRegistry::Get().Lookup(
        reinterpret_cast<uintptr_t>(user_data));
    if (!state) {
      return;
    }
    RTC_LOG(LS_ERROR) << "OH_AVScreenCapture error: " << error_code;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->capture_failed = true;
  }

  static void OnStateChange(OH_AVScreenCapture* /*capture*/,
                            OH_AVScreenCaptureStateCode state_code,
                            void* user_data) {
    auto state = CaptureStateRegistry::Get().Lookup(
        reinterpret_cast<uintptr_t>(user_data));
    if (!state) {
      return;
    }
    switch (state_code) {
      case OH_SCREEN_CAPTURE_STATE_CANCELED:
      case OH_SCREEN_CAPTURE_STATE_STOPPED_BY_USER:
      case OH_SCREEN_CAPTURE_STATE_INTERRUPTED_BY_OTHER:
      case OH_SCREEN_CAPTURE_STATE_STOPPED_BY_CALL:
      case OH_SCREEN_CAPTURE_STATE_STOPPED_BY_USER_SWITCHES: {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->capture_failed = true;
        break;
      }
      default:
        break;
    }
  }

  static void OnBufferAvailable(OH_AVScreenCapture* /*capture*/,
                                OH_AVBuffer* buffer,
                                OH_AVScreenCaptureBufferType buffer_type,
                                int64_t /*timestamp*/,
                                void* user_data) {
    auto state = CaptureStateRegistry::Get().Lookup(
        reinterpret_cast<uintptr_t>(user_data));
    if (!state || !buffer ||
        buffer_type != OH_SCREEN_CAPTURE_BUFFERTYPE_VIDEO) {
      return;
    }

    OH_NativeBuffer* native_buffer = OH_AVBuffer_GetNativeBuffer(buffer);
    if (!native_buffer) {
      return;
    }

    OH_NativeBuffer_Config config = {};
    OH_NativeBuffer_GetConfig(native_buffer, &config);

    const bool is_rgba =
        config.format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888 ||
        config.format == NATIVEBUFFER_PIXEL_FMT_RGBX_8888;
    const bool is_bgra = config.format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    if (!is_rgba && !is_bgra) {
      RTC_LOG(LS_ERROR) << "OH_AVScreenCapture unsupported pixel format: "
                        << config.format;
      OH_NativeBuffer_Unreference(native_buffer);
      return;
    }

    if (config.width <= 0 || config.height <= 0 || config.stride <= 0) {
      OH_NativeBuffer_Unreference(native_buffer);
      return;
    }

    const size_t row_bytes =
        static_cast<size_t>(config.width) * DesktopFrame::kBytesPerPixel;
    const size_t src_stride = static_cast<size_t>(config.stride);
    if (src_stride < row_bytes ||
        src_stride > static_cast<size_t>(std::numeric_limits<int>::max())) {
      OH_NativeBuffer_Unreference(native_buffer);
      return;
    }
    const size_t required_size =
        static_cast<size_t>(config.height - 1) * src_stride + row_bytes;

    OH_AVCodecBufferAttr attr = {};
    const bool has_attr = OH_AVBuffer_GetBufferAttr(buffer, &attr) == 0;
    const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
    const uint8_t* address =
        static_cast<const uint8_t*>(OH_AVBuffer_GetAddr(buffer));
    bool mapped_native_buffer = false;
    void* mapped_vir_addr = nullptr;
    size_t available_size = 0;

    if (address && capacity > 0) {
      const size_t cap = static_cast<size_t>(capacity);
      const size_t offset =
          (has_attr && attr.offset >= 0 &&
           static_cast<size_t>(attr.offset) <= cap)
              ? static_cast<size_t>(attr.offset)
              : 0;
      size_t slice = cap - offset;
      if (has_attr && attr.size > 0 &&
          static_cast<size_t>(attr.size) <= slice) {
        slice = static_cast<size_t>(attr.size);
      }
      address += offset;
      available_size = slice;
    } else if (OH_NativeBuffer_Map(native_buffer, &mapped_vir_addr) == 0 &&
               mapped_vir_addr) {
      mapped_native_buffer = true;
      address = static_cast<const uint8_t*>(mapped_vir_addr);
      available_size = static_cast<size_t>(config.height) * src_stride;
    }

    if (!address || available_size < required_size) {
      if (mapped_native_buffer) {
        OH_NativeBuffer_Unmap(native_buffer);
      }
      OH_NativeBuffer_Unreference(native_buffer);
      return;
    }

    auto basic_frame = std::make_unique<BasicDesktopFrame>(
        DesktopSize(config.width, config.height));
    if (is_rgba) {
      libyuv::ABGRToARGB(address, static_cast<int>(src_stride),
                         basic_frame->data(), basic_frame->stride(),
                         config.width, config.height);
    } else {
      for (int32_t row = 0; row < config.height; ++row) {
        std::memcpy(
            basic_frame->data() + static_cast<size_t>(row) * basic_frame->stride(),
            address + static_cast<size_t>(row) * src_stride, row_bytes);
      }
    }

    if (mapped_native_buffer) {
      OH_NativeBuffer_Unmap(native_buffer);
    }
    OH_NativeBuffer_Unreference(native_buffer);

    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->dpi.is_zero()) {
      basic_frame->set_dpi(state->dpi);
    }
    state->latest_frame = SharedDesktopFrame::Wrap(std::move(basic_frame));
    state->has_new_frame = true;
  }

  std::shared_ptr<CaptureSharedState> state_;
  uintptr_t callback_token_ = 0;
  OH_AVScreenCapture* capture_ = nullptr;
  Callback* callback_ = nullptr;
  bool capture_started_ = false;
};

}  // namespace

std::unique_ptr<DesktopCapturer> DesktopCapturer::CreateRawScreenCapturer(
    const DesktopCaptureOptions& options) {
  (void)options;
  return std::make_unique<ScreenCapturerOhos>();
}

std::unique_ptr<DesktopCapturer> DesktopCapturer::CreateRawWindowCapturer(
    const DesktopCaptureOptions& options) {
  (void)options;
  return nullptr;
}

}  // namespace webrtc
