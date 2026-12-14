// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/audio/ohos/ohos_audio_output.h"

#include <ohaudio/native_audiostreambuilder.h>
#include <time.h>

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <thread>
#include <utility>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/time/time.h"
#include "media/audio/ohos/audio_manager_ohos.h"
#include "media/audio/ohos/ohos_audio_route.h"
#include "media/base/audio_bus.h"
#include "media/base/audio_latency.h"
#include "media/base/audio_pull_fifo.h"
#include "media/base/audio_sample_types.h"
#include "media/base/audio_timestamp_helper.h"

namespace media {

namespace {

bool IsSuccess(OH_AudioStream_Result result) {
  return result == AUDIOSTREAM_SUCCESS;
}

int64_t NowMonotonicNs() {
  struct timespec ts = {};
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0;
  }
  return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

}  // namespace

OhosAudioOutputStream::OhosAudioOutputStream(AudioManagerOhos* audio_manager,
                                             const AudioParameters& params,
                                             std::optional<uint32_t> device_id,
                                             bool force_communication)
    : audio_manager_(audio_manager),
      params_(params),
      device_id_(device_id),
      force_communication_(force_communication) {
  CHECK(audio_manager_);
  CHECK(params_.IsValid());
}

OhosAudioOutputStream::~OhosAudioOutputStream() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!renderer_);
  base::AutoLock auto_lock(lock_);
  DCHECK(!callback_);
}

bool OhosAudioOutputStream::Open() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!renderer_);

  PreloadOhosAudioThreadQoS();
  weak_this_ = weak_factory_.GetWeakPtr();

  {
    base::AutoLock auto_lock(lock_);
    route_lost_.store(false, std::memory_order_release);
    interrupted_pause_ = false;
    interrupted_stop_ = false;
    ducking_scale_.store(1.0, std::memory_order_release);
    use_audio_timestamp_info_ = true;
    fifo_buffered_frames_ = 0;
    frames_written_since_reset_ = 0;
    last_frame_position_ = 0;
    frame_position_wrap_offset_ = 0;
    last_underflow_count_ = 0;
    pending_glitch_info_ = {};
  }

  callback_context_ = std::make_shared<CallbackContext>(this);
  void* context_raw = callback_context_.get();

  const bool is_playback =
      params_.format() == AudioParameters::AUDIO_PCM_LINEAR ||
      params_.latency_tag() == AudioLatency::Type::kPlayback;
  const bool use_voice_comm = force_communication_ ||
                              params_.latency_tag() == AudioLatency::Type::kRtc ||
                              audio_manager_->IsCommunicationModeEnabled();
  const auto stream_usage = use_voice_comm ? AUDIOSTREAM_USAGE_VOICE_COMMUNICATION
                                           : AUDIOSTREAM_USAGE_MUSIC;
  const OH_AudioChannelLayout channel_layout =
      ChannelLayoutToOhos(params_.channel_layout());

  auto try_generate_renderer = [&](OH_AudioStream_LatencyMode mode,
                                   bool set_frame_size) {
    OH_AudioStreamBuilder* builder = nullptr;
    if (!IsSuccess(
            OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER))) {
      LOG(ERROR) << "OHAudio failed to create a renderer builder";
      return false;
    }
    const bool ok =
        IsSuccess(OH_AudioStreamBuilder_SetSamplingRate(
            builder, params_.sample_rate())) &&
        IsSuccess(
            OH_AudioStreamBuilder_SetChannelCount(builder, params_.channels())) &&
        (channel_layout == CH_LAYOUT_UNKNOWN ||
         IsSuccess(
             OH_AudioStreamBuilder_SetChannelLayout(builder, channel_layout))) &&
        IsSuccess(OH_AudioStreamBuilder_SetSampleFormat(
            builder, AUDIOSTREAM_SAMPLE_S16LE)) &&
        IsSuccess(OH_AudioStreamBuilder_SetEncodingType(
            builder, AUDIOSTREAM_ENCODING_TYPE_RAW)) &&
        IsSuccess(OH_AudioStreamBuilder_SetLatencyMode(builder, mode)) &&
        IsSuccess(
            OH_AudioStreamBuilder_SetRendererInfo(builder, stream_usage)) &&
        (!set_frame_size || params_.frames_per_buffer() <= 0 ||
         IsSuccess(OH_AudioStreamBuilder_SetFrameSizeInCallback(
             builder, params_.frames_per_buffer()))) &&
        IsSuccess(OH_AudioStreamBuilder_SetRendererWriteDataCallback(
            builder, &OhosAudioOutputStream::OnWriteData, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetRendererOutputDeviceChangeCallback(
            builder, &OhosAudioOutputStream::OnDeviceChange, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetRendererInterruptCallback(
            builder, &OhosAudioOutputStream::OnInterruptEvent, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetRendererErrorCallback(
            builder, &OhosAudioOutputStream::OnError, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer_));
    const OH_AudioStream_Result destroy_result =
        OH_AudioStreamBuilder_Destroy(builder);
    if (!IsSuccess(destroy_result)) {
      LOG(WARNING) << "OHAudio failed to destroy a renderer builder";
    }
    if (!ok && renderer_) {
      OH_AudioRenderer_Release(renderer_);
      renderer_ = nullptr;
    }
    return ok;
  };

  bool configured = try_generate_renderer(
      is_playback ? AUDIOSTREAM_LATENCY_MODE_NORMAL : AUDIOSTREAM_LATENCY_MODE_FAST,
      !is_playback);
  if (!configured && !is_playback) {
    LOG(WARNING)
        << "OHAudio fast output stream setup failed; falling back to normal";
    configured =
        try_generate_renderer(AUDIOSTREAM_LATENCY_MODE_NORMAL, false);
  }

  if (!configured) {
    LOG(ERROR) << "OHAudio failed to configure an output stream";
    if (renderer_) {
      OH_AudioRenderer_Release(renderer_);
      renderer_ = nullptr;
    }
    DetachAndRetainOhosCallbackContext(callback_context_,
                                       audio_manager_->GetTaskRunner());
    return false;
  }

  if (device_id_ && !SelectOhosAudioOutput(*device_id_, renderer_)) {
    LOG(ERROR) << "OHAudio failed to select output device " << *device_id_;
    if (renderer_) {
      OH_AudioRenderer_Release(renderer_);
      renderer_ = nullptr;
    }
    DetachAndRetainOhosCallbackContext(callback_context_,
                                       audio_manager_->GetTaskRunner());
    return false;
  }

  const double current_volume = volume_.load(std::memory_order_acquire);
  uint32_t initial_underflows = 0;
  if (IsSuccess(
          OH_AudioRenderer_GetUnderflowCount(renderer_, &initial_underflows))) {
    last_underflow_count_ = initial_underflows;
  }
  if (current_volume == 0.0) {
    OH_AudioRenderer_SetSilentModeAndMixWithOthers(renderer_, true);
  }

  audio_bus_ = AudioBus::Create(params_);
  pull_fifo_ = std::make_unique<AudioPullFifo>(
      params_.channels(), params_.frames_per_buffer(),
      base::BindRepeating(&OhosAudioOutputStream::RefillFifo,
                          base::Unretained(this)));
  return true;
}

void OhosAudioOutputStream::Start(AudioSourceCallback* callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(callback);

  {
    base::AutoLock auto_lock(lock_);
    CHECK(!callback_);
    if (route_lost_.load(std::memory_order_acquire)) {
      callback->OnError(AudioSourceCallback::ErrorType::kDeviceChange);
      return;
    }
    interrupted_pause_ = false;
    interrupted_stop_ = false;
    callback_ = callback;
  }
  rt_callback_ = callback;
  fifo_buffered_frames_ = 0;
  frames_written_since_reset_ = 0;
  last_frame_position_ = 0;
  frame_position_wrap_offset_ = 0;
  streaming_.store(true, std::memory_order_release);

  if (renderer_ && IsSuccess(OH_AudioRenderer_Start(renderer_))) {
    return;
  }

  streaming_.store(false, std::memory_order_release);
  while (fill_in_flight_.load(std::memory_order_acquire) != 0) {
    std::this_thread::yield();
  }
  rt_callback_ = nullptr;
  {
    base::AutoLock auto_lock(lock_);
    callback_ = nullptr;
  }
  callback->OnError(AudioSourceCallback::ErrorType::kUnknown);
}

void OhosAudioOutputStream::Stop() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  AudioSourceCallback* error_callback = nullptr;
  {
    base::AutoLock auto_lock(lock_);
    if (!callback_) {
      return;
    }
    error_callback = callback_;
    callback_ = nullptr;
    interrupted_pause_ = false;
    interrupted_stop_ = false;
  }

  // Stop OHAudio and drain any active RT callback BEFORE clearing FIFO/state.
  streaming_.store(false, std::memory_order_release);
  bool stop_failed = false;
  if (renderer_) {
    OH_AudioStream_State state = AUDIOSTREAM_STATE_INVALID;
    if (!IsSuccess(OH_AudioRenderer_GetCurrentState(renderer_, &state)) ||
        (state != AUDIOSTREAM_STATE_STOPPED &&
         state != AUDIOSTREAM_STATE_RELEASED &&
         state != AUDIOSTREAM_STATE_PREPARED &&
         state != AUDIOSTREAM_STATE_NEW)) {
      stop_failed = !IsSuccess(OH_AudioRenderer_Stop(renderer_));
    }
  }
  while (fill_in_flight_.load(std::memory_order_acquire) != 0) {
    std::this_thread::yield();
  }
  rt_callback_ = nullptr;
  if (pull_fifo_) {
    pull_fifo_->Clear();
  }
  fifo_buffered_frames_ = 0;
  if (stop_failed && error_callback) {
    error_callback->OnError(AudioSourceCallback::ErrorType::kUnknown);
  }
}

void OhosAudioOutputStream::SetVolume(double volume) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (volume < 0.0 || volume > 1.0) {
    return;
  }
  const double prev = volume_.exchange(volume, std::memory_order_release);
  const bool mute_toggled = (prev == 0.0) != (volume == 0.0);
  if (renderer_ && mute_toggled) {
    OH_AudioRenderer_SetSilentModeAndMixWithOthers(renderer_, volume == 0.0);
  }
}

void OhosAudioOutputStream::GetVolume(double* volume) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(volume);
  *volume = volume_.load(std::memory_order_acquire);
}

void OhosAudioOutputStream::Close() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  Stop();
  if (renderer_) {
    if (!IsSuccess(OH_AudioRenderer_Release(renderer_))) {
      LOG(WARNING) << "OHAudio failed to release an output stream";
    }
    renderer_ = nullptr;
  }
  DetachAndRetainOhosCallbackContext(callback_context_,
                                     audio_manager_->GetTaskRunner());
  weak_factory_.InvalidateWeakPtrs();
  audio_bus_.reset();
  pull_fifo_.reset();

  // ReleaseOutputStream() deletes this object.
  audio_manager_->ReleaseOutputStream(this);
}

void OhosAudioOutputStream::Flush() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!streaming_.load(std::memory_order_acquire)) {
    if (pull_fifo_) {
      pull_fifo_->Clear();
    }
    fifo_buffered_frames_ = 0;
    frames_written_since_reset_ = 0;
    last_frame_position_ = 0;
    frame_position_wrap_offset_ = 0;
  }
  if (!renderer_) {
    return;
  }
  OH_AudioStream_State state = AUDIOSTREAM_STATE_INVALID;
  if (IsSuccess(OH_AudioRenderer_GetCurrentState(renderer_, &state)) &&
      state != AUDIOSTREAM_STATE_RUNNING &&
      state != AUDIOSTREAM_STATE_PAUSED &&
      state != AUDIOSTREAM_STATE_STOPPED) {
    return;
  }
  if (!IsSuccess(OH_AudioRenderer_Flush(renderer_))) {
    LOG(WARNING) << "OHAudio failed to flush an output stream";
  }
}

// static
OH_AudioData_Callback_Result OhosAudioOutputStream::OnWriteData(
    OH_AudioRenderer* renderer,
    void* user_data,
    void* buffer,
    int32_t length) {
  ApplyOhosAudioThreadQoS();
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return AUDIO_DATA_CALLBACK_RESULT_INVALID;
  }
  return context->WithStream([&](OhosAudioOutputStream* stream) {
    return stream ? stream->FillBuffer(buffer, length)
                  : AUDIO_DATA_CALLBACK_RESULT_INVALID;
  });
}

// static
void OhosAudioOutputStream::OnDeviceChange(
    OH_AudioRenderer* renderer,
    void* user_data,
    OH_AudioStream_DeviceChangeReason reason) {
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioOutputStream* stream) {
    if (stream) {
      stream->HandleDeviceChange(reason);
    }
  });
}

// static
void OhosAudioOutputStream::OnInterruptEvent(
    OH_AudioRenderer* renderer,
    void* user_data,
    OH_AudioInterrupt_ForceType type,
    OH_AudioInterrupt_Hint hint) {
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioOutputStream* stream) {
    if (stream) {
      stream->HandleInterruptEvent(type, hint);
    }
  });
}

// static
void OhosAudioOutputStream::OnError(OH_AudioRenderer* renderer,
                                    void* user_data,
                                    OH_AudioStream_Result error) {
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioOutputStream* stream) {
    if (stream) {
      stream->ReportError(AudioSourceCallback::ErrorType::kUnknown);
    }
  });
}

void OhosAudioOutputStream::HandleDeviceChange(
    OH_AudioStream_DeviceChangeReason reason) {
  const bool explicit_lost =
      device_id_.has_value() &&
      (reason == REASON_OLD_DEVICE_UNAVAILABLE || reason == REASON_OVERRODE ||
       reason == REASON_STREAM_PRIORITY_CHANGED);
  const bool default_lost =
      !device_id_.has_value() && reason == REASON_OLD_DEVICE_UNAVAILABLE;
  if (!explicit_lost && !default_lost) {
    return;
  }
  if (explicit_lost && route_lost_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  audio_manager_->GetTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(&OhosAudioOutputStream::NotifyDeviceChange, weak_this_,
                     explicit_lost));
}

void OhosAudioOutputStream::HandleInterruptEvent(
    OH_AudioInterrupt_ForceType type,
    OH_AudioInterrupt_Hint hint) {
  bool should_resume = false;
  {
    base::AutoLock auto_lock(lock_);
    if (type == AUDIOSTREAM_INTERRUPT_FORCE) {
      if (hint == AUDIOSTREAM_INTERRUPT_HINT_PAUSE) {
        interrupted_pause_ = true;
      } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_STOP) {
        interrupted_stop_ = true;
      } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_DUCK) {
        ducking_scale_.store(0.2, std::memory_order_release);
      } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_UNDUCK) {
        ducking_scale_.store(1.0, std::memory_order_release);
      }
    } else if (type == AUDIOSTREAM_INTERRUPT_SHARE) {
      if (hint == AUDIOSTREAM_INTERRUPT_HINT_RESUME) {
        should_resume = callback_ != nullptr &&
                        !route_lost_.load(std::memory_order_acquire);
      } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_DUCK) {
        ducking_scale_.store(0.2, std::memory_order_release);
      } else if (hint == AUDIOSTREAM_INTERRUPT_HINT_UNDUCK) {
        ducking_scale_.store(1.0, std::memory_order_release);
      }
    }
  }
  if (should_resume) {
    audio_manager_->GetTaskRunner()->PostTask(
        FROM_HERE,
        base::BindOnce(&OhosAudioOutputStream::ResumeFromInterrupt, weak_this_));
  }
}

void OhosAudioOutputStream::ResumeFromInterrupt() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!renderer_) {
    return;
  }
  bool should_start = false;
  {
    base::AutoLock auto_lock(lock_);
    should_start = callback_ != nullptr &&
                   !route_lost_.load(std::memory_order_acquire) &&
                   (interrupted_pause_ || interrupted_stop_);
  }
  if (!should_start) {
    return;
  }
  streaming_.store(true, std::memory_order_release);
  if (IsSuccess(OH_AudioRenderer_Start(renderer_))) {
    base::AutoLock auto_lock(lock_);
    interrupted_pause_ = false;
    interrupted_stop_ = false;
  } else {
    streaming_.store(false, std::memory_order_release);
    ReportError(AudioSourceCallback::ErrorType::kUnknown);
  }
}

base::TimeDelta OhosAudioOutputStream::ComputeOutputDelay() {
  const base::TimeDelta fallback_delay = AudioOutputStream::BoundedDelay(
      AudioTimestampHelper::FramesToTime(params_.frames_per_buffer(),
                                         params_.sample_rate()));
  if (!renderer_) {
    return fallback_delay;
  }

  int64_t frame_position = 0;
  int64_t timestamp_ns = 0;
  bool got_ts = false;
  if (use_audio_timestamp_info_) {
    got_ts = IsSuccess(OH_AudioRenderer_GetAudioTimestampInfo(
        renderer_, &frame_position, &timestamp_ns));
    if (!got_ts) {
      use_audio_timestamp_info_ = false;
    }
  }
  if (!got_ts) {
    got_ts = IsSuccess(OH_AudioRenderer_GetTimestamp(
        renderer_, CLOCK_MONOTONIC, &frame_position, &timestamp_ns));
  }
  if (!got_ts || timestamp_ns <= 0) {
    return fallback_delay;
  }

  if (frame_position < last_frame_position_) {
    if ((last_frame_position_ - frame_position) > (1LL << 31)) {
      frame_position_wrap_offset_ += (1LL << 32);
    } else {
      // OHAudio reset `framePosition` (e.g., on route change); re-anchor our
      // local written counter while preserving the recent queued estimate.
      const int64_t prev_pos = last_frame_position_ + frame_position_wrap_offset_;
      const int64_t estimated_queued = std::clamp<int64_t>(
          static_cast<int64_t>(frames_written_since_reset_) - prev_pos, 0,
          params_.sample_rate());
      frame_position_wrap_offset_ = 0;
      frames_written_since_reset_ =
          static_cast<uint64_t>(std::max<int64_t>(0, frame_position) +
                                estimated_queued);
    }
  }
  last_frame_position_ = frame_position;

  const int64_t adjusted_pos = frame_position + frame_position_wrap_offset_;
  if (adjusted_pos <= 0 ||
      static_cast<int64_t>(frames_written_since_reset_) < adjusted_pos) {
    return fallback_delay;
  }

  const int64_t now_ns = NowMonotonicNs();
  const int64_t time_since_ts_ns =
      now_ns > 0 ? std::max<int64_t>(0, now_ns - timestamp_ns) : 0;
  const int64_t frames_behind =
      static_cast<int64_t>(frames_written_since_reset_) - adjusted_pos;
  const base::TimeDelta raw_delay =
      AudioTimestampHelper::FramesToTime(frames_behind, params_.sample_rate()) -
      base::Nanoseconds(time_since_ts_ns);
  return AudioOutputStream::BoundedDelay(raw_delay);
}

void OhosAudioOutputStream::UpdateUnderflowGlitches() {
  if (!renderer_) {
    return;
  }
  uint32_t underflow_count = 0;
  if (!IsSuccess(
          OH_AudioRenderer_GetUnderflowCount(renderer_, &underflow_count)) ||
      underflow_count <= last_underflow_count_) {
    return;
  }
  const uint32_t delta = underflow_count - last_underflow_count_;
  last_underflow_count_ = underflow_count;
  pending_glitch_info_.count += delta;
  pending_glitch_info_.duration += AudioTimestampHelper::FramesToTime(
      static_cast<int64_t>(params_.frames_per_buffer()) * delta,
      params_.sample_rate());
}

OH_AudioData_Callback_Result OhosAudioOutputStream::FillBuffer(void* buffer,
                                                               int32_t length) {
  if (!buffer || length <= 0 ||
      length % static_cast<int32_t>(sizeof(int16_t)) != 0) {
    return AUDIO_DATA_CALLBACK_RESULT_INVALID;
  }

  const size_t sample_count = length / sizeof(int16_t);
  auto samples =
      UNSAFE_BUFFERS(base::span(static_cast<int16_t*>(buffer), sample_count));

  fill_in_flight_.fetch_add(1, std::memory_order_acq_rel);
  struct InFlightGuard {
    std::atomic<uint32_t>& count;
    ~InFlightGuard() { count.fetch_sub(1, std::memory_order_release); }
  } guard{fill_in_flight_};

  if (!streaming_.load(std::memory_order_acquire) || !rt_callback_ ||
      route_lost_.load(std::memory_order_acquire) || !audio_bus_ ||
      !pull_fifo_ || sample_count % params_.channels() != 0) {
    std::ranges::fill(samples, 0);
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
  }

  UpdateUnderflowGlitches();
  current_callback_delay_ = ComputeOutputDelay();
  current_callback_frames_ = 0;

  const double effective_volume =
      volume_.load(std::memory_order_relaxed) *
      ducking_scale_.load(std::memory_order_relaxed);
  const size_t total_frames = sample_count / params_.channels();
  if (fifo_buffered_frames_ == 0 &&
      total_frames == static_cast<size_t>(audio_bus_->frames())) {
    PullAudioData(0, audio_bus_.get());
    audio_bus_->Scale(effective_volume);
    audio_bus_->ToInterleavedPartial<SignedInt16SampleTypeTraits>(0u, samples);
    frames_written_since_reset_ += total_frames;
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
  }

  while (!samples.empty()) {
    const size_t frames_to_pull =
        std::min(samples.size() / params_.channels(),
                 static_cast<size_t>(audio_bus_->frames()));
    if (frames_to_pull == 0) {
      std::ranges::fill(samples, 0);
      break;
    }

    pull_fifo_->Consume(audio_bus_.get(), frames_to_pull);
    fifo_buffered_frames_ = fifo_buffered_frames_ >= frames_to_pull
                                ? fifo_buffered_frames_ - frames_to_pull
                                : 0;
    current_callback_frames_ += static_cast<int64_t>(frames_to_pull);
    audio_bus_->Scale(effective_volume);

    const size_t samples_to_write = frames_to_pull * params_.channels();
    audio_bus_->ToInterleavedPartial<SignedInt16SampleTypeTraits>(
        0u, samples.take_first(samples_to_write));
  }
  frames_written_since_reset_ += total_frames;

  return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

void OhosAudioOutputStream::RefillFifo(int frame_delay, AudioBus* destination) {
  fifo_buffered_frames_ += static_cast<size_t>(destination->frames());
  PullAudioData(frame_delay, destination);
}

void OhosAudioOutputStream::PullAudioData(int frame_delay,
                                          AudioBus* destination) {
  CHECK(rt_callback_);

  const base::TimeDelta delay = AudioOutputStream::BoundedDelay(
      current_callback_delay_ +
      AudioTimestampHelper::FramesToTime(current_callback_frames_ + frame_delay,
                                         params_.sample_rate()));
  const AudioGlitchInfo glitch_info = std::exchange(pending_glitch_info_, {});
  const int frames_filled = rt_callback_->OnMoreData(
      delay, base::TimeTicks::Now(), glitch_info, destination);
  if (frames_filled <= 0) {
    destination->Zero();
    return;
  }

  if (frames_filled < destination->frames()) {
    destination->ZeroFramesPartial(frames_filled,
                                   destination->frames() - frames_filled);
  }
}

void OhosAudioOutputStream::NotifyDeviceChange(bool mark_route_lost) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (mark_route_lost) {
    route_lost_.store(true, std::memory_order_release);
  }
  base::AutoLock auto_lock(lock_);
  if (callback_) {
    callback_->OnError(AudioSourceCallback::ErrorType::kDeviceChange);
  }
}

void OhosAudioOutputStream::ReportError(AudioSourceCallback::ErrorType type) {
  if (!audio_manager_->GetTaskRunner()->BelongsToCurrentThread()) {
    audio_manager_->GetTaskRunner()->PostTask(
        FROM_HERE, base::BindOnce(&OhosAudioOutputStream::ReportError,
                                  weak_this_, type));
    return;
  }
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::AutoLock auto_lock(lock_);
  if (callback_) {
    callback_->OnError(type);
  }
}

}  // namespace media
