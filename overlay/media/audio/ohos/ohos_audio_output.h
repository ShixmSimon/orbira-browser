// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_AUDIO_OHOS_OHOS_AUDIO_OUTPUT_H_
#define MEDIA_AUDIO_OHOS_OHOS_AUDIO_OUTPUT_H_

#include <ohaudio/native_audiorenderer.h>
#include <stdint.h>

#include <memory>
#include <optional>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "media/audio/audio_io.h"
#include "media/audio/ohos/ohos_audio_route.h"
#include "media/base/audio_glitch_info.h"
#include "media/base/audio_parameters.h"

namespace media {

class AudioBus;
class AudioManagerOhos;
class AudioPullFifo;

class OhosAudioOutputStream final : public AudioOutputStream {
 public:
  OhosAudioOutputStream(AudioManagerOhos* audio_manager,
                        const AudioParameters& params,
                        std::optional<uint32_t> device_id = std::nullopt,
                        bool force_communication = false);

  OhosAudioOutputStream(const OhosAudioOutputStream&) = delete;
  OhosAudioOutputStream& operator=(const OhosAudioOutputStream&) = delete;

  ~OhosAudioOutputStream() override;

  bool Open() override;
  void Start(AudioSourceCallback* callback) override;
  void Stop() override;
  void SetVolume(double volume) override;
  void GetVolume(double* volume) override;
  void Close() override;
  void Flush() override;

 private:
  using CallbackContext = OhosAudioCallbackContext<OhosAudioOutputStream>;

  static OH_AudioData_Callback_Result OnWriteData(OH_AudioRenderer* renderer,
                                                  void* user_data,
                                                  void* buffer,
                                                  int32_t length);
  static void OnDeviceChange(OH_AudioRenderer* renderer,
                             void* user_data,
                             OH_AudioStream_DeviceChangeReason reason);
  static void OnInterruptEvent(OH_AudioRenderer* renderer,
                               void* user_data,
                               OH_AudioInterrupt_ForceType type,
                               OH_AudioInterrupt_Hint hint);
  static void OnError(OH_AudioRenderer* renderer,
                      void* user_data,
                      OH_AudioStream_Result error);

  OH_AudioData_Callback_Result FillBuffer(void* buffer, int32_t length);
  void RefillFifo(int frame_delay, AudioBus* destination);
  base::TimeDelta ComputeOutputDelayLocked() EXCLUSIVE_LOCKS_REQUIRED(lock_);
  void UpdateUnderflowGlitchesLocked() EXCLUSIVE_LOCKS_REQUIRED(lock_);
  void HandleDeviceChange(OH_AudioStream_DeviceChangeReason reason);
  void HandleInterruptEvent(OH_AudioInterrupt_ForceType type,
                            OH_AudioInterrupt_Hint hint);
  void ResumeFromInterrupt();
  void ReportError(AudioSourceCallback::ErrorType type);

  SEQUENCE_CHECKER(sequence_checker_);

  const raw_ptr<AudioManagerOhos> audio_manager_;
  const AudioParameters params_;
  const std::optional<uint32_t> device_id_;
  const bool force_communication_;
  OH_AudioRenderer* renderer_ = nullptr;
  std::shared_ptr<CallbackContext> callback_context_;
  std::unique_ptr<AudioBus> audio_bus_;
  std::unique_ptr<AudioPullFifo> pull_fifo_;

  base::Lock lock_;
  bool route_lost_ GUARDED_BY(lock_) = false;
  bool interrupted_pause_ GUARDED_BY(lock_) = false;
  bool interrupted_stop_ GUARDED_BY(lock_) = false;
  raw_ptr<AudioSourceCallback> callback_ GUARDED_BY(lock_) = nullptr;
  double volume_ GUARDED_BY(lock_) = 1.0;
  double ducking_scale_ GUARDED_BY(lock_) = 1.0;
  uint64_t frames_written_since_reset_ GUARDED_BY(lock_) = 0;
  int64_t last_frame_position_ GUARDED_BY(lock_) = 0;
  int64_t frame_position_wrap_offset_ GUARDED_BY(lock_) = 0;
  uint32_t last_underflow_count_ GUARDED_BY(lock_) = 0;
  AudioGlitchInfo pending_glitch_info_ GUARDED_BY(lock_);
  base::TimeDelta current_callback_delay_ GUARDED_BY(lock_);
  int64_t current_callback_frames_ GUARDED_BY(lock_) = 0;

  base::WeakPtr<OhosAudioOutputStream> weak_this_;
  base::WeakPtrFactory<OhosAudioOutputStream> weak_factory_{this};
};

}  // namespace media

#endif  // MEDIA_AUDIO_OHOS_OHOS_AUDIO_OUTPUT_H_
