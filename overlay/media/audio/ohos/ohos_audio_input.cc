// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/audio/ohos/ohos_audio_input.h"

#include <dlfcn.h>
#include <ohaudio/native_audio_routing_manager.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <time.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <utility>

#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "media/audio/ohos/audio_manager_ohos.h"
#include "media/audio/ohos/ohos_audio_route.h"
#include "media/base/audio_bus.h"
#include "media/base/audio_push_fifo.h"
#include "media/base/audio_sample_types.h"
#include "media/base/audio_timestamp_helper.h"

namespace media {

namespace {

constexpr char kMicrophonePermission[] = "ohos.permission.MICROPHONE";
constexpr int kMaxScratchFrames = 4096;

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

bool HasMicrophonePermission() {
  using CheckSelfPermission = bool (*)(const char*);
  static CheckSelfPermission check_permission = []() {
    void* library =
        dlopen("libability_access_control.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
      LOG(ERROR) << "OHAudio input failed to load ability_access_control";
      return static_cast<CheckSelfPermission>(nullptr);
    }
    CheckSelfPermission function = reinterpret_cast<CheckSelfPermission>(
        dlsym(library, "OH_AT_CheckSelfPermission"));
    if (!function) {
      LOG(ERROR) << "OHAudio input failed to resolve CheckSelfPermission";
    }
    return function;
  }();
  return check_permission && check_permission(kMicrophonePermission);
}

OH_AudioStream_SourceType SelectSourceType(const AudioParameters& params) {
  if (params.effects() & AudioParameters::ECHO_CANCELLER) {
    return AUDIOSTREAM_SOURCE_TYPE_VOICE_COMMUNICATION;
  }
  if ((params.effects() & (AudioParameters::NOISE_SUPPRESSION |
                           AudioParameters::AUTOMATIC_GAIN_CONTROL)) == 0) {
    return AUDIOSTREAM_SOURCE_TYPE_UNPROCESSED;
  }
  return AUDIOSTREAM_SOURCE_TYPE_MIC;
}

}  // namespace

OhosAudioInputStream::OhosAudioInputStream(AudioManagerOhos* audio_manager,
                                           const AudioParameters& params,
                                           std::optional<uint32_t> device_id)
    : audio_manager_(audio_manager), params_(params), device_id_(device_id) {
  CHECK(audio_manager_);
  CHECK(params_.IsValid());
}

OhosAudioInputStream::~OhosAudioInputStream() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!capturer_);
  DCHECK(!registered_comm_mode_);
  base::AutoLock auto_lock(lock_);
  DCHECK(!callback_);
}

AudioInputStream::OpenOutcome OhosAudioInputStream::Open() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (opened_) {
    return OpenOutcome::kAlreadyOpen;
  }
  if (params_.format() != AudioParameters::AUDIO_PCM_LOW_LATENCY &&
      params_.format() != AudioParameters::AUDIO_PCM_LINEAR) {
    return OpenOutcome::kFailed;
  }
  if (!HasMicrophonePermission()) {
    return OpenOutcome::kFailedSystemPermissions;
  }
  if (device_id_ && !IsOhosAudioDeviceAvailable(/*input=*/true, *device_id_)) {
    return OpenOutcome::kFailedDeviceRemoved;
  }

  PreloadOhosAudioThreadQoS();
  weak_this_ = weak_factory_.GetWeakPtr();

  if (!InitializeCapturer()) {
    return OpenOutcome::kFailed;
  }
  opened_ = true;
  return OpenOutcome::kSuccess;
}

void OhosAudioInputStream::Start(AudioInputCallback* callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(callback);
  if (!opened_ || !capturer_) {
    callback->OnError(AudioInputCallback::Error::kStartupFailed);
    return;
  }

  {
    base::AutoLock auto_lock(lock_);
    if (callback_) {
      callback->OnError(AudioInputCallback::Error::kStartupFailed);
      return;
    }
    if (route_state_.load(std::memory_order_acquire) == RouteState::kLost) {
      callback->OnError(AudioInputCallback::Error::kRuntimeError);
      return;
    }
    callback_ = callback;
    interrupted_pause_ = false;
    interrupted_stop_ = false;
  }
  rt_callback_ = callback;
  last_capture_time_ = base::TimeTicks();
  current_block_time_ = base::TimeTicks();
  fifo_queued_frames_ = 0;
  last_frame_position_ = 0;
  frame_position_wrap_offset_ = 0;
  pending_glitch_info_ = {};
  if (device_id_) {
    // Set before Start() so the capture thread sees kMonitoring immediately.
    route_state_.store(RouteState::kMonitoring, std::memory_order_release);
  }
  streaming_.store(true, std::memory_order_release);

  if (!IsSuccess(OH_AudioCapturer_Start(capturer_))) {
    LOG(ERROR) << "OHAudio failed to start an input stream";
    streaming_.store(false, std::memory_order_release);
    while (capture_in_flight_.load(std::memory_order_acquire) != 0) {
      std::this_thread::yield();
    }
    rt_callback_ = nullptr;
    route_state_.store(RouteState::kUnselected, std::memory_order_release);
    {
      base::AutoLock auto_lock(lock_);
      callback_ = nullptr;
    }
    callback->OnError(AudioInputCallback::Error::kStartupFailed);
    return;
  }

  started_ = true;
  if ((params_.effects() & AudioParameters::ECHO_CANCELLER) &&
      !registered_comm_mode_) {
    audio_manager_->IncrementCommunicationInputCount();
    registered_comm_mode_ = true;
  }
}

bool OhosAudioInputStream::InitializeCapturer() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DCHECK(!capturer_);

  callback_context_ = std::make_shared<CallbackContext>(this);
  void* context_raw = callback_context_.get();

  const bool is_low_latency =
      params_.format() == AudioParameters::AUDIO_PCM_LOW_LATENCY;

  auto try_generate_capturer = [&](OH_AudioStream_LatencyMode mode,
                                   bool set_frame_size) {
    OH_AudioStreamBuilder* builder = nullptr;
    if (!IsSuccess(
            OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_CAPTURER))) {
      LOG(ERROR) << "OHAudio failed to create a capturer builder";
      return false;
    }
    const bool ok =
        IsSuccess(OH_AudioStreamBuilder_SetSamplingRate(
            builder, params_.sample_rate())) &&
        IsSuccess(
            OH_AudioStreamBuilder_SetChannelCount(builder, params_.channels())) &&
        IsSuccess(OH_AudioStreamBuilder_SetSampleFormat(
            builder, AUDIOSTREAM_SAMPLE_S16LE)) &&
        IsSuccess(OH_AudioStreamBuilder_SetEncodingType(
            builder, AUDIOSTREAM_ENCODING_TYPE_RAW)) &&
        IsSuccess(OH_AudioStreamBuilder_SetLatencyMode(builder, mode)) &&
        IsSuccess(OH_AudioStreamBuilder_SetCapturerInfo(
            builder, SelectSourceType(params_))) &&
        (!set_frame_size || params_.frames_per_buffer() <= 0 ||
         IsSuccess(OH_AudioStreamBuilder_SetFrameSizeInCallback(
             builder, params_.frames_per_buffer()))) &&
        IsSuccess(OH_AudioStreamBuilder_SetCapturerReadDataCallback(
            builder, &OhosAudioInputStream::OnReadData, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetCapturerDeviceChangeCallback(
            builder, &OhosAudioInputStream::OnDeviceChange, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetCapturerInterruptCallback(
            builder, &OhosAudioInputStream::OnInterruptEvent, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_SetCapturerErrorCallback(
            builder, &OhosAudioInputStream::OnError, context_raw)) &&
        IsSuccess(OH_AudioStreamBuilder_GenerateCapturer(builder, &capturer_));
    const OH_AudioStream_Result destroy_result =
        OH_AudioStreamBuilder_Destroy(builder);
    if (!IsSuccess(destroy_result)) {
      LOG(WARNING) << "OHAudio failed to destroy a capturer builder";
    }
    if (!ok && capturer_) {
      OH_AudioCapturer_Release(capturer_);
      capturer_ = nullptr;
    }
    return ok;
  };

  bool configured = try_generate_capturer(
      is_low_latency ? AUDIOSTREAM_LATENCY_MODE_FAST
                     : AUDIOSTREAM_LATENCY_MODE_NORMAL,
      is_low_latency);
  if (!configured && is_low_latency) {
    LOG(WARNING)
        << "OHAudio fast input stream setup failed; falling back to normal";
    configured =
        try_generate_capturer(AUDIOSTREAM_LATENCY_MODE_NORMAL, false);
  }

  if (!configured) {
    LOG(ERROR) << "OHAudio failed to configure an input stream";
    ReleaseCapturer();
    return false;
  }

  if (device_id_ && !SelectOhosAudioInput(*device_id_, capturer_)) {
    LOG(ERROR) << "OHAudio failed to select input device " << *device_id_;
    ReleaseCapturer();
    return false;
  }

  scratch_bus_ = AudioBus::Create(params_.channels(), kMaxScratchFrames);
  direct_bus_ = AudioBus::Create(params_);
  input_wrapper_ = AudioBus::CreateWrapper(params_.channels());
  audio_fifo_ = std::make_unique<AudioPushFifo>(base::BindRepeating(
      &OhosAudioInputStream::DeliverFifoBlock, base::Unretained(this)));
  audio_fifo_->Reset(params_.frames_per_buffer());

  last_overflow_count_ = 0;
  uint32_t initial_overflows = 0;
  if (IsSuccess(
          OH_AudioCapturer_GetOverflowCount(capturer_, &initial_overflows))) {
    last_overflow_count_ = initial_overflows;
  }
  return true;
}

void OhosAudioInputStream::Stop() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  streaming_.store(false, std::memory_order_release);
  if (capturer_ && started_) {
    OH_AudioStream_State state = AUDIOSTREAM_STATE_INVALID;
    if (!IsSuccess(OH_AudioCapturer_GetCurrentState(capturer_, &state)) ||
        (state != AUDIOSTREAM_STATE_STOPPED &&
         state != AUDIOSTREAM_STATE_RELEASED &&
         state != AUDIOSTREAM_STATE_PREPARED &&
         state != AUDIOSTREAM_STATE_NEW)) {
      if (!IsSuccess(OH_AudioCapturer_Stop(capturer_))) {
        LOG(WARNING) << "OHAudio failed to stop an input stream";
      }
    }
  }
  while (capture_in_flight_.load(std::memory_order_acquire) != 0) {
    std::this_thread::yield();
  }
  started_ = false;
  if (registered_comm_mode_) {
    audio_manager_->DecrementCommunicationInputCount();
    registered_comm_mode_ = false;
  }

  {
    base::AutoLock auto_lock(lock_);
    callback_ = nullptr;
    interrupted_pause_ = false;
    interrupted_stop_ = false;
  }
  rt_callback_ = nullptr;
  route_state_.store(RouteState::kUnselected, std::memory_order_release);
  last_capture_time_ = base::TimeTicks();
  current_block_time_ = base::TimeTicks();
  fifo_queued_frames_ = 0;
  pending_glitch_info_ = {};
  if (audio_fifo_) {
    audio_fifo_->Reset(params_.frames_per_buffer());
  }
}

void OhosAudioInputStream::Close() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  Stop();
  ReleaseCapturer();
  opened_ = false;

  // ReleaseInputStream() deletes this object.
  audio_manager_->ReleaseInputStream(this);
}

double OhosAudioInputStream::GetMaxVolume() {
  return 0.0;
}

void OhosAudioInputStream::SetVolume(double volume) {}

double OhosAudioInputStream::GetVolume() {
  return 0.0;
}

bool OhosAudioInputStream::SetAutomaticGainControl(bool enabled) {
  return false;
}

bool OhosAudioInputStream::GetAutomaticGainControl() {
  return false;
}

bool OhosAudioInputStream::IsMuted() {
  return audio_manager_->IsMicBlocked();
}

void OhosAudioInputStream::SetOutputDeviceForAec(
    const std::string& output_device_id) {}

// static
void OhosAudioInputStream::OnReadData(OH_AudioCapturer* capturer,
                                      void* user_data,
                                      void* buffer,
                                      int32_t length) {
  ApplyOhosAudioThreadQoS();
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioInputStream* stream) {
    if (stream) {
      stream->CaptureData(capturer, buffer, length);
    }
  });
}

// static
void OhosAudioInputStream::OnDeviceChange(
    OH_AudioCapturer* capturer,
    void* user_data,
    OH_AudioDeviceDescriptorArray* devices) {
  uint32_t current_device_id = 0;
  bool valid_device = false;
  if (devices) {
    valid_device =
        devices->size == 1 && devices->descriptors && *devices->descriptors &&
        OH_AudioDeviceDescriptor_GetDeviceId(*devices->descriptors,
                                             &current_device_id) ==
            AUDIOCOMMON_RESULT_SUCCESS;
    OH_AudioRoutingManager* manager = nullptr;
    if (OH_AudioManager_GetAudioRoutingManager(&manager) ==
            AUDIOCOMMON_RESULT_SUCCESS &&
        manager) {
      OH_AudioRoutingManager_ReleaseDevices(manager, devices);
    }
  }
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioInputStream* stream) {
    if (stream) {
      stream->HandleDeviceChange(current_device_id, valid_device);
    }
  });
}

// static
void OhosAudioInputStream::OnInterruptEvent(OH_AudioCapturer* capturer,
                                            void* user_data,
                                            OH_AudioInterrupt_ForceType type,
                                            OH_AudioInterrupt_Hint hint) {
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioInputStream* stream) {
    if (stream) {
      stream->HandleInterruptEvent(type, hint);
    }
  });
}

// static
void OhosAudioInputStream::OnError(OH_AudioCapturer* capturer,
                                   void* user_data,
                                   OH_AudioStream_Result error) {
  auto* context = static_cast<CallbackContext*>(user_data);
  if (!context) {
    return;
  }
  context->WithStream([&](OhosAudioInputStream* stream) {
    if (stream) {
      stream->ReportError(AudioInputCallback::Error::kRuntimeError);
    }
  });
}

void OhosAudioInputStream::HandleDeviceChange(uint32_t current_device_id,
                                              bool valid_device) {
  if (!device_id_) {
    return;
  }
  if (valid_device && current_device_id == *device_id_) {
    return;
  }
  // Do not deliver samples from a replacement microphone to a track opened
  // with an explicit device ID. Chromium can offer the new default to the page.
  RouteState expected = RouteState::kMonitoring;
  if (route_state_.compare_exchange_strong(expected, RouteState::kLost,
                                           std::memory_order_acq_rel)) {
    audio_manager_->GetTaskRunner()->PostTask(
        FROM_HERE,
        base::BindOnce(&OhosAudioInputStream::NotifyDeviceChangeError,
                       weak_this_));
  }
}

void OhosAudioInputStream::HandleInterruptEvent(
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
      }
    } else if (type == AUDIOSTREAM_INTERRUPT_SHARE &&
               hint == AUDIOSTREAM_INTERRUPT_HINT_RESUME) {
      should_resume =
          callback_ != nullptr &&
          route_state_.load(std::memory_order_acquire) != RouteState::kLost;
    }
  }
  if (should_resume) {
    audio_manager_->GetTaskRunner()->PostTask(
        FROM_HERE,
        base::BindOnce(&OhosAudioInputStream::ResumeFromInterrupt, weak_this_));
  }
}

void OhosAudioInputStream::ResumeFromInterrupt() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!capturer_) {
    return;
  }
  bool should_start = false;
  {
    base::AutoLock auto_lock(lock_);
    should_start =
        callback_ != nullptr &&
        route_state_.load(std::memory_order_acquire) != RouteState::kLost &&
        (interrupted_pause_ || interrupted_stop_);
  }
  if (!should_start) {
    return;
  }
  streaming_.store(true, std::memory_order_release);
  if (IsSuccess(OH_AudioCapturer_Start(capturer_))) {
    base::AutoLock auto_lock(lock_);
    interrupted_pause_ = false;
    interrupted_stop_ = false;
  } else {
    streaming_.store(false, std::memory_order_release);
    ReportError(AudioInputCallback::Error::kRuntimeError);
  }
}

base::TimeTicks OhosAudioInputStream::ComputePacketEndTime(
    OH_AudioCapturer* capturer,
    int frames) {
  const base::TimeTicks now_ticks = base::TimeTicks::Now();
  const int64_t now_ns = NowMonotonicNs();
  if (!capturer) {
    return now_ticks;
  }

  int64_t frame_position = 0;
  int64_t timestamp_ns = 0;
  int64_t frames_read = 0;
  if (!IsSuccess(OH_AudioCapturer_GetTimestamp(capturer, CLOCK_MONOTONIC,
                                               &frame_position,
                                               &timestamp_ns)) ||
      timestamp_ns <= 0 ||
      !IsSuccess(OH_AudioCapturer_GetFramesRead(capturer, &frames_read)) ||
      frames_read < frames || frame_position <= 0) {
    return now_ticks;
  }

  if (frame_position < last_frame_position_ &&
      (last_frame_position_ - frame_position) > (1LL << 31)) {
    frame_position_wrap_offset_ += (1LL << 32);
  }
  const bool stale_position = frame_position == last_frame_position_;
  last_frame_position_ = frame_position;

  if (stale_position && !last_capture_time_.is_null()) {
    // Some OHAudio fast paths cache the server handle timestamp across consecutive
    // callbacks; advance monotonically cleanly rather than snapping back.
    return std::min(now_ticks + base::Milliseconds(100),
                    last_capture_time_ +
                        AudioTimestampHelper::FramesToTime(
                            params_.frames_per_buffer() + frames,
                            params_.sample_rate()));
  }

  const int64_t adjusted_pos = frame_position + frame_position_wrap_offset_;
  const base::TimeTicks ts_ticks =
      now_ns > 0 ? now_ticks - base::Nanoseconds(now_ns - timestamp_ns)
                 : base::TimeTicks() + base::Nanoseconds(timestamp_ns);
  const int64_t frame_delta = adjusted_pos - frames_read;
  const base::TimeTicks estimated_end =
      ts_ticks -
      AudioTimestampHelper::FramesToTime(frame_delta, params_.sample_rate());
  if ((estimated_end - now_ticks).magnitude() < base::Seconds(10)) {
    return estimated_end;
  }
  return now_ticks;
}

void OhosAudioInputStream::UpdateOverflowGlitches(
    OH_AudioCapturer* capturer) {
  if (!capturer) {
    return;
  }
  uint32_t overflow_count = 0;
  if (!IsSuccess(OH_AudioCapturer_GetOverflowCount(capturer, &overflow_count)) ||
      overflow_count <= last_overflow_count_) {
    return;
  }
  const uint32_t delta = overflow_count - last_overflow_count_;
  last_overflow_count_ = overflow_count;
  pending_glitch_info_.count += delta;
  pending_glitch_info_.duration += AudioTimestampHelper::FramesToTime(
      static_cast<int64_t>(params_.frames_per_buffer()) * delta,
      params_.sample_rate());
}

void OhosAudioInputStream::CaptureData(OH_AudioCapturer* capturer,
                                       void* buffer,
                                       int32_t length) {
  const size_t bytes_per_frame =
      static_cast<size_t>(params_.channels()) * sizeof(int16_t);
  if (!buffer || length <= 0 ||
      static_cast<size_t>(length) % bytes_per_frame != 0) {
    return;
  }

  capture_in_flight_.fetch_add(1, std::memory_order_acq_rel);
  struct InFlightGuard {
    std::atomic<uint32_t>& count;
    ~InFlightGuard() { count.fetch_sub(1, std::memory_order_release); }
  } guard{capture_in_flight_};

  if (!streaming_.load(std::memory_order_acquire) || !rt_callback_ ||
      route_state_.load(std::memory_order_acquire) == RouteState::kLost ||
      !audio_fifo_ || !scratch_bus_ || !input_wrapper_) {
    return;
  }

  const int frames =
      static_cast<int>(static_cast<size_t>(length) / bytes_per_frame);
  const size_t total_samples = static_cast<size_t>(frames) * params_.channels();
  auto samples = UNSAFE_BUFFERS(
      base::span(static_cast<const int16_t*>(buffer), total_samples));

  UpdateOverflowGlitches(capturer);
  const base::TimeTicks packet_end = ComputePacketEndTime(capturer, frames);
  current_block_time_ = packet_end - AudioTimestampHelper::FramesToTime(
                                         frames + fifo_queued_frames_,
                                         params_.sample_rate());

  if (fifo_queued_frames_ == 0 && frames == params_.frames_per_buffer() &&
      direct_bus_) {
    direct_bus_->FromInterleaved<SignedInt16SampleTypeTraits>(samples);
    fifo_queued_frames_ = frames;
    DeliverFifoBlock(*direct_bus_, 0);
    return;
  }

  int remaining_frames = frames;
  while (remaining_frames > 0) {
    const int chunk_frames =
        std::min(remaining_frames, scratch_bus_->frames());
    input_wrapper_->set_frames(chunk_frames);
    for (int ch = 0; ch < params_.channels(); ++ch) {
      input_wrapper_->SetChannelData(
          ch,
          scratch_bus_->channel(ch).first(static_cast<size_t>(chunk_frames)));
    }
    const size_t chunk_samples =
        static_cast<size_t>(chunk_frames) * params_.channels();
    input_wrapper_->FromInterleaved<SignedInt16SampleTypeTraits>(
        samples.take_first(chunk_samples));
    fifo_queued_frames_ += chunk_frames;
    audio_fifo_->Push(*input_wrapper_);
    remaining_frames -= chunk_frames;
  }
}

void OhosAudioInputStream::DeliverFifoBlock(const AudioBus& output_bus,
                                            int /*frame_delay*/) {
  if (!rt_callback_) {
    return;
  }
  const base::TimeDelta block_duration = AudioTimestampHelper::FramesToTime(
      params_.frames_per_buffer(), params_.sample_rate());
  base::TimeTicks capture_time = current_block_time_;
  if (!last_capture_time_.is_null() && capture_time <= last_capture_time_) {
    capture_time = last_capture_time_ + block_duration;
  }
  const AudioGlitchInfo glitch_info = std::exchange(pending_glitch_info_, {});
  rt_callback_->OnData(&output_bus, capture_time, 0.0, glitch_info);
  last_capture_time_ = capture_time;
  current_block_time_ = capture_time + block_duration;
  fifo_queued_frames_ =
      std::max(0, fifo_queued_frames_ - params_.frames_per_buffer());
}

void OhosAudioInputStream::NotifyDeviceChangeError() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::AutoLock auto_lock(lock_);
  if (callback_) {
    callback_->OnError(AudioInputCallback::Error::kRuntimeError);
  }
}

void OhosAudioInputStream::ReportError(AudioInputCallback::Error error) {
  if (!audio_manager_->GetTaskRunner()->BelongsToCurrentThread()) {
    audio_manager_->GetTaskRunner()->PostTask(
        FROM_HERE, base::BindOnce(&OhosAudioInputStream::ReportError,
                                  weak_this_, error));
    return;
  }
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::AutoLock auto_lock(lock_);
  if (callback_) {
    callback_->OnError(error);
  }
}

void OhosAudioInputStream::ReleaseCapturer() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (capturer_) {
    if (!IsSuccess(OH_AudioCapturer_Release(capturer_))) {
      LOG(WARNING) << "OHAudio failed to release an input stream";
    }
    capturer_ = nullptr;
  }
  DetachAndRetainOhosCallbackContext(callback_context_,
                                     audio_manager_->GetTaskRunner());
  weak_factory_.InvalidateWeakPtrs();
  audio_fifo_.reset();
  input_wrapper_.reset();
  direct_bus_.reset();
  scratch_bus_.reset();
}

}  // namespace media
