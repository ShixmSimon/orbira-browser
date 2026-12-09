// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/audio/ohos/audio_manager_ohos.h"

#include <ohaudio/native_audio_routing_manager.h>

#include <memory>
#include <optional>
#include <utility>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/lock.h"
#include "base/system/system_monitor.h"
#include "base/task/bind_post_task.h"
#include "media/audio/audio_device_description.h"
#include "media/audio/audio_device_name.h"
#include "media/audio/fake_audio_manager.h"
#include "media/audio/ohos/ohos_audio_input.h"
#include "media/audio/ohos/ohos_audio_output.h"
#include "media/audio/ohos/ohos_audio_route.h"
#include "media/base/audio_latency.h"
#include "media/base/channel_layout.h"
#include "media/base/media_switches.h"

namespace media {

namespace {

constexpr int kDefaultSampleRate = 48000;
constexpr int kDefaultFramesPerBuffer = 480;

// The OHAudio hotplug callback has no user-data argument and runs on a system
// thread. The callback only schedules work on the current manager's audio
// thread; shutdown detaches it and invalidates any already scheduled tasks.
struct DeviceChangeSubscription {
  base::Lock lock;
  base::RepeatingCallback<void(bool)> notify GUARDED_BY(lock);
  std::atomic<bool> mic_blocked{false};
};

DeviceChangeSubscription& GetDeviceChangeSubscription() {
  static base::NoDestructor<DeviceChangeSubscription> subscription;
  return *subscription;
}

void OnOhosMicBlockStatusChanged(OH_AudioDeviceDescriptorArray* devices,
                                 OH_AudioDevice_BlockStatus status,
                                 void* /*user_data*/) {
  auto& subscription = GetDeviceChangeSubscription();
  subscription.mic_blocked.store(status == AUDIO_DEVICE_BLOCKED,
                                 std::memory_order_relaxed);
  if (devices) {
    OH_AudioRoutingManager* manager = nullptr;
    if (OH_AudioManager_GetAudioRoutingManager(&manager) ==
            AUDIOCOMMON_RESULT_SUCCESS &&
        manager) {
      OH_AudioRoutingManager_ReleaseDevices(manager, devices);
    }
  }
}

int32_t OnOhosDevicesChanged(OH_AudioDevice_ChangeType,
                             OH_AudioDeviceDescriptorArray* devices) {
  bool output_changed = false;
  if (devices && devices->descriptors) {
    // SAFETY: OHAudio owns this array and supplies its count for the callback.
    auto descriptors =
        UNSAFE_BUFFERS(base::span(devices->descriptors, devices->size));
    for (auto* descriptor : descriptors) {
      OH_AudioDevice_Role role;
      if (descriptor &&
          OH_AudioDeviceDescriptor_GetDeviceRole(descriptor, &role) ==
              AUDIOCOMMON_RESULT_SUCCESS &&
          role == AUDIO_DEVICE_ROLE_OUTPUT) {
        output_changed = true;
        break;
      }
    }
  }
  OH_AudioRoutingManager* manager = nullptr;
  if (devices && OH_AudioManager_GetAudioRoutingManager(&manager) ==
                     AUDIOCOMMON_RESULT_SUCCESS) {
    OH_AudioRoutingManager_ReleaseDevices(manager, devices);
  }
  auto& subscription = GetDeviceChangeSubscription();
  base::AutoLock lock(subscription.lock);
  if (subscription.notify) {
    subscription.notify.Run(output_changed);
  }
  return 0;
}

std::optional<uint32_t> ParseDeviceId(const std::string& device_id) {
  unsigned int id;
  if (!base::StringToUint(device_id, &id) ||
      base::NumberToString(id) != device_id) {
    return std::nullopt;
  }
  return id;
}

}  // namespace

AudioManagerOhos::AudioManagerOhos(std::unique_ptr<AudioThread> audio_thread,
                                   AudioLogFactory* audio_log_factory)
    : AudioManagerBase(std::move(audio_thread), audio_log_factory) {}

AudioManagerOhos::~AudioManagerOhos() = default;

bool AudioManagerOhos::HasAudioOutputDevices() {
  return true;
}

bool AudioManagerOhos::HasAudioInputDevices() {
  return true;
}

AudioParameters AudioManagerOhos::GetInputStreamParameters(
    const std::string& device_id) {
  AudioParameters params(AudioParameters::AUDIO_PCM_LOW_LATENCY,
                         ChannelLayoutConfig::Mono(), kDefaultSampleRate,
                         kDefaultFramesPerBuffer);
  params.set_effects(AudioParameters::ECHO_CANCELLER);
  return params;
}

const std::string_view AudioManagerOhos::GetName() {
  return "OHAudio";
}

AudioOutputStream* AudioManagerOhos::MakeLinearOutputStream(
    const AudioParameters& params,
    const LogCallback& log_callback) {
  StartDeviceMonitor();
  return new OhosAudioOutputStream(this, params);
}

AudioOutputStream* AudioManagerOhos::MakeLowLatencyOutputStream(
    const AudioParameters& params,
    const std::string& device_id,
    const LogCallback& log_callback) {
  StartDeviceMonitor();
  const bool is_communications =
      device_id == AudioDeviceDescription::kCommunicationsDeviceId;
  if (AudioDeviceDescription::IsDefaultDevice(device_id) || is_communications) {
    return new OhosAudioOutputStream(this, params, std::nullopt,
                                     is_communications);
  }
  auto id = ParseDeviceId(device_id);
  return id ? new OhosAudioOutputStream(this, params, id) : nullptr;
}

AudioInputStream* AudioManagerOhos::MakeLinearInputStream(
    const AudioParameters& params,
    const std::string& device_id,
    const LogCallback& log_callback) {
  StartDeviceMonitor();
  if (AudioDeviceDescription::IsDefaultDevice(device_id) ||
      device_id == AudioDeviceDescription::kCommunicationsDeviceId) {
    return new OhosAudioInputStream(this, params);
  }
  auto id = ParseDeviceId(device_id);
  return id ? new OhosAudioInputStream(this, params, id) : nullptr;
}

AudioInputStream* AudioManagerOhos::MakeLowLatencyInputStream(
    const AudioParameters& params,
    const std::string& device_id,
    const LogCallback& log_callback) {
  return MakeLinearInputStream(params, device_id, log_callback);
}

std::string AudioManagerOhos::GetDefaultInputDeviceID() {
  StartDeviceMonitor();
  if (!IsOhosEnhancedRoutingSupported(/*input=*/true)) {
    return std::string();
  }
  const std::string id = GetDefaultOhosAudioDeviceId(/*input=*/true);
  const auto parsed = ParseDeviceId(id);
  return (parsed && IsOhosAudioDeviceAvailable(/*input=*/true, *parsed))
             ? id
             : std::string();
}

std::string AudioManagerOhos::GetDefaultOutputDeviceID() {
  StartDeviceMonitor();
  if (!IsOhosEnhancedRoutingSupported(/*input=*/false)) {
    return std::string();
  }
  const std::string id = GetDefaultOhosAudioDeviceId(/*input=*/false);
  const auto parsed = ParseDeviceId(id);
  return (parsed && IsOhosAudioDeviceAvailable(/*input=*/false, *parsed))
             ? id
             : std::string();
}

void AudioManagerOhos::IncrementCommunicationInputCount() {
  communication_input_count_.fetch_add(1, std::memory_order_relaxed);
}

void AudioManagerOhos::DecrementCommunicationInputCount() {
  const int prev =
      communication_input_count_.fetch_sub(1, std::memory_order_relaxed);
  DCHECK_GT(prev, 0);
}

bool AudioManagerOhos::IsCommunicationModeEnabled() const {
  return communication_input_count_.load(std::memory_order_relaxed) > 0;
}

bool AudioManagerOhos::IsMicBlocked() const {
  return GetDeviceChangeSubscription().mic_blocked.load(
      std::memory_order_relaxed);
}

bool AudioManagerOhos::GetAudioInputDeviceNames(
    AudioDeviceNames* device_names) {
  return GetDeviceNames(/*input=*/true, device_names);
}

bool AudioManagerOhos::GetAudioOutputDeviceNames(
    AudioDeviceNames* device_names) {
  return GetDeviceNames(/*input=*/false, device_names);
}

bool AudioManagerOhos::GetDeviceNames(bool input,
                                      AudioDeviceNames* device_names) {
  DCHECK(GetTaskRunner()->BelongsToCurrentThread());
  if (!device_names) {
    return false;
  }
  if (input && base::CommandLine::ForCurrentProcess()->HasSwitch(
                   switches::kDisableAudioInput)) {
    return true;
  }

  StartDeviceMonitor();
  device_names->emplace_back(std::string(),
                             AudioDeviceDescription::kDefaultDeviceId);
  GetSelectableOhosAudioDevices(input, device_names);
  return true;
}

void AudioManagerOhos::StartDeviceMonitor() {
  if (monitoring_devices_) {
    return;
  }
  OH_AudioRoutingManager* manager = nullptr;
  if (OH_AudioManager_GetAudioRoutingManager(&manager) !=
          AUDIOCOMMON_RESULT_SUCCESS ||
      !manager) {
    return;
  }
  last_preferred_output_id_ = GetDefaultOhosAudioDeviceId(/*input=*/false);
  bool mic_block_supported = false;
  if (OH_AudioRoutingManager_IsMicBlockDetectionSupported(
          manager, &mic_block_supported) == AUDIOCOMMON_RESULT_SUCCESS &&
      mic_block_supported) {
    OH_AudioRoutingManager_SetMicBlockStatusCallback(
        manager, &OnOhosMicBlockStatusChanged, nullptr);
  }
  auto& subscription = GetDeviceChangeSubscription();
  {
    base::AutoLock lock(subscription.lock);
    if (subscription.notify) {
      return;
    }
    subscription.notify = base::BindPostTask(
        GetTaskRunner(),
        base::BindRepeating(&AudioManagerOhos::OnDevicesChanged,
                            weak_factory_.GetWeakPtr()));
  }
  if (OH_AudioRoutingManager_RegisterDeviceChangeCallback(
          manager, AUDIO_DEVICE_FLAG_ALL, OnOhosDevicesChanged) ==
      AUDIOCOMMON_RESULT_SUCCESS) {
    monitoring_devices_ = true;
  } else {
    base::AutoLock lock(subscription.lock);
    subscription.notify.Reset();
  }
}

void AudioManagerOhos::OnDevicesChanged(bool output_changed) {
  DCHECK(GetTaskRunner()->BelongsToCurrentThread());
  if (auto* monitor = base::SystemMonitor::Get()) {
    monitor->ProcessDevicesChanged(base::SystemMonitor::DEVTYPE_AUDIO);
  }
  if (output_changed) {
    std::string preferred_output_id =
        GetDefaultOhosAudioDeviceId(/*input=*/false);
    const bool preferred_changed = last_preferred_output_id_.empty() ||
                                   preferred_output_id.empty() ||
                                   preferred_output_id !=
                                       last_preferred_output_id_;
    last_preferred_output_id_ = std::move(preferred_output_id);
    if (preferred_changed) {
      NotifyAllOutputDeviceChangeListeners();
    }
  }
}

void AudioManagerOhos::ShutdownOnAudioThread() {
  if (monitoring_devices_) {
    OH_AudioRoutingManager* manager = nullptr;
    if (OH_AudioManager_GetAudioRoutingManager(&manager) ==
            AUDIOCOMMON_RESULT_SUCCESS &&
        manager) {
      OH_AudioRoutingManager_UnregisterDeviceChangeCallback(
          manager, OnOhosDevicesChanged);
    }
    auto& subscription = GetDeviceChangeSubscription();
    base::AutoLock lock(subscription.lock);
    subscription.notify.Reset();
    monitoring_devices_ = false;
  }
  weak_factory_.InvalidateWeakPtrs();
  AudioManagerBase::ShutdownOnAudioThread();
}

AudioParameters AudioManagerOhos::GetPreferredOutputStreamParameters(
    const std::string& output_device_id,
    const AudioParameters& input_params) {
  StartDeviceMonitor();
  const int sample_rate = kDefaultSampleRate;
  ChannelLayoutConfig channel_layout_config = ChannelLayoutConfig::Stereo();
  AudioLatency::Type latency_type = AudioLatency::Type::kPlayback;
  if (input_params.IsValid()) {
    latency_type = input_params.latency_tag();
    if (input_params.channels() > 2 &&
        ChannelLayoutToOhos(input_params.channel_layout()) !=
            CH_LAYOUT_UNKNOWN) {
      channel_layout_config = input_params.channel_layout_config();
    }
  }
  int frames_per_buffer = GetUserBufferSize();
  if (frames_per_buffer <= 0) {
    if (latency_type == AudioLatency::Type::kPlayback) {
      const int preferred =
          input_params.IsValid() ? input_params.frames_per_buffer() : 0;
      frames_per_buffer =
          AudioLatency::GetHighLatencyBufferSize(sample_rate, preferred);
    } else {
      frames_per_buffer = kDefaultFramesPerBuffer;
    }
  }
  AudioParameters params(AudioParameters::AUDIO_PCM_LOW_LATENCY,
                         channel_layout_config, sample_rate, frames_per_buffer);
  params.set_latency_tag(latency_type);
  return params;
}

std::unique_ptr<AudioManager> CreateAudioManager(
    std::unique_ptr<AudioThread> audio_thread,
    AudioLogFactory* audio_log_factory) {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kDisableAudioOutput)) {
    return std::make_unique<FakeAudioManager>(std::move(audio_thread),
                                              audio_log_factory);
  }
  return std::make_unique<AudioManagerOhos>(std::move(audio_thread),
                                            audio_log_factory);
}

}  // namespace media
