// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/capture/video/ohos/video_capture_device_factory_ohos.h"

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <ohcamera/camera.h>
#include <ohcamera/camera_manager.h>

#include "base/logging.h"
#include "base/system/system_monitor.h"
#include "media/capture/video/ohos/video_capture_device_ohos.h"

namespace media {

namespace {

constexpr float kDefaultFrameRate = 30.0f;

void OnCameraHotplugStatus(Camera_Manager* /*manager*/,
                           Camera_StatusInfo* /*status*/) {
  if (auto* monitor = base::SystemMonitor::Get()) {
    monitor->ProcessDevicesChanged(base::SystemMonitor::DEVTYPE_VIDEO_CAPTURE);
  }
}

CameraManager_Callbacks g_hotplug_callbacks = {
    .onCameraStatus = &OnCameraHotplugStatus,
};

VideoFacingMode ToFacingMode(Camera_Position position) {
  switch (position) {
    case CAMERA_POSITION_FRONT:
      return MEDIA_VIDEO_FACING_USER;
    case CAMERA_POSITION_BACK:
      return MEDIA_VIDEO_FACING_ENVIRONMENT;
    default:
      return MEDIA_VIDEO_FACING_NONE;
  }
}

const char* CameraTypeQualifier(Camera_Type type) {
  switch (type) {
    case CAMERA_TYPE_WIDE_ANGLE:
      return "Wide";
    case CAMERA_TYPE_ULTRA_WIDE:
      return "Ultra-Wide";
    case CAMERA_TYPE_TELEPHOTO:
      return "Telephoto";
    case CAMERA_TYPE_TRUE_DEPTH:
      return "Depth";
    case CAMERA_TYPE_DEFAULT:
    default:
      return nullptr;
  }
}

std::string DisplayName(const Camera_Device& camera,
                        bool disambiguate_position) {
  std::string base_name;
  switch (camera.cameraPosition) {
    case CAMERA_POSITION_FRONT:
      base_name = "Front camera";
      break;
    case CAMERA_POSITION_BACK:
      base_name = "Back camera";
      break;
    default:
      base_name =
          "Camera " + std::string(camera.cameraId ? camera.cameraId : "");
      break;
  }
  if (camera.connectionType == CAMERA_CONNECTION_USB_PLUGIN) {
    return base_name + " (USB)";
  }
  if (camera.connectionType == CAMERA_CONNECTION_REMOTE) {
    return base_name + " (Remote)";
  }
  if (disambiguate_position) {
    if (const char* lens = CameraTypeQualifier(camera.cameraType)) {
      return base_name + " (" + lens + ")";
    }
    if (camera.cameraId) {
      return base_name + " (" + camera.cameraId + ")";
    }
  }
  return base_name;
}

std::vector<VideoCaptureDeviceInfo> EnumerateDevices(
    Camera_Manager* existing_manager) {
  std::vector<VideoCaptureDeviceInfo> devices;
  Camera_Manager* manager = existing_manager;
  bool owns_manager = false;
  if (!manager) {
    if (OH_Camera_GetCameraManager(&manager) != CAMERA_OK || !manager) {
      LOG(ERROR) << "OHOS camera: failed to create camera manager";
      return devices;
    }
    owns_manager = true;
  }

  Camera_Device* cameras = nullptr;
  uint32_t camera_count = 0;
  const Camera_ErrorCode enumerate_result =
      OH_CameraManager_GetSupportedCameras(manager, &cameras, &camera_count);
  if (enumerate_result != CAMERA_OK || !cameras) {
    LOG(ERROR) << "OHOS camera: failed to enumerate devices: "
               << enumerate_result;
    if (owns_manager) {
      OH_Camera_DeleteCameraManager(manager);
    }
    return devices;
  }

  std::map<Camera_Position, int> position_counts;
  for (uint32_t i = 0; i < camera_count; ++i) {
    if (cameras[i].cameraId) {
      ++position_counts[cameras[i].cameraPosition];
    }
  }

  VideoCaptureControlSupport control_support;
  control_support.zoom = true;

  for (uint32_t i = 0; i < camera_count; ++i) {
    const Camera_Device& camera = cameras[i];
    if (!camera.cameraId) {
      continue;
    }

    const bool disambiguate = position_counts[camera.cameraPosition] > 1;
    VideoCaptureDeviceInfo info(VideoCaptureDeviceDescriptor(
        DisplayName(camera, disambiguate), camera.cameraId, std::string(),
        VideoCaptureApi::UNKNOWN, control_support,
        VideoCaptureTransportType::OTHER_TRANSPORT,
        ToFacingMode(camera.cameraPosition)));

    Camera_OutputCapability* capability = nullptr;
    if (OH_CameraManager_GetSupportedCameraOutputCapability(
            manager, &camera, &capability) == CAMERA_OK &&
        capability) {
      std::map<std::pair<uint32_t, uint32_t>, float> max_fps_by_size;
      for (uint32_t v = 0;
           capability->videoProfiles && v < capability->videoProfilesSize;
           ++v) {
        const Camera_VideoProfile* vp = capability->videoProfiles[v];
        if (!vp || vp->size.width == 0 || vp->size.height == 0 ||
            vp->range.max == 0) {
          continue;
        }
        auto key = std::make_pair(vp->size.width, vp->size.height);
        auto it = max_fps_by_size.find(key);
        const float fps = static_cast<float>(vp->range.max);
        if (it == max_fps_by_size.end() || fps > it->second) {
          max_fps_by_size[key] = fps;
        }
      }

      for (uint32_t profile_index = 0;
           capability->previewProfiles &&
           profile_index < capability->previewProfilesSize;
           ++profile_index) {
        const Camera_Profile* profile =
            capability->previewProfiles[profile_index];
        if (!profile || profile->format != CAMERA_FORMAT_YUV_420_SP ||
            profile->size.width == 0 || profile->size.height == 0 ||
            (profile->size.width & 1) || (profile->size.height & 1)) {
          continue;
        }
        auto fps_it = max_fps_by_size.find(
            std::make_pair(profile->size.width, profile->size.height));
        const float fps =
            fps_it != max_fps_by_size.end() ? fps_it->second : kDefaultFrameRate;
        VideoCaptureFormat format(
            gfx::Size(static_cast<int>(profile->size.width),
                      static_cast<int>(profile->size.height)),
            fps, PIXEL_FORMAT_NV21);
        if (std::find(info.supported_formats.begin(),
                      info.supported_formats.end(),
                      format) == info.supported_formats.end()) {
          info.supported_formats.push_back(format);
        }
      }
      OH_CameraManager_DeleteSupportedCameraOutputCapability(manager,
                                                              capability);
    }

    if (!info.supported_formats.empty()) {
      devices.push_back(std::move(info));
    }
  }

  OH_CameraManager_DeleteSupportedCameras(manager, cameras, camera_count);
  if (owns_manager) {
    OH_Camera_DeleteCameraManager(manager);
  }

  std::stable_sort(devices.begin(), devices.end(),
                   [](const VideoCaptureDeviceInfo& left,
                      const VideoCaptureDeviceInfo& right) {
                     return left.descriptor.facing == MEDIA_VIDEO_FACING_USER &&
                            right.descriptor.facing != MEDIA_VIDEO_FACING_USER;
                   });
  return devices;
}

}  // namespace

VideoCaptureDeviceFactoryOhos::VideoCaptureDeviceFactoryOhos() {
  if (OH_Camera_GetCameraManager(&hotplug_manager_) == CAMERA_OK &&
      hotplug_manager_) {
    if (OH_CameraManager_RegisterCallback(hotplug_manager_,
                                          &g_hotplug_callbacks) == CAMERA_OK) {
      hotplug_registered_ = true;
    } else {
      OH_Camera_DeleteCameraManager(hotplug_manager_);
      hotplug_manager_ = nullptr;
    }
  }
}

VideoCaptureDeviceFactoryOhos::~VideoCaptureDeviceFactoryOhos() {
  if (hotplug_manager_) {
    if (hotplug_registered_) {
      OH_CameraManager_UnregisterCallback(hotplug_manager_,
                                          &g_hotplug_callbacks);
    }
    OH_Camera_DeleteCameraManager(hotplug_manager_);
    hotplug_manager_ = nullptr;
  }
}

VideoCaptureErrorOrDevice VideoCaptureDeviceFactoryOhos::CreateDevice(
    const VideoCaptureDeviceDescriptor& device_descriptor) {
  DCHECK(thread_checker_.CalledOnValidThread());
  const std::vector<VideoCaptureDeviceInfo> devices =
      EnumerateDevices(hotplug_manager_);
  const auto device = std::find_if(
      devices.begin(), devices.end(),
      [&device_descriptor](const VideoCaptureDeviceInfo& info) {
        return info.descriptor.device_id == device_descriptor.device_id;
      });
  if (device == devices.end()) {
    return VideoCaptureErrorOrDevice(
        VideoCaptureError::kVideoCaptureSystemDeviceIdNotFound);
  }
  return VideoCaptureErrorOrDevice(
      std::make_unique<VideoCaptureDeviceOhos>(device_descriptor));
}

void VideoCaptureDeviceFactoryOhos::GetDevicesInfo(
    GetDevicesInfoCallback callback) {
  DCHECK(thread_checker_.CalledOnValidThread());
  std::move(callback).Run(EnumerateDevices(hotplug_manager_));
}

}  // namespace media
