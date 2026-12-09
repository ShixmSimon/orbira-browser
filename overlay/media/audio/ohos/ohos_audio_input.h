// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_AUDIO_OHOS_OHOS_AUDIO_INPUT_H_
#define MEDIA_AUDIO_OHOS_OHOS_AUDIO_INPUT_H_

#include <ohaudio/native_audiocapturer.h>
#include <stdint.h>

#include <memory>
#include <optional>
#include <string>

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
class AudioPushFifo;

class OhosAudioInputStream final : public AudioInputStream {
 public:
  OhosAudioInputStream(AudioManagerOhos* audio_manager,
                       const AudioParameters& params,
                       std::optional<uint32_t> device_id = std::nullopt);

  OhosAudioInputStream(const OhosAudioInputStream&) = delete;
  OhosAudioInputStream& operator=(const OhosAudioInputStream&) = delete;

  ~OhosAudioInputStream() override;

  OpenOutcome Open() override;
  void Start(AudioInputCallback* callback) override;
  void Stop() override;
  void Close() override;
  double GetMaxVolume() override;
  void SetVolume(double volume) override;
  double GetVolume() override;
  bool SetAutomaticGainControl(bool enabled) override;
  bool GetAutomaticGainControl() override;
  bool IsMuted() override;
  void SetOutputDeviceForAec(const std::string& output_device_id) override;

 private:
  using CallbackContext = OhosAudioCallbackContext<OhosAudioInputStream>;

  static void OnReadData(OH_AudioCapturer* capturer,
                         void* user_data,
                         void* buffer,
                         int32_t length);
  static void OnDeviceChange(OH_AudioCapturer* capturer,
                             void* user_data,
                             OH_AudioDeviceDescriptorArray* devices);
  static void OnInterruptEvent(OH_AudioCapturer* capturer,
                               void* user_data,
                               OH_AudioInterrupt_ForceType type,
                               OH_AudioInterrupt_Hint hint);
  static void OnError(OH_AudioCapturer* capturer,
                      void* user_data,
                      OH_AudioStream_Result error);

  bool InitializeCapturer();
  void CaptureData(OH_AudioCapturer* capturer, void* buffer, int32_t length);
  void DeliverFifoBlock(const AudioBus& output_bus, int frame_delay);
  base::TimeTicks ComputePacketEndTimeLocked(OH_AudioCapturer* capturer,
                                             int frames)
      EXCLUSIVE_LOCKS_REQUIRED(lock_);
  void UpdateOverflowGlitchesLocked(OH_AudioCapturer* capturer)
      EXCLUSIVE_LOCKS_REQUIRED(lock_);
  void HandleDeviceChange(uint32_t current_device_id, bool valid_device);
  void HandleInterruptEvent(OH_AudioInterrupt_ForceType type,
                            OH_AudioInterrupt_Hint hint);
  void ResumeFromInterrupt();
  void ReportError(AudioInputCallback::Error error);
  void ReleaseCapturer();

  SEQUENCE_CHECKER(sequence_checker_);

  const raw_ptr<AudioManagerOhos> audio_manager_;
  const AudioParameters params_;
  const std::optional<uint32_t> device_id_;
  OH_AudioCapturer* capturer_ = nullptr;
  std::shared_ptr<CallbackContext> callback_context_;
  std::unique_ptr<AudioBus> scratch_bus_;
  std::unique_ptr<AudioBus> input_wrapper_;
  std::unique_ptr<AudioPushFifo> audio_fifo_;
  bool opened_ = false;
  bool started_ = false;
  bool registered_comm_mode_ = false;

  base::Lock lock_;
  enum class RouteState { kUnselected, kMonitoring, kLost };
  RouteState route_state_ GUARDED_BY(lock_) = RouteState::kUnselected;
  bool interrupted_pause_ GUARDED_BY(lock_) = false;
  bool interrupted_stop_ GUARDED_BY(lock_) = false;
  raw_ptr<AudioInputCallback> callback_ GUARDED_BY(lock_) = nullptr;
  base::TimeTicks last_capture_time_ GUARDED_BY(lock_);
  base::TimeTicks current_block_time_ GUARDED_BY(lock_);
  int fifo_queued_frames_ GUARDED_BY(lock_) = 0;
  int64_t last_frame_position_ GUARDED_BY(lock_) = 0;
  int64_t frame_position_wrap_offset_ GUARDED_BY(lock_) = 0;
  uint32_t last_overflow_count_ GUARDED_BY(lock_) = 0;
  AudioGlitchInfo pending_glitch_info_ GUARDED_BY(lock_);

  base::WeakPtr<OhosAudioInputStream> weak_this_;
  base::WeakPtrFactory<OhosAudioInputStream> weak_factory_{this};
};

}  // namespace media

#endif  // MEDIA_AUDIO_OHOS_OHOS_AUDIO_INPUT_H_
