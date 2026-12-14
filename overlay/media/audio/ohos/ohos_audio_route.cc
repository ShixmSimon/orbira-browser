// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/audio/ohos/ohos_audio_route.h"

#include <dlfcn.h>
#include <ohaudio/native_audio_device_base.h>
#include <ohaudio/native_audio_routing_manager.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/strings/string_number_conversions.h"

// The builder SDK predates API 26. Resolve the public per-stream routing
// functions at runtime so older systems still have the normal default route.
struct OH_AudioDeviceEnhanceManager;

namespace media {
namespace {

using SetThreadQoSFn = int (*)(int);
std::atomic<SetThreadQoSFn> g_set_qos_fn{nullptr};
std::atomic<bool> g_qos_preloaded{false};

void* ResolveAudioSymbol(const char* name) {
  // The engine is loaded with RTLD_LOCAL. Its dependencies need not be
  // visible through RTLD_DEFAULT on the device.
  static void* const library = dlopen("libohaudio.so", RTLD_NOW | RTLD_LOCAL);
  void* symbol = library ? dlsym(library, name) : nullptr;
  return symbol ? symbol : dlsym(RTLD_DEFAULT, name);
}

const char* FallbackDeviceLabel(OH_AudioDeviceDescriptor* device, bool input) {
  OH_AudioDevice_Type type = AUDIO_DEVICE_TYPE_INVALID;
  if (OH_AudioDeviceDescriptor_GetDeviceType(device, &type) !=
      AUDIOCOMMON_RESULT_SUCCESS) {
    return input ? "Microphone" : "Speaker";
  }
  switch (type) {
    case AUDIO_DEVICE_TYPE_EARPIECE:
      return "Earpiece";
    case AUDIO_DEVICE_TYPE_SPEAKER:
      return "Speaker";
    case AUDIO_DEVICE_TYPE_WIRED_HEADSET:
      return "Wired Headset";
    case AUDIO_DEVICE_TYPE_WIRED_HEADPHONES:
      return "Wired Headphones";
    case AUDIO_DEVICE_TYPE_BLUETOOTH_SCO:
      return "Bluetooth";
    case AUDIO_DEVICE_TYPE_BLUETOOTH_A2DP:
      return "Bluetooth Audio";
    case AUDIO_DEVICE_TYPE_MIC:
      return "Microphone";
    case AUDIO_DEVICE_TYPE_USB_HEADSET:
      return "USB Headset";
    case AUDIO_DEVICE_TYPE_DISPLAY_PORT:
      return "DisplayPort";
    case AUDIO_DEVICE_TYPE_REMOTE_CAST:
      return "Remote Audio";
    case AUDIO_DEVICE_TYPE_USB_DEVICE:
      return "USB Audio";
    case AUDIO_DEVICE_TYPE_ACCESSORY:
      return "Accessory";
    case AUDIO_DEVICE_TYPE_HDMI:
      return "HDMI";
    case AUDIO_DEVICE_TYPE_LINE_DIGITAL:
      return "Digital Audio";
    case AUDIO_DEVICE_TYPE_HEARING_AID:
      return "Hearing Aid";
    case AUDIO_DEVICE_TYPE_NEARLINK:
      return "NearLink";
    default:
      return input ? "Microphone" : "Speaker";
  }
}

struct EnhancedRouting {
  using Result = OH_AudioCommon_Result;
  using Manager = OH_AudioDeviceEnhanceManager;
  using GetManager = Result (*)(Manager**);
  using IsSupported = Result (*)(Manager*, bool*);
  using SelectInput = Result (*)(Manager*,
                                 OH_AudioCapturer*,
                                 OH_AudioDeviceDescriptor*);
  using SelectOutput = Result (*)(Manager*,
                                  OH_AudioRenderer*,
                                  OH_AudioDeviceDescriptor*);

  GetManager get = reinterpret_cast<GetManager>(
      ResolveAudioSymbol("OH_AudioManager_GetAudioDeviceEnhanceManager"));
  IsSupported supported = reinterpret_cast<IsSupported>(ResolveAudioSymbol(
      "OH_AudioDeviceEnhanceManager_IsEnhancedRoutingSupported"));
  SelectInput input = reinterpret_cast<SelectInput>(ResolveAudioSymbol(
      "OH_AudioDeviceEnhanceManager_SelectInputDeviceForAudioCapturer"));
  SelectOutput output = reinterpret_cast<SelectOutput>(ResolveAudioSymbol(
      "OH_AudioDeviceEnhanceManager_SelectOutputDeviceForAudioRenderer"));

  Manager* ForDirection(bool is_input) const {
    Manager* manager = nullptr;
    bool enabled = false;
    if (!get || !supported || (is_input ? !input : !output) ||
        get(&manager) != AUDIOCOMMON_RESULT_SUCCESS || !manager ||
        supported(manager, &enabled) != AUDIOCOMMON_RESULT_SUCCESS ||
        !enabled) {
      return nullptr;
    }
    return manager;
  }
};

const EnhancedRouting& RoutingApi() {
  static const EnhancedRouting api;
  return api;
}

class AvailableDevices {
 public:
  AvailableDevices() = default;
  AvailableDevices(const AvailableDevices&) = delete;
  AvailableDevices& operator=(const AvailableDevices&) = delete;

  ~AvailableDevices() {
    for (size_t i = 0; i < group_count_; ++i) {
      if (groups_[i]) {
        OH_AudioRoutingManager_ReleaseDevices(manager_, groups_[i]);
      }
    }
  }

  bool Load(bool input) {
    if (OH_AudioManager_GetAudioRoutingManager(&manager_) !=
            AUDIOCOMMON_RESULT_SUCCESS ||
        !manager_) {
      return false;
    }
    const std::array<OH_AudioDevice_Usage, 2> usages =
        input ? std::array<OH_AudioDevice_Usage, 2>{AUDIO_DEVICE_USAGE_CALL_INPUT,
                                                  AUDIO_DEVICE_USAGE_MEDIA_INPUT}
              : std::array<OH_AudioDevice_Usage, 2>{
                    AUDIO_DEVICE_USAGE_MEDIA_OUTPUT,
                    AUDIO_DEVICE_USAGE_CALL_OUTPUT};
    for (auto usage : usages) {
      OH_AudioDeviceDescriptorArray* array = nullptr;
      if (OH_AudioRoutingManager_GetAvailableDevices(manager_, usage, &array) ==
              AUDIOCOMMON_RESULT_SUCCESS &&
          array) {
        if (array->size == 0 || array->descriptors) {
          groups_[group_count_++] = array;
        } else {
          OH_AudioRoutingManager_ReleaseDevices(manager_, array);
        }
      }
    }
    return group_count_ > 0;
  }

  template <typename Fn>
  void ForEach(Fn&& fn) const {
    for (size_t i = 0; i < group_count_; ++i) {
      auto* group = groups_[i];
      if (!group || !group->descriptors) {
        continue;
      }
      // SAFETY: The routing manager owns exactly size entries until
      // ReleaseDevices.
      auto descriptors =
          UNSAFE_BUFFERS(base::span(group->descriptors, group->size));
      for (auto* device : descriptors) {
        if (device) {
          fn(device);
        }
      }
    }
  }

  OH_AudioDeviceDescriptor* Find(uint32_t id) const {
    OH_AudioDeviceDescriptor* found = nullptr;
    ForEach([&](OH_AudioDeviceDescriptor* device) {
      if (found) {
        return;
      }
      uint32_t candidate = 0;
      if (OH_AudioDeviceDescriptor_GetDeviceId(device, &candidate) ==
              AUDIOCOMMON_RESULT_SUCCESS &&
          candidate == id) {
        found = device;
      }
    });
    return found;
  }

 private:
  OH_AudioRoutingManager* manager_ = nullptr;
  std::array<OH_AudioDeviceDescriptorArray*, 2> groups_{};
  size_t group_count_ = 0;
};

}  // namespace

bool IsOhosEnhancedRoutingSupported(bool input) {
  return RoutingApi().ForDirection(input) != nullptr;
}

bool GetSelectableOhosAudioDevices(bool input, AudioDeviceNames* names) {
  if (!names || !IsOhosEnhancedRoutingSupported(input)) {
    return false;
  }
  AvailableDevices available;
  if (!available.Load(input)) {
    return false;
  }
  available.ForEach([&](OH_AudioDeviceDescriptor* device) {
    uint32_t id = 0;
    if (OH_AudioDeviceDescriptor_GetDeviceId(device, &id) !=
        AUDIOCOMMON_RESULT_SUCCESS) {
      return;
    }
    std::string unique_id = base::NumberToString(id);
    if (std::any_of(names->begin(), names->end(), [&](const auto& entry) {
          return entry.unique_id == unique_id;
        })) {
      return;
    }
    char* label = nullptr;
    if (OH_AudioDeviceDescriptor_GetDeviceDisplayName(device, &label) !=
            AUDIOCOMMON_RESULT_SUCCESS ||
        !label || !*label) {
      label = nullptr;
      if (OH_AudioDeviceDescriptor_GetDeviceName(device, &label) !=
              AUDIOCOMMON_RESULT_SUCCESS ||
          !label || !*label) {
        label = const_cast<char*>(FallbackDeviceLabel(device, input));
      }
    }
    names->emplace_back(label, std::move(unique_id));
  });
  return true;
}

std::string GetDefaultOhosAudioDeviceId(bool input) {
  OH_AudioRoutingManager* manager = nullptr;
  if (OH_AudioManager_GetAudioRoutingManager(&manager) !=
          AUDIOCOMMON_RESULT_SUCCESS ||
      !manager) {
    return std::string();
  }
  OH_AudioDeviceDescriptorArray* devices = nullptr;
  OH_AudioCommon_Result result = AUDIOCOMMON_RESULT_ERROR_SYSTEM;
  if (input) {
    result = OH_AudioRoutingManager_GetPreferredInputDevice(
        manager, AUDIOSTREAM_SOURCE_TYPE_MIC, &devices);
    if ((result != AUDIOCOMMON_RESULT_SUCCESS || !devices ||
         devices->size == 0) &&
        devices) {
      OH_AudioRoutingManager_ReleaseDevices(manager, devices);
      devices = nullptr;
    }
    if (!devices) {
      result = OH_AudioRoutingManager_GetPreferredInputDevice(
          manager, AUDIOSTREAM_SOURCE_TYPE_VOICE_COMMUNICATION, &devices);
    }
  } else {
    result = OH_AudioRoutingManager_GetPreferredOutputDevice(
        manager, AUDIOSTREAM_USAGE_MUSIC, &devices);
  }
  std::string device_id;
  if (result == AUDIOCOMMON_RESULT_SUCCESS && devices && devices->descriptors &&
      devices->size > 0 && devices->descriptors[0]) {
    uint32_t id = 0;
    if (OH_AudioDeviceDescriptor_GetDeviceId(devices->descriptors[0], &id) ==
        AUDIOCOMMON_RESULT_SUCCESS) {
      device_id = base::NumberToString(id);
    }
  }
  if (devices) {
    OH_AudioRoutingManager_ReleaseDevices(manager, devices);
  }
  return device_id;
}

bool IsOhosAudioDeviceAvailable(bool input, uint32_t id) {
  AvailableDevices available;
  if (!available.Load(input)) {
    return true;
  }
  return available.Find(id) != nullptr;
}

bool SelectOhosAudioInput(uint32_t id, OH_AudioCapturer* capturer) {
  auto* manager = RoutingApi().ForDirection(true);
  AvailableDevices available;
  if (!manager || !capturer || !available.Load(true)) {
    return false;
  }
  auto* device = available.Find(id);
  return device && RoutingApi().input(manager, capturer, device) ==
                       AUDIOCOMMON_RESULT_SUCCESS;
}

bool SelectOhosAudioOutput(uint32_t id, OH_AudioRenderer* renderer) {
  auto* manager = RoutingApi().ForDirection(false);
  AvailableDevices available;
  if (!manager || !renderer || !available.Load(false)) {
    return false;
  }
  auto* device = available.Find(id);
  return device && RoutingApi().output(manager, renderer, device) ==
                       AUDIOCOMMON_RESULT_SUCCESS;
}

OH_AudioChannelLayout ChannelLayoutToOhos(ChannelLayout layout) {
  static constexpr std::pair<ChannelLayout, OH_AudioChannelLayout> kMapping[] = {
      {CHANNEL_LAYOUT_MONO, CH_LAYOUT_MONO},
      {CHANNEL_LAYOUT_STEREO, CH_LAYOUT_STEREO},
      {CHANNEL_LAYOUT_2POINT1, CH_LAYOUT_2POINT1},
      {CHANNEL_LAYOUT_SURROUND, CH_LAYOUT_SURROUND},
      {CHANNEL_LAYOUT_3_1, CH_LAYOUT_3POINT1},
      {CHANNEL_LAYOUT_4_0, CH_LAYOUT_4POINT0},
      {CHANNEL_LAYOUT_2_2, CH_LAYOUT_QUAD_SIDE},
      {CHANNEL_LAYOUT_QUAD, CH_LAYOUT_QUAD},
      {CHANNEL_LAYOUT_5_0, CH_LAYOUT_5POINT0},
      {CHANNEL_LAYOUT_5_0_BACK, CH_LAYOUT_5POINT0_BACK},
      {CHANNEL_LAYOUT_5_1, CH_LAYOUT_5POINT1},
      {CHANNEL_LAYOUT_5_1_BACK, CH_LAYOUT_5POINT1_BACK},
      {CHANNEL_LAYOUT_7_1, CH_LAYOUT_7POINT1},
  };
  for (const auto& entry : kMapping) {
    if (entry.first == layout) {
      return entry.second;
    }
  }
  return CH_LAYOUT_UNKNOWN;
}

void PreloadOhosAudioThreadQoS() {
  if (g_qos_preloaded.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  void* handle = dlopen("libqos.so", RTLD_LAZY | RTLD_LOCAL);
  if (!handle) {
    handle = dlopen("libqos.z.so", RTLD_LAZY | RTLD_LOCAL);
  }
  if (handle) {
    g_set_qos_fn.store(reinterpret_cast<SetThreadQoSFn>(
                           dlsym(handle, "OH_QoS_SetThreadQoS")),
                       std::memory_order_release);
  }
}

void ApplyOhosAudioThreadQoS() {
  thread_local int attempts = 0;
  if (attempts >= 3) {
    return;
  }
  auto* set_qos = g_set_qos_fn.load(std::memory_order_acquire);
  if (!set_qos) {
    return;
  }
  constexpr int kQosUserInteractive = 5;
  if (set_qos(kQosUserInteractive) == 0) {
    attempts = 3;
  } else {
    ++attempts;
  }
}

}  // namespace media
