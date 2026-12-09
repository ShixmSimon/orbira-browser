// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/gpu/ohos/ohos_audio_decoder.h"

#include <multimedia/native_audio_channel_layout.h>
#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_audiocodec.h>
#include <multimedia/player_framework/native_averrors.h>
#include <multimedia/player_framework/native_avformat.h>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/numerics/checked_math.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/bind_post_task.h"
#include "media/base/audio_buffer.h"
#include "media/base/audio_codecs.h"
#include "media/base/decrypt_config.h"
#include "media/base/limits.h"
#include "media/base/timestamp_constants.h"
#include "media/base/waiting.h"
#include "media/gpu/ohos/ohos_cenc_info.h"
#include "media/gpu/ohos/ohos_codec_util.h"

namespace media {

namespace {

int32_t ReadIntOr(OH_AVFormat* format, const char* key, int32_t fallback) {
  int32_t value = 0;
  if (format && OH_AVFormat_GetIntValue(format, key, &value) && value > 0) {
    return value;
  }
  return fallback;
}

// The system's channel bits are FFmpeg's (front left 1 << 0, front right
// 1 << 1, ... side right 1 << 10), so the common layouts map one to one.
// Anything else preserves the valid config layout or falls back cleanly.
ChannelLayout ChannelLayoutFromOhos(int64_t mask,
                                    int channels,
                                    ChannelLayout config_layout) {
  struct Entry {
    uint64_t mask;
    ChannelLayout layout;
  };
  static constexpr uint64_t kFL = CH_SET_FRONT_LEFT;
  static constexpr uint64_t kFR = CH_SET_FRONT_RIGHT;
  static constexpr uint64_t kFC = CH_SET_FRONT_CENTER;
  static constexpr uint64_t kLFE = CH_SET_LOW_FREQUENCY;
  static constexpr uint64_t kBL = CH_SET_BACK_LEFT;
  static constexpr uint64_t kBR = CH_SET_BACK_RIGHT;
  static constexpr uint64_t kBC = CH_SET_BACK_CENTER;
  static constexpr uint64_t kSL = CH_SET_SIDE_LEFT;
  static constexpr uint64_t kSR = CH_SET_SIDE_RIGHT;
  static constexpr auto kLayouts = std::to_array<Entry>({
      {kFC, CHANNEL_LAYOUT_MONO},
      {kFL | kFR, CHANNEL_LAYOUT_STEREO},
      {kFL | kFR | kLFE, CHANNEL_LAYOUT_2POINT1},
      {kFL | kFR | kFC, CHANNEL_LAYOUT_SURROUND},
      {kFL | kFR | kFC | kLFE, CHANNEL_LAYOUT_3_1},
      {kFL | kFR | kFC | kBC, CHANNEL_LAYOUT_4_0},
      {kFL | kFR | kBL | kBR, CHANNEL_LAYOUT_QUAD},
      {kFL | kFR | kSL | kSR, CHANNEL_LAYOUT_2_2},
      {kFL | kFR | kFC | kSL | kSR, CHANNEL_LAYOUT_5_0},
      {kFL | kFR | kFC | kBL | kBR, CHANNEL_LAYOUT_5_0_BACK},
      {kFL | kFR | kFC | kLFE | kSL | kSR, CHANNEL_LAYOUT_5_1},
      {kFL | kFR | kFC | kLFE | kBL | kBR, CHANNEL_LAYOUT_5_1_BACK},
      {kFL | kFR | kFC | kLFE | kBL | kBR | kSL | kSR, CHANNEL_LAYOUT_7_1},
  });
  if (mask > 0) {
    for (const Entry& entry : kLayouts) {
      if (static_cast<uint64_t>(mask) == entry.mask &&
          ChannelLayoutToChannelCount(entry.layout) == channels) {
        return entry.layout;
      }
    }
  } else if (config_layout != CHANNEL_LAYOUT_UNSUPPORTED &&
             config_layout != CHANNEL_LAYOUT_DISCRETE &&
             ChannelLayoutToChannelCount(config_layout) == channels) {
    return config_layout;
  }
  return GuessChannelLayout(channels);
}

std::optional<SampleFormat> SampleFormatFromOhos(int32_t format) {
  switch (format) {
    case SAMPLE_U8:
      return kSampleFormatU8;
    case SAMPLE_S16LE:
      return kSampleFormatS16;
    case SAMPLE_S24LE:
    case SAMPLE_S32LE:
      return kSampleFormatS32;
    case SAMPLE_F32LE:
      return kSampleFormatF32;
    case SAMPLE_U8P:
      return kSampleFormatPlanarU8;
    case SAMPLE_S16P:
      return kSampleFormatPlanarS16;
    case SAMPLE_S32P:
      return kSampleFormatPlanarS32;
    case SAMPLE_F32P:
      return kSampleFormatPlanarF32;
    default:
      return std::nullopt;
  }
}

size_t OhosSourceBytesPerSample(int32_t raw_format,
                                SampleFormat chromium_format) {
  if (raw_format == SAMPLE_S24LE) {
    return 3u;
  }
  return static_cast<size_t>(SampleFormatToBytesPerChannel(chromium_format));
}

bool IsOhosPlanarFormat(int32_t raw_format) {
  switch (raw_format) {
    case SAMPLE_U8P:
    case SAMPLE_S16P:
    case SAMPLE_S32P:
    case SAMPLE_F32P:
      return true;
    default:
      return false;
  }
}

}  // namespace

struct OhosAudioDecoder::CallbackRelay {
  CallbackRelay(scoped_refptr<base::SequencedTaskRunner> task_runner,
                base::WeakPtr<OhosAudioDecoder> decoder,
                uint32_t generation)
      : task_runner(std::move(task_runner)),
        decoder(std::move(decoder)),
        generation(generation) {}

  const scoped_refptr<base::SequencedTaskRunner> task_runner;
  // Only dereferenced on `task_runner`; copying it on codec threads is safe.
  const base::WeakPtr<OhosAudioDecoder> decoder;
  // Mirrors OhosAudioDecoder::generation_ so codec threads can read it.
  std::atomic<uint32_t> generation;
};

OhosAudioDecoder::PendingDecode::PendingDecode(
    scoped_refptr<DecoderBuffer> buffer,
    DecodeCB decode_cb)
    : buffer(std::move(buffer)), decode_cb(std::move(decode_cb)) {}
OhosAudioDecoder::PendingDecode::PendingDecode(PendingDecode&&) = default;
OhosAudioDecoder::PendingDecode& OhosAudioDecoder::PendingDecode::operator=(
    PendingDecode&&) = default;
OhosAudioDecoder::PendingDecode::~PendingDecode() = default;

void OhosAudioDecoder::CodecDeleter::operator()(OH_AVCodec* codec) const {
  OH_AudioCodec_Destroy(codec);
}

OhosAudioDecoder::OhosAudioDecoder(
    scoped_refptr<base::SequencedTaskRunner> task_runner,
    std::unique_ptr<MediaLog> media_log)
    : task_runner_(std::move(task_runner)), media_log_(std::move(media_log)) {
  DETACH_FROM_SEQUENCE(sequence_checker_);
}

OhosAudioDecoder::~OhosAudioDecoder() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  AbortPendingDecodes(DecoderStatus::Codes::kAborted);
  DestroyCodec();
}

AudioDecoderType OhosAudioDecoder::GetDecoderType() const {
  // No enum value exists for AVCodecKit; adding one means changing the mojom
  // and UMA enums, which playback does not need. OhosVideoDecoder does the
  // same.
  return AudioDecoderType::kUnknown;
}

void OhosAudioDecoder::Initialize(const AudioDecoderConfig& config,
                                  CdmContext* cdm_context,
                                  InitCB init_cb,
                                  const OutputCB& output_cb,
                                  const WaitingCB& waiting_cb) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  InitCB bound_init_cb = base::BindPostTaskToCurrentDefault(std::move(init_cb));

  if (!config.IsValidConfig()) {
    std::move(bound_init_cb).Run(DecoderStatus::Codes::kUnsupportedConfig);
    return;
  }
  // An encrypted stream needs a DRM Kit CDM: the codec decrypts with its
  // session.
  if (config.is_encrypted() &&
      (!cdm_context || !cdm_context->GetOhosMediaKeySession())) {
    std::move(bound_init_cb)
        .Run(DecoderStatus::Codes::kUnsupportedEncryptionMode);
    return;
  }
  // Only what Chromium cannot do itself: decode AC-3 and DTS, or decrypt.
  // Clear AAC is left to the renderer's own decoders, which DecoderSelector
  // tries first anyway.
  const char* mime = OhosMimeTypeForAudioCodec(config.codec());
  if (config.codec() == AudioCodec::kAAC && config.is_encrypted()) {
    mime = OH_AVCODEC_MIMETYPE_AUDIO_AAC;
  }
  if (!mime) {
    std::move(bound_init_cb).Run(DecoderStatus::Codes::kUnsupportedConfig);
    return;
  }

  // Chromium re-initializes on a mid-stream config change; a fresh codec is
  // the simplest way to the new configuration.
  AbortPendingDecodes(DecoderStatus::Codes::kAborted);
  DestroyCodec();
  config_ = config;
  output_cb_ = output_cb;
  waiting_cb_ = waiting_cb;
  output_format_.reset();
  discard_helper_.reset();
  discard_sample_rate_ = 0;
  input_time_infos_.clear();
  logged_first_output_ = false;
  waiting_for_key_ = false;
  cdm_event_registration_.reset();
  cdm_context_ = config.is_encrypted() ? cdm_context : nullptr;
  if (cdm_context_) {
    // CdmContext posts the event back to this sequence.
    cdm_event_registration_ = cdm_context_->RegisterEventCB(
        base::BindRepeating(&OhosAudioDecoder::OnCdmEvent,
                            weak_factory_.GetWeakPtr()));
  }

  if (!CreateCodec(mime)) {
    DestroyCodec();
    state_ = State::kUninitialized;
    LOG(WARNING) << "OHOS audio decoder: " << GetCodecName(config_.codec())
                 << " initialization failed";
    std::move(bound_init_cb)
        .Run(DecoderStatus::Codes::kFailedToCreateDecoder);
    return;
  }
  state_ = State::kDecoding;
  std::move(bound_init_cb).Run(DecoderStatus::Codes::kOk);
}

void OhosAudioDecoder::Decode(scoped_refptr<DecoderBuffer> buffer,
                              DecodeCB decode_cb) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DecodeCB bound_decode_cb =
      base::BindPostTaskToCurrentDefault(std::move(decode_cb));
  if (state_ == State::kError || state_ == State::kUninitialized) {
    std::move(bound_decode_cb)
        .Run(state_ == State::kUninitialized
                 ? DecoderStatus::Codes::kNotInitialized
                 : DecoderStatus::Codes::kPlatformDecodeFailure);
    return;
  }
  pending_decodes_.emplace_back(std::move(buffer), std::move(bound_decode_cb));
  PumpInput();
}

void OhosAudioDecoder::Reset(base::OnceClosure closure) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  AbortPendingDecodes(DecoderStatus::Codes::kAborted);
  waiting_for_key_ = false;
  if (state_ == State::kDecoding || state_ == State::kDraining) {
    if (FlushAndRestartCodec()) {
      state_ = State::kDecoding;
    } else {
      EnterErrorState("flush on reset failed");
    }
  }
  task_runner_->PostTask(FROM_HERE, std::move(closure));
}

bool OhosAudioDecoder::NeedsBitstreamConversion() const {
  // Standard AAC goes in as ADTS; xHE-AAC uses raw access units (not ADTS).
  return config_.codec() == AudioCodec::kAAC &&
         config_.profile() != AudioCodecProfile::kXHE_AAC;
}

bool OhosAudioDecoder::IsPlatformDecoder() const {
  return true;
}

// static
void OhosAudioDecoder::OnCodecErrorThunk(OH_AVCodec* codec,
                                         int32_t error_code,
                                         void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE, base::BindOnce(&OhosAudioDecoder::OnCodecError, relay->decoder,
                                relay->generation.load(), error_code));
}

// static
void OhosAudioDecoder::OnStreamChangedThunk(OH_AVCodec* codec,
                                            OH_AVFormat* format,
                                            void* user_data) {
  RawOutputFormatSnapshot snapshot;
  if (format) {
    int32_t int_val = 0;
    if (OH_AVFormat_GetIntValue(format, OH_MD_KEY_AUD_SAMPLE_RATE, &int_val) &&
        int_val > 0) {
      snapshot.sample_rate = int_val;
    }
    if (OH_AVFormat_GetIntValue(format, OH_MD_KEY_AUD_CHANNEL_COUNT,
                                &int_val) &&
        int_val > 0) {
      snapshot.channels = int_val;
    }
    if (OH_AVFormat_GetIntValue(format, OH_MD_KEY_AUDIO_SAMPLE_FORMAT,
                                &int_val)) {
      snapshot.sample_format = int_val;
    }
    int64_t mask = 0;
    if (OH_AVFormat_GetLongValue(format, OH_MD_KEY_CHANNEL_LAYOUT, &mask) &&
        mask > 0) {
      snapshot.channel_layout = mask;
    }
  }
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE, base::BindOnce(&OhosAudioDecoder::OnStreamChanged,
                                relay->decoder, relay->generation.load(),
                                snapshot));
}

// static
void OhosAudioDecoder::OnNeedInputBufferThunk(OH_AVCodec* codec,
                                              uint32_t index,
                                              OH_AVBuffer* buffer,
                                              void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE,
      base::BindOnce(&OhosAudioDecoder::OnNeedInputBuffer, relay->decoder,
                     relay->generation.load(), CodecBuffer{index, buffer}));
}

// static
void OhosAudioDecoder::OnNewOutputBufferThunk(OH_AVCodec* codec,
                                              uint32_t index,
                                              OH_AVBuffer* buffer,
                                              void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE,
      base::BindOnce(&OhosAudioDecoder::OnNewOutputBuffer, relay->decoder,
                     relay->generation.load(), CodecBuffer{index, buffer}));
}

void OhosAudioDecoder::OnCodecError(uint32_t generation, int32_t error_code) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  if (cdm_context_ && error_code == AV_ERR_DRM_DECRYPT_FAILED) {
    if (!waiting_for_key_) {
      waiting_for_key_ = true;
      waiting_cb_.Run(WaitingReason::kNoDecryptionKey);
    }
    return;
  }
  MEDIA_LOG(ERROR, media_log_) << "AVCodecKit audio decoder error "
                               << error_code;
  EnterErrorState("codec reported an error");
}

void OhosAudioDecoder::OnStreamChanged(uint32_t generation,
                                       RawOutputFormatSnapshot snapshot) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  output_format_.reset();
  if (!UpdateOutputFormat(&snapshot)) {
    // Fall back to GetOutputDescription() when the first buffer arrives if
    // the stream-changed format only carried partial fields.
    output_format_.reset();
  }
}

void OhosAudioDecoder::OnNeedInputBuffer(uint32_t generation,
                                         CodecBuffer input) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  free_inputs_.push_back(input);
  PumpInput();
}

void OhosAudioDecoder::OnNewOutputBuffer(uint32_t generation,
                                         CodecBuffer output) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // A stale index belongs to a destroyed codec or was invalidated by a flush;
  // handing it back would be rejected, so it is simply forgotten.
  if (generation != generation_ || !codec_) {
    return;
  }

  OH_AVCodecBufferAttr attr = {};
  if (OH_AVBuffer_GetBufferAttr(output.buffer, &attr) != AV_ERR_OK) {
    OH_AudioCodec_FreeOutputBuffer(codec_.get(), output.index);
    EnterErrorState("output buffer has no attributes");
    return;
  }

  const bool is_eos = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
  scoped_refptr<AudioBuffer> audio_buffer;
  bool copy_failed = false;
  if (state_ != State::kError && attr.size > 0 &&
      !(attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA)) {
    audio_buffer = CopyOutput(attr, output.buffer);
    if (!audio_buffer) {
      copy_failed = true;
    }
  }

  // Always return the output buffer before invoking any client callback, which
  // may re-entrantly Reset(), re-Initialize(), or destroy `this`.
  OH_AudioCodec_FreeOutputBuffer(codec_.get(), output.index);

  if (copy_failed) {
    return;
  }

  const auto weak_this = weak_factory_.GetWeakPtr();
  if (audio_buffer) {
    EnsureDiscardHelper();
    AudioDiscardHelper::TimeInfo time_info;
    if (!input_time_infos_.empty()) {
      time_info = input_time_infos_.front();
      input_time_infos_.pop_front();
    } else {
      time_info = {base::Microseconds(attr.pts), kNoTimestamp, std::nullopt};
    }
    if (discard_helper_->ProcessBuffers(time_info, audio_buffer.get())) {
      output_cb_.Run(std::move(audio_buffer));
      if (!weak_this || generation != generation_ || state_ == State::kError) {
        return;
      }
    }
  }

  if (is_eos) {
    OnDrainComplete();
  }
}

void OhosAudioDecoder::OnDrainComplete() {
  if (state_ != State::kDraining) {
    return;
  }
  // The codec takes no input after end of stream; restart it so decoding
  // can go on without a Reset(), as the AudioDecoder contract allows.
  if (!FlushAndRestartCodec()) {
    EnterErrorState("restart after end of stream failed");
    return;
  }
  state_ = State::kDecoding;
  std::move(eos_decode_cb_).Run(DecoderStatus::Codes::kOk);
  PumpInput();
}

bool OhosAudioDecoder::CreateCodec(const char* mime) {
  if (!CanUseOhosNativeCodecs()) {
    return false;
  }
  codec_.reset(OH_AudioCodec_CreateByMime(mime, /*isEncoder=*/false));
  if (!codec_) {
    MEDIA_LOG(ERROR, media_log_) << "OH_AudioCodec_CreateByMime failed";
    return false;
  }

  ++generation_;
  relay_ = std::make_unique<CallbackRelay>(
      task_runner_, weak_factory_.GetWeakPtr(), generation_);
  OH_AVCodecCallback callbacks = {
      &OhosAudioDecoder::OnCodecErrorThunk,
      &OhosAudioDecoder::OnStreamChangedThunk,
      &OhosAudioDecoder::OnNeedInputBufferThunk,
      &OhosAudioDecoder::OnNewOutputBufferThunk,
  };
  if (OH_AudioCodec_RegisterCallback(codec_.get(), callbacks, relay_.get()) !=
      AV_ERR_OK) {
    MEDIA_LOG(ERROR, media_log_) << "OH_AudioCodec_RegisterCallback failed";
    return false;
  }

  // Interleaved 16-bit is asked for first; a decoder that will not take the
  // request gets its own default instead. Either way the format actually
  // produced is read back from the output description.
  OH_AVErrCode result = AV_ERR_UNKNOWN;
  for (const bool ask_for_s16 : {true, false}) {
    ScopedOhosAVFormat format(OH_AVFormat_Create());
    if (!format) {
      return false;
    }
    OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_AUD_CHANNEL_COUNT,
                            config_.channels());
    OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_AUD_SAMPLE_RATE,
                            config_.samples_per_second());
    if (ask_for_s16) {
      OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_AUDIO_SAMPLE_FORMAT,
                              SAMPLE_S16LE);
    }
    if (config_.codec() == AudioCodec::kAAC) {
      // Standard AAC receives ADTS frames (NeedsBitstreamConversion()), whereas
      // xHE-AAC receives raw USAC access units + AudioSpecificConfig (note:
      // OH_MD_KEY_AAC_IS_ADTS=0 specifies LATM, so omit it for xHE-AAC).
      if (config_.profile() != AudioCodecProfile::kXHE_AAC) {
        OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_AAC_IS_ADTS, 1);
      }
      std::vector<uint8_t> extra_data = config_.extra_data();
      if (!extra_data.empty()) {
        OH_AVFormat_SetBuffer(format.get(), OH_MD_KEY_CODEC_CONFIG,
                              extra_data.data(), extra_data.size());
      }
    }
    result = OH_AudioCodec_Configure(codec_.get(), format.get());
    if (result == AV_ERR_OK) {
      break;
    }
    OH_AudioCodec_Reset(codec_.get());
  }
  if (result != AV_ERR_OK) {
    MEDIA_LOG(ERROR, media_log_)
        << "OH_AudioCodec_Configure failed: "
        << base::NumberToString(static_cast<int>(result));
    return false;
  }
  if (cdm_context_) {
    // Must come before Prepare(). Software crypto only: the output stays in
    // ordinary memory.
    result = OH_AudioCodec_SetDecryptionConfig(
        codec_.get(), cdm_context_->GetOhosMediaKeySession(),
        /*secureAudio=*/false);
    if (result != AV_ERR_OK) {
      MEDIA_LOG(ERROR, media_log_)
          << "OH_AudioCodec_SetDecryptionConfig failed: "
          << base::NumberToString(static_cast<int>(result));
      return false;
    }
  }
  if (OH_AudioCodec_Prepare(codec_.get()) != AV_ERR_OK ||
      OH_AudioCodec_Start(codec_.get()) != AV_ERR_OK) {
    MEDIA_LOG(ERROR, media_log_) << "OH_AudioCodec_Prepare/Start failed";
    return false;
  }
  VLOG(1) << "OHOS audio decoder: " << GetCodecName(config_.codec()) << " "
          << config_.channels() << " ch " << config_.samples_per_second()
          << " Hz on the system decoder"
          << (cdm_context_ ? ", decrypting" : "");
  return true;
}

void OhosAudioDecoder::DestroyCodec() {
  // Invalidate before destroying so that callbacks already posted by this
  // codec are ignored even if a new codec reuses their indices.
  ++generation_;
  free_inputs_.clear();
  input_time_infos_.clear();
  codec_.reset();
  relay_.reset();
  output_format_.reset();
  discard_helper_.reset();
  discard_sample_rate_ = 0;
}

bool OhosAudioDecoder::FlushAndRestartCodec() {
  if (!codec_) {
    return false;
  }
  // No callback fires between Flush() and Start(), so bumping the generation
  // in between cleanly separates the callbacks from before and after it.
  if (OH_AudioCodec_Flush(codec_.get()) != AV_ERR_OK) {
    return false;
  }
  ++generation_;
  relay_->generation.store(generation_);
  free_inputs_.clear();
  input_time_infos_.clear();
  if (discard_helper_) {
    const int rate = output_format_ ? output_format_->sample_rate
                                    : config_.samples_per_second();
    discard_helper_->Reset(ScaledCodecDelayFrames(rate));
  }
  return OH_AudioCodec_Start(codec_.get()) == AV_ERR_OK;
}

void OhosAudioDecoder::PumpInput() {
  while (state_ == State::kDecoding && !pending_decodes_.empty() &&
         !free_inputs_.empty()) {
    if (cdm_context_ && pending_decodes_.front().buffer->decrypt_config() &&
        !cdm_context_->OhosHasUsableKey()) {
      // Without a key the codec would fail the sample; wait for the license.
      if (!waiting_for_key_) {
        waiting_for_key_ = true;
        waiting_cb_.Run(WaitingReason::kNoDecryptionKey);
      }
      return;
    }
    const PendingDecode& pending_ref = pending_decodes_.front();
    const CodecBuffer& input_ref = free_inputs_.front();
    const QueueResult result = QueueInput(input_ref, *pending_ref.buffer);
    if (result == QueueResult::kNoKey) {
      if (!waiting_for_key_) {
        waiting_for_key_ = true;
        waiting_cb_.Run(WaitingReason::kNoDecryptionKey);
      }
      return;
    }

    PendingDecode pending = std::move(pending_decodes_.front());
    pending_decodes_.pop_front();
    free_inputs_.pop_front();

    if (result == QueueResult::kError) {
      std::move(pending.decode_cb)
          .Run(DecoderStatus::Codes::kPlatformDecodeFailure);
      EnterErrorState("could not queue input");
      return;
    }
    if (pending.buffer->end_of_stream()) {
      state_ = State::kDraining;
      eos_decode_cb_ = std::move(pending.decode_cb);
      return;
    }
    input_time_infos_.push_back(
        AudioDiscardHelper::TimeInfo::FromBuffer(*pending.buffer));
    std::move(pending.decode_cb).Run(DecoderStatus::Codes::kOk);
  }
}

OhosAudioDecoder::QueueResult OhosAudioDecoder::QueueInput(
    const CodecBuffer& input,
    const DecoderBuffer& buffer) {
  OH_AVCodecBufferAttr attr = {};
  if (buffer.end_of_stream()) {
    attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
  } else {
    uint8_t* address = OH_AVBuffer_GetAddr(input.buffer);
    const int32_t capacity = OH_AVBuffer_GetCapacity(input.buffer);
    if (!address || capacity <= 0 ||
        buffer.size() > static_cast<size_t>(capacity)) {
      MEDIA_LOG(ERROR, media_log_)
          << "Audio input of " << buffer.size()
          << " bytes does not fit a codec buffer of " << capacity;
      return QueueResult::kError;
    }
    // SAFETY: AVCodecKit guarantees `capacity` bytes at `address` for as long
    // as the index is not pushed back.
    auto destination =
        UNSAFE_BUFFERS(base::span(address, static_cast<size_t>(capacity)));
    destination.first(buffer.size())
        .copy_from(buffer.subspan(0, buffer.size()));
    attr.pts = buffer.timestamp().InMicroseconds();
    attr.size = static_cast<int32_t>(buffer.size());
    attr.flags = AVCODEC_BUFFER_FLAGS_NONE;
    if (cdm_context_ && !AttachOhosCencInfo(buffer.decrypt_config(),
                                            buffer.size(), input.buffer)) {
      MEDIA_LOG(ERROR, media_log_) << "Unsupported audio encryption layout";
      return QueueResult::kError;
    }
  }
  if (OH_AVBuffer_SetBufferAttr(input.buffer, &attr) != AV_ERR_OK) {
    return QueueResult::kError;
  }
  const OH_AVErrCode status =
      OH_AudioCodec_PushInputBuffer(codec_.get(), input.index);
  if (status == AV_ERR_DRM_DECRYPT_FAILED && cdm_context_) {
    return QueueResult::kNoKey;
  }
  return status == AV_ERR_OK ? QueueResult::kOk : QueueResult::kError;
}

void OhosAudioDecoder::OnCdmEvent(CdmContext::Event event) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (event != CdmContext::Event::kHasAdditionalUsableKey ||
      !waiting_for_key_) {
    return;
  }
  waiting_for_key_ = false;
  PumpInput();
}

size_t OhosAudioDecoder::ScaledCodecDelayFrames(int sample_rate) const {
  if (config_.codec_delay() <= 0 || config_.samples_per_second() <= 0 ||
      sample_rate <= 0) {
    return 0;
  }
  base::CheckedNumeric<int64_t> scaled = config_.codec_delay();
  scaled *= sample_rate;
  scaled /= config_.samples_per_second();
  int64_t frames = 0;
  return (scaled.AssignIfValid(&frames) && frames > 0)
             ? static_cast<size_t>(frames)
             : 0;
}

void OhosAudioDecoder::EnsureDiscardHelper() {
  const int sample_rate = output_format_ ? output_format_->sample_rate
                                         : config_.samples_per_second();
  if (!discard_helper_ || discard_sample_rate_ != sample_rate) {
    discard_sample_rate_ = sample_rate;
    discard_helper_ = std::make_unique<AudioDiscardHelper>(
        sample_rate, /*decoder_delay=*/0, /*delayed_discard=*/false);
    discard_helper_->Reset(ScaledCodecDelayFrames(sample_rate));
  }
}

bool OhosAudioDecoder::UpdateOutputFormat(
    const RawOutputFormatSnapshot* snapshot) {
  ScopedOhosAVFormat format;
  auto need_desc = [&]() -> OH_AVFormat* {
    if (!format && codec_) {
      format.reset(OH_AudioCodec_GetOutputDescription(codec_.get()));
    }
    return format.get();
  };
  const int channels =
      (snapshot && snapshot->channels)
          ? *snapshot->channels
          : ReadIntOr(need_desc(), OH_MD_KEY_AUD_CHANNEL_COUNT,
                      config_.channels());
  const int sample_rate =
      (snapshot && snapshot->sample_rate)
          ? *snapshot->sample_rate
          : ReadIntOr(need_desc(), OH_MD_KEY_AUD_SAMPLE_RATE,
                      config_.samples_per_second());
  int32_t raw_format = SAMPLE_S16LE;
  if (snapshot && snapshot->sample_format) {
    raw_format = *snapshot->sample_format;
  } else if (OH_AVFormat* desc = need_desc()) {
    OH_AVFormat_GetIntValue(desc, OH_MD_KEY_AUDIO_SAMPLE_FORMAT, &raw_format);
  }
  const std::optional<SampleFormat> sample_format =
      SampleFormatFromOhos(raw_format);
  int64_t mask = 0;
  if (snapshot && snapshot->channel_layout) {
    mask = *snapshot->channel_layout;
  } else if (OH_AVFormat* desc = need_desc()) {
    OH_AVFormat_GetLongValue(desc, OH_MD_KEY_CHANNEL_LAYOUT, &mask);
  }
  if (!sample_format || channels <= 0 || channels > limits::kMaxChannels ||
      sample_rate < limits::kMinSampleRate ||
      sample_rate > limits::kMaxSampleRate) {
    if (!snapshot) {
      MEDIA_LOG(ERROR, media_log_)
          << "Unusable audio decoder output: format " << raw_format << ", "
          << channels << " ch, " << sample_rate << " Hz";
    }
    return false;
  }
  output_format_ = OutputFormat{
      *sample_format,
      ChannelLayoutFromOhos(mask, channels, config_.channel_layout()),
      channels, sample_rate, raw_format};
  return true;
}

scoped_refptr<AudioBuffer> OhosAudioDecoder::CopyOutput(
    const OH_AVCodecBufferAttr& attr,
    OH_AVBuffer* buffer) {
  if (!output_format_ && !UpdateOutputFormat()) {
    EnterErrorState("unusable output format");
    return nullptr;
  }
  const OutputFormat& out = *output_format_;
  uint8_t* address = OH_AVBuffer_GetAddr(buffer);
  const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
  base::CheckedNumeric<size_t> end = attr.offset;
  end += attr.size;
  if (!address || capacity <= 0 || attr.offset < 0 || !end.IsValid() ||
      end.ValueOrDie() > static_cast<size_t>(capacity)) {
    EnterErrorState("output buffer out of range");
    return nullptr;
  }
  const size_t source_bytes_per_sample =
      OhosSourceBytesPerSample(out.raw_ohos_format, out.sample_format);
  const size_t bytes_per_frame =
      source_bytes_per_sample * static_cast<size_t>(out.channels);
  const size_t frames = static_cast<size_t>(attr.size) / bytes_per_frame;
  if (frames == 0) {
    return nullptr;
  }
  // SAFETY: AVCodecKit guarantees `capacity` bytes at `address` until the
  // output index is freed, which happens right after this copy.
  auto data =
      UNSAFE_BUFFERS(base::span(address, static_cast<size_t>(capacity)))
          .subspan(static_cast<size_t>(attr.offset), frames * bytes_per_frame);

  scoped_refptr<AudioBuffer> audio_buffer;
  const base::TimeDelta raw_pts = base::Microseconds(attr.pts);
  if (out.raw_ohos_format == SAMPLE_S24LE) {
    const size_t total_samples = frames * static_cast<size_t>(out.channels);
    std::vector<int32_t> unpacked(total_samples);
    for (size_t i = 0; i < total_samples; ++i) {
      const size_t base_idx = i * 3u;
      const uint32_t low = static_cast<uint32_t>(data[base_idx]);
      const uint32_t mid = static_cast<uint32_t>(data[base_idx + 1u]) << 8;
      const uint32_t high = static_cast<uint32_t>(data[base_idx + 2u]) << 16;
      // Arithmetic shift aligns 24-bit signed PCM into the top 24 bits of S32.
      unpacked[i] = static_cast<int32_t>((low | mid | high) << 8);
    }
    const std::array<base::span<const uint8_t>, 1> planes = {
        base::as_byte_span(unpacked)};
    audio_buffer = AudioBuffer::CopyFrom(
        kSampleFormatS32, out.channel_layout, out.channels, out.sample_rate,
        static_cast<int>(frames), planes, raw_pts);
  } else if (IsOhosPlanarFormat(out.raw_ohos_format)) {
    const size_t plane_bytes = frames * source_bytes_per_sample;
    std::vector<base::span<const uint8_t>> planes;
    planes.reserve(static_cast<size_t>(out.channels));
    for (int ch = 0; ch < out.channels; ++ch) {
      planes.push_back(
          data.subspan(static_cast<size_t>(ch) * plane_bytes, plane_bytes));
    }
    audio_buffer = AudioBuffer::CopyFrom(
        out.sample_format, out.channel_layout, out.channels, out.sample_rate,
        static_cast<int>(frames), planes, raw_pts);
  } else {
    const std::array<base::span<const uint8_t>, 1> planes = {data};
    audio_buffer = AudioBuffer::CopyFrom(
        out.sample_format, out.channel_layout, out.channels, out.sample_rate,
        static_cast<int>(frames), planes, raw_pts);
  }

  if (!audio_buffer) {
    EnterErrorState("could not copy decoded audio");
    return nullptr;
  }
  if (!logged_first_output_) {
    logged_first_output_ = true;
    VLOG(1) << "OHOS audio decoder: first output "
            << SampleFormatToString(out.sample_format) << " "
            << ChannelLayoutToString(out.channel_layout) << " "
            << out.channels << " ch " << out.sample_rate << " Hz";
  }
  return audio_buffer;
}

void OhosAudioDecoder::EnterErrorState(const char* reason) {
  LOG(ERROR) << "OhosAudioDecoder error: " << reason;
  MEDIA_LOG(ERROR, media_log_) << "OhosAudioDecoder: " << reason;
  state_ = State::kError;
  DestroyCodec();
  AbortPendingDecodes(DecoderStatus::Codes::kPlatformDecodeFailure);
}

void OhosAudioDecoder::AbortPendingDecodes(DecoderStatus status) {
  base::circular_deque<PendingDecode> pending;
  pending.swap(pending_decodes_);
  for (PendingDecode& decode : pending) {
    std::move(decode.decode_cb).Run(status);
  }
  if (eos_decode_cb_) {
    std::move(eos_decode_cb_).Run(status);
  }
}

}  // namespace media
