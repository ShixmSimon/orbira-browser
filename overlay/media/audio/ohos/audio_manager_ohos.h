// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_AUDIO_OHOS_AUDIO_MANAGER_OHOS_H_
#define MEDIA_AUDIO_OHOS_AUDIO_MANAGER_OHOS_H_

#include <atomic>
#include <memory>
#include <string>

#include "base/memory/weak_ptr.h"
#include "media/audio/audio_manager_base.h"

namespace media {

class MEDIA_EXPORT AudioManagerOhos final : public AudioManagerBase {
 public:
  AudioManagerOhos(std::unique_ptr<AudioThread> audio_thread,
                   AudioLogFactory* audio_log_factory);

  AudioManagerOhos(const AudioManagerOhos&) = delete;
  AudioManagerOhos& operator=(const AudioManagerOhos&) = delete;

  ~AudioManagerOhos() override;

  bool HasAudioOutputDevices() override;
  bool HasAudioInputDevices() override;
  AudioParameters GetInputStreamParameters(
      const std::string& device_id) override;
  const std::string_view GetName() override;

  AudioOutputStream* MakeLinearOutputStream(
      const AudioParameters& params,
      const LogCallback& log_callback) override;
  AudioOutputStream* MakeLowLatencyOutputStream(
      const AudioParameters& params,
      const std::string& device_id,
      const LogCallback& log_callback) override;
  AudioInputStream* MakeLinearInputStream(
      const AudioParameters& params,
      const std::string& device_id,
      const LogCallback& log_callback) override;
  AudioInputStream* MakeLowLatencyInputStream(
      const AudioParameters& params,
      const std::string& device_id,
      const LogCallback& log_callback) override;
  std::string GetDefaultInputDeviceID() override;
  std::string GetDefaultOutputDeviceID() override;

  void IncrementCommunicationInputCount();
  void DecrementCommunicationInputCount();
  bool IsCommunicationModeEnabled() const;
  bool IsMicBlocked() const;

 protected:
  bool GetAudioInputDeviceNames(AudioDeviceNames* device_names) override;
  bool GetAudioOutputDeviceNames(AudioDeviceNames* device_names) override;
  void ShutdownOnAudioThread() override;
  AudioParameters GetPreferredOutputStreamParameters(
      const std::string& output_device_id,
      const AudioParameters& input_params) override;

 private:
  bool GetDeviceNames(bool input, AudioDeviceNames* device_names);
  void StartDeviceMonitor();
  void OnDevicesChanged(bool output_changed);

  bool monitoring_devices_ = false;
  std::string last_preferred_output_id_;
  std::atomic<int> communication_input_count_{0};
  base::WeakPtrFactory<AudioManagerOhos> weak_factory_{this};
};

}  // namespace media

#endif  // MEDIA_AUDIO_OHOS_AUDIO_MANAGER_OHOS_H_
