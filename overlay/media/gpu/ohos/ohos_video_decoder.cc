// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "media/gpu/ohos/ohos_video_decoder.h"

#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcodec_videodecoder.h>
#include <multimedia/player_framework/native_averrors.h>
#include <multimedia/player_framework/native_avformat.h>
#include <native_buffer/native_buffer.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_descriptor_watcher_posix.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/message_loop/message_pump_type.h"
#include "base/no_destructor.h"
#include "base/numerics/checked_math.h"
#include "base/posix/eintr_wrapper.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/threading/thread.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/trace_event/trace_event.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/config/gpu_driver_bug_workarounds.h"
#include "media/base/decrypt_config.h"
#include "media/base/format_utils.h"
#include "media/base/video_codecs.h"
#include "media/base/video_frame.h"
#include "media/base/video_types.h"
#include "media/base/waiting.h"
#include "media/gpu/ohos/ohos_cenc_info.h"
#include "media/gpu/ohos/ohos_codec_util.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/libyuv/include/libyuv/planar_functions.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/gpu_fence.h"
#include "ui/ozone/platform/ohos/ohos_native_pixmap.h"
#include "ui/ozone/platform/ohos/ohos_video_graphite_metadata.h"
#include "gpu/vulkan/vulkan_ycbcr_info.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"

namespace media {

namespace {

// Decode callbacks complete as soon as a buffer is inside the codec, so this
// only bounds how far the demuxer can run ahead of free codec input slots.
constexpr int kMaxDecodeRequests = 4;
constexpr size_t kMaxSurfaceFramesInFlight = 4;

BASE_FEATURE(kOhosZeroCopyVideo,
             "OhosZeroCopyVideo",
             base::FEATURE_ENABLED_BY_DEFAULT);

int32_t ReadIntOr(OH_AVFormat* format, const char* key, int32_t fallback) {
  int32_t value = 0;
  if (format && OH_AVFormat_GetIntValue(format, key, &value) && value > 0) {
    return value;
  }
  return fallback;
}

// A key's value as reported, zero included; -1 when it was not reported.
int32_t ReadIntOrMissing(OH_AVFormat* format, const char* key) {
  int32_t value = 0;
  return format && OH_AVFormat_GetIntValue(format, key, &value) ? value : -1;
}

bool RequiresP010(VideoCodecProfile profile) {
  return profile == HEVCPROFILE_MAIN10 || profile == VP9PROFILE_PROFILE2;
}

// Promote the active hardware decoder sequence thread (which on the OHOS phone
// browser media service starts as a USER_VISIBLE ThreadPool thread at default
// QoS) to QOS_USER_INTERACTIVE so input pumping and zero-copy output handoff
// are not demoted to little cores under load.
void EnsureOhosMediaThreadQoS() {
  thread_local bool applied = false;
  if (applied) {
    return;
  }
  applied = true;
  using SetThreadQoSFn = int (*)(int);
  static const SetThreadQoSFn set_qos = []() -> SetThreadQoSFn {
    void* handle = dlopen("libqos.so", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
      handle = dlopen("libqos.z.so", RTLD_LAZY | RTLD_LOCAL);
    }
    return handle ? reinterpret_cast<SetThreadQoSFn>(
                        dlsym(handle, "OH_QoS_SetThreadQoS"))
                  : nullptr;
  }();
  if (set_qos) {
    set_qos(5);  // QOS_USER_INTERACTIVE
  }
}

class OhosVideoLeaseMonitor {
 public:
  static OhosVideoLeaseMonitor& Get() {
    static base::NoDestructor<OhosVideoLeaseMonitor> instance;
    return *instance;
  }

  void Watch(base::ScopedFD receiver,
             scoped_refptr<gfx::NativePixmap> lease,
             uint64_t overlay_token,
             bool graphite,
             scoped_refptr<VideoFrame> frame,
             base::OnceCallback<void(scoped_refptr<VideoFrame>)> ready) {
    thread_.task_runner()->PostTask(
        FROM_HERE,
        base::BindOnce(&OhosVideoLeaseMonitor::StartWatch,
                       base::Unretained(this), std::move(receiver),
                       std::move(lease), overlay_token, graphite,
                       std::move(frame), std::move(ready)));
  }

 private:
  friend class base::NoDestructor<OhosVideoLeaseMonitor>;

  struct Entry {
    base::ScopedFD receiver;
    scoped_refptr<gfx::NativePixmap> lease;
    uint64_t overlay_token = 0;
    bool waiting_metadata = false;
    ui::OhosVideoGraphiteMetadata metadata{};
    size_t metadata_bytes = 0;
    scoped_refptr<VideoFrame> frame;
    base::OnceCallback<void(scoped_refptr<VideoFrame>)> ready;
    base::OneShotTimer metadata_timer;
    std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher;
  };

  OhosVideoLeaseMonitor() : thread_("OhosVideoLeaseMonitor") {
    thread_.StartWithOptions(
        base::Thread::Options(base::MessagePumpType::IO, 0));
  }
  ~OhosVideoLeaseMonitor() = default;

  void StartWatch(base::ScopedFD receiver,
                  scoped_refptr<gfx::NativePixmap> lease,
                  uint64_t overlay_token,
                  bool graphite,
                  scoped_refptr<VideoFrame> frame,
                  base::OnceCallback<void(scoped_refptr<VideoFrame>)> ready) {
    if (!receiver.is_valid()) {
      if (graphite && ready) {
        LOG(ERROR) << "OHOS Graphite video: import metadata missing/invalid";
        std::move(ready).Run(nullptr);
      }
      if (overlay_token) {
        ui::UnregisterOhosVideoOverlay(overlay_token);
      }
      return;
    }
    const int flags = fcntl(receiver.get(), F_GETFL, 0);
    if (flags >= 0 && !(flags & O_NONBLOCK)) {
      fcntl(receiver.get(), F_SETFL, flags | O_NONBLOCK);
    }
    const uint64_t id = next_id_++;
    auto entry = std::make_unique<Entry>();
    entry->receiver = std::move(receiver);
    entry->lease = std::move(lease);
    entry->overlay_token = overlay_token;
    entry->waiting_metadata = graphite;
    entry->frame = std::move(frame);
    entry->ready = std::move(ready);
    if (graphite) {
      entry->metadata_timer.Start(
          FROM_HERE, base::Seconds(5),
          base::BindOnce(&OhosVideoLeaseMonitor::OnMetadataTimeout,
                         base::Unretained(this), id));
    }
    const int fd = entry->receiver.get();
    auto* entry_ptr = entry.get();
    entries_.emplace(id, std::move(entry));
    entry_ptr->watcher = base::FileDescriptorWatcher::WatchReadable(
        fd, base::BindRepeating(&OhosVideoLeaseMonitor::OnReadable,
                                base::Unretained(this), id));
    if (!entry_ptr->watcher) {
      PLOG(WARNING) << "OHOS video lease watcher setup failed; releasing lease";
      FinishEntry(id);
      return;
    }
    // Drain immediately in case metadata or EOF is already queued.
    OnReadable(id);
  }

  void OnMetadataTimeout(uint64_t id) {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
      return;
    }
    auto& entry = it->second;
    if (!entry->waiting_metadata) {
      return;
    }
    entry->waiting_metadata = false;
    entry->frame.reset();
    LOG(ERROR) << "OHOS Graphite video: import metadata missing/invalid";
    if (entry->ready) {
      std::move(entry->ready).Run(nullptr);
    }
  }

  void OnReadable(uint64_t id) {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
      return;
    }
    auto& entry = it->second;
    for (;;) {
      if (entry->waiting_metadata) {
        auto bytes = base::as_writable_bytes(base::span(entry->metadata.words))
                         .subspan(entry->metadata_bytes);
        const ssize_t count = HANDLE_EINTR(
            recv(entry->receiver.get(), bytes.data(), bytes.size(),
                 MSG_DONTWAIT));
        if (count > 0) {
          entry->metadata_bytes += static_cast<size_t>(count);
          if (entry->metadata_bytes == sizeof(entry->metadata.words)) {
            entry->metadata_timer.Stop();
            entry->waiting_metadata = false;
            const auto size =
                entry->lease ? entry->lease->GetBufferSize() : gfx::Size();
            const bool valid =
                size.width() > 0 && size.height() > 0 &&
                entry->metadata.IsValid(static_cast<uint32_t>(size.width()),
                                        static_cast<uint32_t>(size.height()));
            if (valid && entry->frame) {
              const auto& word = entry->metadata.words;
              entry->frame->metadata().ycbcr_info = gpu::VulkanYCbCrInfo(
                  word[4],
                  static_cast<uint64_t>(word[5]) |
                      (static_cast<uint64_t>(word[6]) << 32),
                  word[7], word[8], word[9], word[10], word[11]);
              TRACE_EVENT_INSTANT("media",
                                  "OhosGraphiteVideoMetadataReceived");
            } else {
              LOG(ERROR)
                  << "OHOS Graphite video: import metadata missing/invalid";
              entry->frame.reset();
            }
            if (entry->ready) {
              std::move(entry->ready).Run(std::move(entry->frame));
            }
          }
          continue;
        }
        if (count == 0) {
          FinishEntry(id);
          return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          return;
        }
        PLOG(WARNING) << "OHOS video lease socket failed; releasing lease";
        FinishEntry(id);
        return;
      }

      char discarded[64];
      const ssize_t count = HANDLE_EINTR(recv(
          entry->receiver.get(), discarded, sizeof(discarded), MSG_DONTWAIT));
      if (count > 0) {
        continue;
      }
      if (count == 0) {
        FinishEntry(id);
        return;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return;
      }
      PLOG(WARNING) << "OHOS video lease socket failed; releasing lease";
      FinishEntry(id);
      return;
    }
  }

  void FinishEntry(uint64_t id) {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
      return;
    }
    auto entry = std::move(it->second);
    entries_.erase(it);
    entry->metadata_timer.Stop();
    if (entry->waiting_metadata) {
      entry->waiting_metadata = false;
      entry->frame.reset();
      LOG(ERROR) << "OHOS Graphite video: import metadata missing/invalid";
      if (entry->ready) {
        std::move(entry->ready).Run(nullptr);
      }
    }
    // Disarm watcher before closing receiver fd.
    entry->watcher.reset();
    if (entry->overlay_token) {
      ui::UnregisterOhosVideoOverlay(entry->overlay_token);
    }
  }

  base::Thread thread_;
  uint64_t next_id_ = 1;
  std::map<uint64_t, std::unique_ptr<Entry>> entries_;
};

}  // namespace

struct OhosVideoDecoder::CallbackRelay {
  CallbackRelay(scoped_refptr<base::SequencedTaskRunner> task_runner,
                base::WeakPtr<OhosVideoDecoder> decoder,
                uint32_t generation)
      : task_runner(std::move(task_runner)),
        decoder(std::move(decoder)),
        generation(generation) {}

  const scoped_refptr<base::SequencedTaskRunner> task_runner;
  // Only dereferenced on `task_runner`; copying it on codec threads is safe.
  const base::WeakPtr<OhosVideoDecoder> decoder;
  // Mirrors OhosVideoDecoder::generation_ so codec threads can read it.
  std::atomic<uint32_t> generation;
};

class OhosVideoDecoder::SurfaceVisibilityObserver final
    : public ui::OhosApplicationVisibilityObserver {
 public:
  explicit SurfaceVisibilityObserver(base::RepeatingCallback<void(bool)> changed)
      : changed_(std::move(changed)) {
    ui::AddOhosApplicationVisibilityObserver(this);
  }
  ~SurfaceVisibilityObserver() override {
    ui::RemoveOhosApplicationVisibilityObserver(this);
  }

  void OnOhosApplicationVisibilityChanged(bool visible) override {
    // A codec error can unregister and destroy this observer during Run().
    auto changed = changed_;
    changed.Run(visible);
  }

 private:
  const base::RepeatingCallback<void(bool)> changed_;
};

OhosVideoDecoder::PendingDecode::PendingDecode(
    scoped_refptr<DecoderBuffer> buffer,
    DecodeCB decode_cb)
    : buffer(std::move(buffer)), decode_cb(std::move(decode_cb)) {}
OhosVideoDecoder::PendingDecode::PendingDecode(PendingDecode&&) = default;
OhosVideoDecoder::PendingDecode& OhosVideoDecoder::PendingDecode::operator=(
    PendingDecode&&) = default;
OhosVideoDecoder::PendingDecode::~PendingDecode() = default;

void OhosVideoDecoder::CodecDeleter::operator()(OH_AVCodec* codec) const {
  OH_VideoDecoder_Destroy(codec);
}

OhosVideoDecoder::OhosVideoDecoder(
    scoped_refptr<base::SequencedTaskRunner> task_runner,
    std::unique_ptr<MediaLog> media_log,
    SupportedVideoDecoderConfigs supported_configs,
    scoped_refptr<base::SequencedTaskRunner> gpu_task_runner,
    OhosVideoFrameConverter::GetCommandBufferStubCB get_stub_cb,
    const gpu::GpuDriverBugWorkarounds& workarounds,
    OhosGetSharedImageInterfaceCB get_browser_sii)
    : task_runner_(std::move(task_runner)),
      media_log_(std::move(media_log)),
      supported_configs_(std::move(supported_configs)),
      gpu_task_runner_(std::move(gpu_task_runner)),
      frame_converter_(gpu_task_runner_
                           ? base::MakeRefCounted<OhosVideoFrameConverter>(
                                 gpu_task_runner_,
                                 std::move(get_stub_cb),
                                 workarounds)
                           : nullptr),
      get_browser_sii_(std::move(get_browser_sii)),
      allow_webgpu_native_video_(!workarounds.disable_webgpu_shared_images) {
  DETACH_FROM_SEQUENCE(sequence_checker_);
}

OhosVideoDecoder::~OhosVideoDecoder() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  AbortPendingDecodes(DecoderStatus::Codes::kAborted);
  DestroyCodec();
}

void OhosVideoDecoder::Initialize(const VideoDecoderConfig& config,
                                  bool low_delay,
                                  CdmContext* cdm_context,
                                  InitCB init_cb,
                                  const OutputCB& output_cb,
                                  const WaitingCB& waiting_cb) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  EnsureOhosMediaThreadQoS();
  InitCB bound_init_cb = base::BindPostTaskToCurrentDefault(std::move(init_cb));

  if (!config.IsValidConfig()) {
    std::move(bound_init_cb).Run(DecoderStatus::Codes::kUnsupportedConfig);
    return;
  }
  // An encrypted stream needs a DRM Kit CDM: the codec decrypts with its
  // session. H.264 and HEVC only; DRM Kit decrypts nothing else.
  if (config.is_encrypted() &&
      (!cdm_context || !cdm_context->GetOhosMediaKeySession() ||
       (config.codec() != VideoCodec::kH264 &&
        config.codec() != VideoCodec::kHEVC))) {
    std::move(bound_init_cb)
        .Run(DecoderStatus::Codes::kUnsupportedEncryptionMode);
    return;
  }
  // WebM alpha is separate auxiliary data; AVCodecKit's NV12/P010 output
  // cannot preserve it. Let Chromium select its software decoder instead.
  if (config.alpha_mode() != VideoDecoderConfig::AlphaMode::kIsOpaque) {
    std::move(bound_init_cb).Run(DecoderStatus::Codes::kUnsupportedConfig);
    return;
  }
  if (!std::ranges::any_of(supported_configs_,
                           [&config](const SupportedVideoDecoderConfig& s) {
                             return s.Matches(config);
                           })) {
    std::move(bound_init_cb).Run(DecoderStatus::Codes::kUnsupportedConfig);
    return;
  }

  // Chromium re-initializes on a mid-stream config change. AVCodecKit only
  // takes new dimensions through Reset() plus Configure(), so a fresh codec
  // is the simpler path to the same state.
  AbortPendingDecodes(DecoderStatus::Codes::kAborted);
  DestroyCodec();
  config_ = config;
  low_delay_ = low_delay;
  estimated_fps_.reset();
  output_cb_ = output_cb;
  waiting_cb_ = waiting_cb;
  output_layout_.reset();
  surface_frame_count_ = 0;
  buffer_frame_logged_ = false;
  waiting_for_key_ = false;
  cdm_event_registration_.reset();
  cdm_context_ = config.is_encrypted() ? cdm_context : nullptr;
  if (cdm_context_) {
    // CdmContext posts the event back to this sequence.
    cdm_event_registration_ = cdm_context_->RegisterEventCB(
        base::BindRepeating(&OhosVideoDecoder::OnCdmEvent,
                            weak_factory_.GetWeakPtr()));
  }

  state_ = State::kUninitialized;
  surface_enabled_ = false;
  const bool eligible = config_.codec() == VideoCodec::kH264 ||
                        config_.profile() == HEVCPROFILE_MAIN ||
                        config_.profile() == HEVCPROFILE_MAIN10 ||
                        config_.profile() == VP9PROFILE_PROFILE0 ||
                        config_.profile() == VP9PROFILE_PROFILE2 ||
                        config_.profile() == AV1PROFILE_PROFILE_MAIN;
  // Protected Vulkan memory/import is not enabled on the phone GPU device.
  if (get_browser_sii_ && base::FeatureList::IsEnabled(kOhosZeroCopyVideo) &&
      eligible && !config_.is_encrypted()) {
    get_browser_sii_.Run(base::BindPostTask(
        task_runner_, base::BindOnce(&OhosVideoDecoder::OnBrowserGpuInitialized,
                                     weak_factory_.GetWeakPtr(), generation_,
                                     std::move(bound_init_cb))));
    return;
  }
  if (frame_converter_ &&
      base::FeatureList::IsEnabled(kOhosZeroCopyVideo) && eligible) {
    gpu_task_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(
            &OhosVideoFrameConverter::Initialize, frame_converter_,
            // AV1 Main can be either 8 or 10 bit. Require P010 import support
            // up front; select the actual frame format from each NativeBuffer.
            (RequiresP010(config_.profile()) ||
             config_.codec() == VideoCodec::kAV1)
                ? viz::MultiPlaneFormat::kP010
                : viz::MultiPlaneFormat::kNV12,
            config_.is_encrypted(),
            base::BindPostTask(
                task_runner_,
                base::BindOnce(&OhosVideoDecoder::OnGpuInitialized,
                               weak_factory_.GetWeakPtr(), generation_,
                               std::move(bound_init_cb)))));
    return;
  }
  if (base::FeatureList::IsEnabled(kOhosZeroCopyVideo)) {
    VLOG(1) << "OHOS video zero-copy: "
            << (frame_converter_ ? "profile ineligible" : "browser media")
            << "; buffer mode";
  }
  FinishInitialize(std::move(bound_init_cb));
}

void OhosVideoDecoder::OnGpuInitialized(uint32_t generation,
                                        InitCB init_cb,
                                        bool supported) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    std::move(init_cb).Run(DecoderStatus::Codes::kAborted);
    return;
  }
  surface_enabled_ = supported;
  if (!supported) {
    LOG(WARNING)
        << "OHOS video zero-copy: GPU import/fences unavailable; buffer mode";
  }
  FinishInitialize(std::move(init_cb));
}

void OhosVideoDecoder::OnBrowserGpuInitialized(
    uint32_t generation,
    InitCB init_cb,
    scoped_refptr<gpu::SharedImageInterface> sii,
    gpu::GpuDriverBugWorkarounds workarounds) {
  if (generation != generation_) {
    std::move(init_cb).Run(DecoderStatus::Codes::kAborted);
    return;
  }
  browser_sii_ = std::move(sii);
  allow_webgpu_native_video_ = !workarounds.disable_webgpu_shared_images;
  surface_enabled_ =
      browser_sii_ && !browser_sii_->IsLost() &&
      browser_sii_->GetCapabilities().supports_ohos_video_native_buffers;
  VLOG(1) << "OHOS phone video: native-buffer path=" << surface_enabled_;
  FinishInitialize(std::move(init_cb));
}

void OhosVideoDecoder::FinishInitialize(InitCB init_cb) {
  DecoderStatus status = CreateCodec();
  if (!status.is_ok() && surface_enabled_) {
    // No compressed input has been consumed; retry safely with the old path.
    LOG(WARNING)
        << "OHOS video zero-copy: surface initialization failed; buffer mode: "
        << status.message();
    DestroyCodec();
    surface_enabled_ = false;
    status = CreateCodec();
  }
  if (!status.is_ok()) {
    MEDIA_LOG(ERROR, media_log_)
        << "AVCodecKit decoder creation failed: " << status.message();
    LOG(WARNING) << "OHOS video decoder: " << GetProfileName(config_.profile())
                 << " hardware initialization failed; trying next decoder: "
                 << status.message();
    DestroyCodec();
    state_ = State::kUninitialized;
    std::move(init_cb).Run(std::move(status));
    return;
  }
  state_ = State::kDecoding;
  std::move(init_cb).Run(DecoderStatus::Codes::kOk);
}

void OhosVideoDecoder::Decode(scoped_refptr<DecoderBuffer> buffer,
                              DecodeCB decode_cb) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  DecodeCB bound_decode_cb =
      base::BindPostTaskToCurrentDefault(std::move(decode_cb));
  if (state_ == State::kError || state_ == State::kUninitialized) {
    std::move(bound_decode_cb)
        .Run(state_ == State::kError
                 ? DecoderStatus::Codes::kPlatformDecodeFailure
                 : DecoderStatus::Codes::kNotInitialized);
    return;
  }
  pending_decodes_.emplace_back(std::move(buffer), std::move(bound_decode_cb));
  PumpInput();
}

void OhosVideoDecoder::Reset(base::OnceClosure closure) {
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

bool OhosVideoDecoder::NeedsBitstreamConversion() const {
  // AVCodecKit wants Annex B with in-band parameter sets; this makes the
  // demuxer convert AVCC and repeat SPS/PPS on key frames, which also
  // restores them after a flush clears the codec's copy.
  // VP9 packets and AV1 OBUs must not be passed through Annex B conversion.
  return config_.codec() == VideoCodec::kH264 ||
         config_.codec() == VideoCodec::kHEVC;
}

bool OhosVideoDecoder::CanReadWithoutStalling() const {
  // Surface mode uses a fixed native queue. Our in-flight limit is only an
  // upper bound: codec DPB requirements and the producer's queue capacity may
  // leave fewer free buffers. Do not promise a new frame during preroll.
  return !surface_enabled_;
}

int OhosVideoDecoder::GetMaxDecodeRequests() const {
  return kMaxDecodeRequests;
}

bool OhosVideoDecoder::IsPlatformDecoder() const {
  return true;
}

VideoDecoderType OhosVideoDecoder::GetDecoderType() const {
  // No enum value exists for AVCodecKit; adding one means changing the mojom
  // enum and UMA enums, which the renderer does not need for playback.
  return VideoDecoderType::kUnknown;
}

// static
void OhosVideoDecoder::OnCodecErrorThunk(OH_AVCodec* codec,
                                         int32_t error_code,
                                         void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE, base::BindOnce(&OhosVideoDecoder::OnCodecError, relay->decoder,
                                relay->generation.load(), error_code));
}

// static
void OhosVideoDecoder::OnStreamChangedThunk(OH_AVCodec* codec,
                                            OH_AVFormat* format,
                                            void* user_data) {
  RawOutputLayoutSnapshot snapshot;
  if (format) {
    auto read_int = [&](const char* key) -> std::optional<int32_t> {
      int32_t val = 0;
      return OH_AVFormat_GetIntValue(format, key, &val) ? std::optional(val)
                                                        : std::nullopt;
    };
    auto read_pos = [&](const char* key) -> std::optional<int32_t> {
      int32_t val = 0;
      return (OH_AVFormat_GetIntValue(format, key, &val) && val > 0)
                 ? std::optional(val)
                 : std::nullopt;
    };
    snapshot.width = read_pos(OH_MD_KEY_VIDEO_PIC_WIDTH);
    if (!snapshot.width) {
      snapshot.width = read_pos(OH_MD_KEY_WIDTH);
    }
    snapshot.height = read_pos(OH_MD_KEY_VIDEO_PIC_HEIGHT);
    if (!snapshot.height) {
      snapshot.height = read_pos(OH_MD_KEY_HEIGHT);
    }
    snapshot.stride = read_pos(OH_MD_KEY_VIDEO_STRIDE);
    snapshot.slice_height = read_pos(OH_MD_KEY_VIDEO_SLICE_HEIGHT);
    snapshot.crop_left = read_int(OH_MD_KEY_VIDEO_CROP_LEFT);
    snapshot.crop_top = read_int(OH_MD_KEY_VIDEO_CROP_TOP);
    snapshot.crop_right = read_int(OH_MD_KEY_VIDEO_CROP_RIGHT);
    snapshot.crop_bottom = read_int(OH_MD_KEY_VIDEO_CROP_BOTTOM);
    snapshot.range = read_int(OH_MD_KEY_RANGE_FLAG);
    snapshot.primaries = read_int(OH_MD_KEY_COLOR_PRIMARIES);
    snapshot.transfer = read_int(OH_MD_KEY_TRANSFER_CHARACTERISTICS);
    snapshot.matrix = read_int(OH_MD_KEY_MATRIX_COEFFICIENTS);
    snapshot.pixel_format = read_int(OH_MD_KEY_PIXEL_FORMAT);
  }
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE, base::BindOnce(&OhosVideoDecoder::OnStreamChanged,
                                relay->decoder, relay->generation.load(),
                                snapshot));
}

// static
void OhosVideoDecoder::OnNeedInputBufferThunk(OH_AVCodec* codec,
                                              uint32_t index,
                                              OH_AVBuffer* buffer,
                                              void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE,
      base::BindOnce(&OhosVideoDecoder::OnNeedInputBuffer, relay->decoder,
                     relay->generation.load(), CodecBuffer{index, buffer}));
}

// static
void OhosVideoDecoder::OnNewOutputBufferThunk(OH_AVCodec* codec,
                                              uint32_t index,
                                              OH_AVBuffer* buffer,
                                              void* user_data) {
  auto* relay = static_cast<CallbackRelay*>(user_data);
  relay->task_runner->PostTask(
      FROM_HERE,
      base::BindOnce(&OhosVideoDecoder::OnNewOutputBuffer, relay->decoder,
                     relay->generation.load(), CodecBuffer{index, buffer}));
}

void OhosVideoDecoder::OnCodecError(uint32_t generation, int32_t error_code) {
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
  MEDIA_LOG(ERROR, media_log_) << "AVCodecKit decoder error " << error_code;
  EnterErrorState("codec reported an error");
}

void OhosVideoDecoder::OnStreamChanged(uint32_t generation,
                                       RawOutputLayoutSnapshot snapshot) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  output_layout_.reset();
  if (frame_converter_) {
    gpu_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&OhosVideoFrameConverter::Reset,
                                  frame_converter_, generation_));
  }
  if (!UpdateOutputLayout(&snapshot)) {
    output_layout_.reset();
  }
}

void OhosVideoDecoder::OnNeedInputBuffer(uint32_t generation,
                                         CodecBuffer input) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  free_inputs_.push_back(input);
  PumpInput();
}

void OhosVideoDecoder::OnNewOutputBuffer(uint32_t generation,
                                         CodecBuffer output) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  EnsureOhosMediaThreadQoS();
  // A stale index belongs to a destroyed codec or was invalidated by a
  // flush; handing it back would be rejected, so it is simply forgotten.
  if (generation != generation_ || !codec_) {
    return;
  }

  OH_AVCodecBufferAttr attr = {};
  if (OH_AVBuffer_GetBufferAttr(output.buffer, &attr) != AV_ERR_OK) {
    OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
    EnterErrorState("output buffer has no attributes");
    return;
  }

  TRACE_EVENT1("media", "OhosVideoDecoder::OnNewOutputBuffer", "pts_us",
               attr.pts);
  const bool is_eos = (attr.flags & AVCODEC_BUFFER_FLAGS_EOS) != 0;
  if (is_eos && (surface_enabled_ || attr.size <= 0 ||
                 (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA))) {
    OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
    if (surface_enabled_) {
      surface_eos_ = true;
      MaybeCompleteSurfaceDrain();
    } else {
      OnDrainComplete();
    }
    return;
  }

  if (state_ == State::kError) {
    OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
    return;
  }

  if (surface_enabled_) {
    // Surface callbacks contain metadata, not mapped pixel data: size=0 is
    // valid. Codec-data-only output, if supplied, is not a picture.
    if (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA) {
      OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
      return;
    }
    RecordOutputTimestampAndUpdateFrameRate(attr.pts);
    if ((!output_layout_ && !UpdateOutputLayout()) ||
        surface_outputs_.size() >= 64) {
      OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
      EnterErrorState("invalid surface layout or excessive output queue");
      return;
    }
    const gfx::Rect visible_rect = ComputeVisibleRect(*output_layout_);
    gfx::ColorSpace color_space = output_layout_->color_space;
    if (!color_space.IsValid()) {
      color_space = gfx::ColorSpace::CreateREC709();
    }
    surface_outputs_.push_back(
        SurfaceOutput{output.index, base::Microseconds(attr.pts), visible_rect,
                      config_.aspect_ratio().GetNaturalSize(visible_rect),
                      color_space, config_.hdr_metadata(), attr.flags});
    RenderNextSurfaceOutput();
    return;
  }

  scoped_refptr<VideoFrame> frame;
  if (attr.size > 0 && !(attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA)) {
    RecordOutputTimestampAndUpdateFrameRate(attr.pts);
    frame = CopyOutput(output.buffer, attr);
  }
  OH_VideoDecoder_FreeOutputBuffer(codec_.get(), output.index);
  if (attr.size <= 0 || (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA)) {
    if (is_eos) {
      OnDrainComplete();
    }
    return;
  }
  if (!frame) {
    EnterErrorState("could not copy a decoded picture");
    return;
  }
  const auto weak_this = weak_factory_.GetWeakPtr();
  output_cb_.Run(std::move(frame));
  if (is_eos && weak_this && generation == generation_ &&
      state_ != State::kError) {
    OnDrainComplete();
  }
}

DecoderStatus OhosVideoDecoder::CreateCodec() {
  std::optional<std::string> name =
      GetOhosHardwareCodecName(config_.codec(), /*is_encoder=*/false);
  if (!name) {
    return DecoderStatus::Codes::kUnsupportedCodec;
  }
  codec_.reset(OH_VideoDecoder_CreateByName(name->c_str()));
  if (!codec_) {
    return {DecoderStatus::Codes::kFailedToCreateDecoder,
            "OH_VideoDecoder_CreateByName failed"};
  }

  AdvanceGeneration();
  relay_ = std::make_unique<CallbackRelay>(
      task_runner_, weak_factory_.GetWeakPtr(), generation_);
  OH_AVCodecCallback callbacks = {
      &OhosVideoDecoder::OnCodecErrorThunk,
      &OhosVideoDecoder::OnStreamChangedThunk,
      &OhosVideoDecoder::OnNeedInputBufferThunk,
      &OhosVideoDecoder::OnNewOutputBufferThunk,
  };
  if (OH_VideoDecoder_RegisterCallback(codec_.get(), callbacks, relay_.get()) !=
      AV_ERR_OK) {
    return {DecoderStatus::Codes::kFailedToCreateDecoder,
            "OH_VideoDecoder_RegisterCallback failed"};
  }

  ScopedOhosAVFormat format(OH_AVFormat_Create());
  if (!format) {
    return DecoderStatus::Codes::kOutOfMemory;
  }
  const gfx::Size& coded_size = config_.coded_size();
  OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_WIDTH, coded_size.width());
  OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_HEIGHT, coded_size.height());
  if (config_.codec() == VideoCodec::kVP9 ||
      config_.codec() == VideoCodec::kAV1) {
    const auto profile = VideoCodecProfileToOhosProfile(config_.profile());
    if (!profile ||
        !OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_PROFILE, *profile)) {
      return DecoderStatus::Codes::kUnsupportedConfig;
    }
  }
  // AVCodec's NV12 enum also describes its 10-bit P010 output (UV order).
  // The codec updates the native graphic format after parsing the stream.
  // Never infer output precision from this AV enum; validate the NativeBuffer.
  OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_PIXEL_FORMAT,
                          AV_PIXEL_FORMAT_NV12);
  if (estimated_fps_ && *estimated_fps_ >= 1.0 && *estimated_fps_ <= 240.0) {
    OH_AVFormat_SetDoubleValue(format.get(), OH_MD_KEY_FRAME_RATE,
                               *estimated_fps_);
    last_reported_fps_ = *estimated_fps_;
  }
  SetOhosColorimetry(format.get(), config_.color_space_info());
  if (low_delay_ && config_.profile() == H264PROFILE_BASELINE &&
      SupportsOhosHardwareLowLatency(config_.codec())) {
    OH_AVFormat_SetIntValue(format.get(), OH_MD_KEY_VIDEO_ENABLE_LOW_LATENCY,
                            1);
  }

  OH_AVErrCode result = OH_VideoDecoder_Configure(codec_.get(), format.get());
  if (result != AV_ERR_OK) {
    return {DecoderStatus::Codes::kUnsupportedConfig,
            "OH_VideoDecoder_Configure failed: " +
                base::NumberToString(static_cast<int>(result))};
  }
  if (surface_enabled_) {
    surface_overlay_sdr_pristine_ =
        !config_.color_space_info().ToGfxColorSpace().IsHDR() &&
        config_.hdr_metadata().IsEmpty();
    surface_ = OhosVideoSurface::Create(
        task_runner_, coded_size,
        base::BindPostTask(
            task_runner_,
            base::BindRepeating(&OhosVideoDecoder::OnSurfaceFrameAvailable,
                                weak_factory_.GetWeakPtr(), generation_)),
        /*release_on_worker=*/static_cast<bool>(browser_sii_));
    if (!surface_ || OH_VideoDecoder_SetSurface(
                         codec_.get(), surface_->window()) != AV_ERR_OK) {
      return {DecoderStatus::Codes::kFailedToCreateDecoder,
              "consumer surface/SetSurface failed"};
    }
  }
  if (cdm_context_) {
    // Must come before Prepare(). Software crypto only, so frames stay in
    // ordinary buffers and the zero-copy path is unchanged; a secure video
    // path would render past the GPU.
    result = OH_VideoDecoder_SetDecryptionConfig(
        codec_.get(), cdm_context_->GetOhosMediaKeySession(),
        /*secureVideoPath=*/false);
    if (result != AV_ERR_OK) {
      return {DecoderStatus::Codes::kFailedToCreateDecoder,
              "OH_VideoDecoder_SetDecryptionConfig failed: " +
                  base::NumberToString(static_cast<int>(result))};
    }
  }
  if (OH_VideoDecoder_Prepare(codec_.get()) != AV_ERR_OK ||
      OH_VideoDecoder_Start(codec_.get()) != AV_ERR_OK) {
    return {DecoderStatus::Codes::kFailedToCreateDecoder,
            "OH_VideoDecoder_Prepare/Start failed"};
  }
  if (surface_enabled_ && browser_sii_) {
    surface_visibility_observer_ =
        std::make_unique<SurfaceVisibilityObserver>(base::BindRepeating(
            &OhosVideoDecoder::OnSurfacePresentationVisibilityChanged,
            weak_factory_.GetWeakPtr(), generation_));
  }
  VLOG(1) << "OHOS video decoder: selected hardware " << *name
          << " profile=" << GetProfileName(config_.profile())
          << " output=" << (surface_enabled_ ? "surface" : "buffer")
          << (cdm_context_ ? ", decrypting" : "");
  return DecoderStatus::Codes::kOk;
}

void OhosVideoDecoder::AdvanceGeneration() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // Every epoch change must reach the converter before that epoch's frames.
  // CreateCodec() advances independently of DestroyCodec(), including on the
  // first initialization and after seek/EOS. Updating only on destruction
  // leaves the cache one epoch behind and rejects every first Surface frame.
  ++generation_;
  if (!frame_converter_) {
    return;
  }
  gpu_task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&OhosVideoFrameConverter::Reset,
                               frame_converter_, generation_));
}

void OhosVideoDecoder::DestroyCodec() {
  // Invalidate before destroying so that callbacks already posted by this
  // codec are ignored even if a new codec reuses their indices.
  AdvanceGeneration();
  surface_visibility_observer_.reset();
  surface_resume_.Stop();
  surface_resume_pending_ = false;
  surface_timeout_.Stop();
  surface_poll_.Stop();
  free_inputs_.clear();
  surface_outputs_.clear();
  rendered_output_.reset();
  surface_frames_in_flight_ = 0;
  browser_metadata_ready_.clear();
  browser_metadata_ordinal_ = 0;
  browser_metadata_output_ordinal_ = 0;
  surface_frame_limit_ = 0;
  surface_background_.reset();
  surface_queue_size_ = 0;
  pending_conversions_ = 0;
  surface_eos_ = false;
  if (surface_) {
    surface_->Retire();
  }
  codec_.reset();
  relay_.reset();
  surface_.reset();
  output_layout_.reset();
  last_reported_fps_.reset();
  last_output_pts_us_.reset();
  recent_frame_intervals_us_.clear();
}

void OhosVideoDecoder::RecordOutputTimestampAndUpdateFrameRate(int64_t pts_us) {
  if (!codec_) {
    return;
  }
  if (last_output_pts_us_) {
    const int64_t delta_us = pts_us - *last_output_pts_us_;
    // Accept normal frame intervals (1 fps .. 250 fps); ignore seeks/jumps.
    if (delta_us >= 4000 && delta_us <= 1000000) {
      constexpr size_t kWindowSize = 7;
      recent_frame_intervals_us_.push_back(delta_us);
      if (recent_frame_intervals_us_.size() > kWindowSize) {
        recent_frame_intervals_us_.pop_front();
      }
      if (recent_frame_intervals_us_.size() >= 3) {
        std::vector<int64_t> sorted(recent_frame_intervals_us_.begin(),
                                    recent_frame_intervals_us_.end());
        std::sort(sorted.begin(), sorted.end());
        const int64_t median_us = sorted[sorted.size() / 2];
        const double fps =
            std::clamp(1000000.0 / static_cast<double>(median_us), 1.0, 240.0);
        if (!last_reported_fps_ || std::abs(fps - *last_reported_fps_) >= 1.0) {
          ScopedOhosAVFormat param(OH_AVFormat_Create());
          if (param) {
            OH_AVFormat_SetDoubleValue(param.get(), OH_MD_KEY_FRAME_RATE, fps);
            if (OH_VideoDecoder_SetParameter(codec_.get(), param.get()) ==
                AV_ERR_OK) {
              last_reported_fps_ = fps;
              estimated_fps_ = fps;
            }
          }
        }
      }
    } else if (delta_us < 0 || delta_us > 1000000) {
      recent_frame_intervals_us_.clear();
    }
  }
  last_output_pts_us_ = pts_us;
}

bool OhosVideoDecoder::FlushAndRestartCodec() {
  if (!codec_) {
    return false;
  }
  if (surface_enabled_) {
    // A fresh consumer queue prevents late pre-seek frames from being paired
    // with new timestamps. Outstanding GPU frames keep the old queue alive.
    DestroyCodec();
    return CreateCodec().is_ok();
  }
  // No callback fires between Flush() and Start(), so bumping the generation
  // in between cleanly separates pre-flush callbacks from post-flush ones.
  if (OH_VideoDecoder_Flush(codec_.get()) != AV_ERR_OK) {
    return false;
  }
  AdvanceGeneration();
  relay_->generation.store(generation_);
  free_inputs_.clear();
  last_output_pts_us_.reset();
  recent_frame_intervals_us_.clear();
  return OH_VideoDecoder_Start(codec_.get()) == AV_ERR_OK;
}

void OhosVideoDecoder::PumpInput() {
  constexpr size_t kMaxQueuedSurfaceOutputs = 8;
  constexpr size_t kMaxBackgroundQueuedSurfaceOutputs = 4;
  while (state_ == State::kDecoding && !pending_decodes_.empty() &&
         !free_inputs_.empty()) {
    if (surface_enabled_) {
      const bool background = browser_sii_ && !ui::IsOhosApplicationVisible();
      if (surface_outputs_.size() >=
          (background ? kMaxBackgroundQueuedSurfaceOutputs
                      : kMaxQueuedSurfaceOutputs)) {
        return;
      }
    }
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
    std::move(pending.decode_cb).Run(DecoderStatus::Codes::kOk);
  }
}

OhosVideoDecoder::QueueResult OhosVideoDecoder::QueueInput(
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
          << "Input of " << buffer.size()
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
      MEDIA_LOG(ERROR, media_log_) << "Unsupported video encryption layout";
      return QueueResult::kError;
    }
  }
  if (OH_AVBuffer_SetBufferAttr(input.buffer, &attr) != AV_ERR_OK) {
    return QueueResult::kError;
  }
  const OH_AVErrCode status =
      OH_VideoDecoder_PushInputBuffer(codec_.get(), input.index);
  if (status == AV_ERR_DRM_DECRYPT_FAILED && cdm_context_) {
    return QueueResult::kNoKey;
  }
  return status == AV_ERR_OK ? QueueResult::kOk : QueueResult::kError;
}

void OhosVideoDecoder::OnCdmEvent(CdmContext::Event event) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (event != CdmContext::Event::kHasAdditionalUsableKey ||
      !waiting_for_key_) {
    return;
  }
  waiting_for_key_ = false;
  PumpInput();
}

bool OhosVideoDecoder::UpdateOutputLayout(
    const RawOutputLayoutSnapshot* snapshot) {
  ScopedOhosAVFormat format;
  auto need_desc = [&]() -> OH_AVFormat* {
    if (!format && codec_) {
      format.reset(OH_VideoDecoder_GetOutputDescription(codec_.get()));
    }
    return format.get();
  };
  if (!snapshot && !need_desc()) {
    return false;
  }
  auto read_pos = [&](const std::optional<int32_t>& snap_val, const char* key,
                      int32_t fallback) -> int32_t {
    if (snap_val && *snap_val > 0) {
      return *snap_val;
    }
    return ReadIntOr(need_desc(), key, fallback);
  };
  // The picture keys exclude alignment padding; WIDTH/HEIGHT may include it
  // on some decoders, so they are only the fallback.
  int32_t width = (snapshot && snapshot->width && *snapshot->width > 0)
                      ? *snapshot->width
                      : ReadIntOr(need_desc(), OH_MD_KEY_VIDEO_PIC_WIDTH,
                                  ReadIntOr(need_desc(), OH_MD_KEY_WIDTH,
                                            config_.coded_size().width()));
  int32_t height = (snapshot && snapshot->height && *snapshot->height > 0)
                       ? *snapshot->height
                       : ReadIntOr(need_desc(), OH_MD_KEY_VIDEO_PIC_HEIGHT,
                                   ReadIntOr(need_desc(), OH_MD_KEY_HEIGHT,
                                             config_.coded_size().height()));
  const int32_t stride =
      read_pos(snapshot ? snapshot->stride : std::nullopt,
               OH_MD_KEY_VIDEO_STRIDE, width);
  const int32_t slice_height =
      read_pos(snapshot ? snapshot->slice_height : std::nullopt,
               OH_MD_KEY_VIDEO_SLICE_HEIGHT, height);
  if (width <= 0 || height <= 0 ||
      (!surface_enabled_ && (stride < width || slice_height < height))) {
    if (!snapshot) {
      MEDIA_LOG(ERROR, media_log_)
          << "Unusable decoder output layout " << width << "x" << height
          << " stride " << stride << " slice height " << slice_height;
    }
    return false;
  }
  auto read_or_missing = [&](const std::optional<int32_t>& snap_val,
                             const char* key) -> int32_t {
    if (snap_val) {
      return *snap_val;
    }
    return ReadIntOrMissing(need_desc(), key);
  };
  const int32_t crop_left = read_or_missing(
      snapshot ? snapshot->crop_left : std::nullopt, OH_MD_KEY_VIDEO_CROP_LEFT);
  const int32_t crop_top = read_or_missing(
      snapshot ? snapshot->crop_top : std::nullopt, OH_MD_KEY_VIDEO_CROP_TOP);
  const int32_t crop_right =
      read_or_missing(snapshot ? snapshot->crop_right : std::nullopt,
                      OH_MD_KEY_VIDEO_CROP_RIGHT);
  const int32_t crop_bottom =
      read_or_missing(snapshot ? snapshot->crop_bottom : std::nullopt,
                      OH_MD_KEY_VIDEO_CROP_BOTTOM);
  gfx::Rect crop_rect;
  if (crop_left >= 0 && crop_top >= 0 && crop_right >= crop_left &&
      crop_bottom >= crop_top && crop_right < width && crop_bottom < height) {
    crop_rect = gfx::Rect(crop_left, crop_top, crop_right - crop_left + 1,
                          crop_bottom - crop_top + 1);
  }

  const int32_t raw_range = read_or_missing(
      snapshot ? snapshot->range : std::nullopt, OH_MD_KEY_RANGE_FLAG);
  const int32_t raw_primaries =
      read_or_missing(snapshot ? snapshot->primaries : std::nullopt,
                      OH_MD_KEY_COLOR_PRIMARIES);
  const int32_t raw_transfer =
      read_or_missing(snapshot ? snapshot->transfer : std::nullopt,
                      OH_MD_KEY_TRANSFER_CHARACTERISTICS);
  const int32_t raw_matrix =
      read_or_missing(snapshot ? snapshot->matrix : std::nullopt,
                      OH_MD_KEY_MATRIX_COEFFICIENTS);

  const VideoColorSpace& container_cs = config_.color_space_info();
  auto merged_primaries = container_cs.primaries();
  if (raw_primaries >= 0) {
    const auto p = VideoColorSpace::GetPrimaryID(raw_primaries);
    if (p != VideoColorSpace::PrimaryID::INVALID &&
        p != VideoColorSpace::PrimaryID::UNSPECIFIED) {
      merged_primaries = p;
    }
  }
  auto merged_transfer = container_cs.transfer();
  if (raw_transfer >= 0) {
    const auto t = VideoColorSpace::GetTransferID(raw_transfer);
    if (t != VideoColorSpace::TransferID::INVALID &&
        t != VideoColorSpace::TransferID::UNSPECIFIED) {
      merged_transfer = t;
    }
  }
  auto merged_matrix = container_cs.matrix();
  if (raw_matrix >= 0) {
    const auto m = VideoColorSpace::GetMatrixID(raw_matrix);
    if (m != VideoColorSpace::MatrixID::INVALID &&
        m != VideoColorSpace::MatrixID::UNSPECIFIED) {
      merged_matrix = m;
    }
  }
  const auto merged_range =
      raw_range == 0
          ? gfx::ColorSpace::RangeID::LIMITED
          : (raw_range == 1 ? gfx::ColorSpace::RangeID::FULL
                            : container_cs.range());
  const VideoColorSpace merged_video_cs(merged_primaries, merged_transfer,
                                        merged_matrix, merged_range);
  gfx::ColorSpace color_space = merged_video_cs.ToGfxColorSpace();
  if (!color_space.IsValid()) {
    color_space = merged_video_cs.GuessGfxColorSpace();
  }
  output_layout_ =
      OutputLayout{width, height, stride, slice_height, crop_rect, color_space};
  VLOG(1) << "OHOS video decoder output: " << GetProfileName(config_.profile())
          << ", size " << width << "x" << height
          << ", crop=" << crop_rect.ToString() << ", range=" << raw_range
          << ", primaries=" << raw_primaries << ", transfer=" << raw_transfer
          << ", matrix=" << raw_matrix
          << "; color space " << output_layout_->color_space.ToString();
  return true;
}

gfx::Rect OhosVideoDecoder::ComputeVisibleRect(
    const OutputLayout& layout) const {
  const gfx::Size picture_size(layout.width, layout.height);
  const gfx::Rect picture_bounds(picture_size);
  if (!layout.crop_rect.IsEmpty() &&
      picture_bounds.Contains(layout.crop_rect)) {
    return layout.crop_rect;
  }
  if (!config_.visible_rect().IsEmpty() &&
      picture_bounds.Contains(config_.visible_rect()) &&
      (picture_size == config_.coded_size() ||
       picture_size == config_.visible_rect().size())) {
    return config_.visible_rect();
  }
  return picture_bounds;
}

scoped_refptr<VideoFrame> OhosVideoDecoder::CopyOutput(
    OH_AVBuffer* buffer,
    const OH_AVCodecBufferAttr& attr) {
  TRACE_EVENT0("media", "OhosVideoDecoder::CopyOutput");
  if (!output_layout_ && !UpdateOutputLayout()) {
    return nullptr;
  }
  const OutputLayout& layout = *output_layout_;

  // AV_PIXEL_FORMAT_NV12 alone does not distinguish NV12 from P010. Buffer
  // mode also needs the actual native allocation, even with zero-copy off.
  VideoPixelFormat pixel_format = PIXEL_FORMAT_NV12;
  OH_NativeBuffer* native_buffer = OH_AVBuffer_GetNativeBuffer(buffer);
  if (native_buffer) {
    OH_NativeBuffer_Config native_config = {};
    OH_NativeBuffer_GetConfig(native_buffer, &native_config);
    OH_NativeBuffer_Unreference(native_buffer);
    if (native_config.format == NATIVEBUFFER_PIXEL_FMT_YCBCR_P010) {
      pixel_format = PIXEL_FORMAT_P010LE;
    } else if (native_config.format != NATIVEBUFFER_PIXEL_FMT_YCBCR_420_SP) {
      LOG(ERROR) << "OHOS video decoder: unsupported buffer format "
                 << native_config.format;
      return nullptr;
    }
    if (native_config.stride != layout.stride) {
      LOG(ERROR) << "OHOS video decoder: native/output stride mismatch";
      return nullptr;
    }
  } else if (RequiresP010(config_.profile()) ||
             config_.codec() == VideoCodec::kAV1) {
    LOG(ERROR) << "OHOS video decoder: cannot verify buffer output bit depth";
    return nullptr;
  }
  if (RequiresP010(config_.profile()) && pixel_format != PIXEL_FORMAT_P010LE) {
    LOG(ERROR) << "OHOS video decoder: high bit depth profile requires P010";
    return nullptr;
  }

  // Validate source row widths before libyuv (whose strides are int).
  const int bytes_per_sample = pixel_format == PIXEL_FORMAT_P010LE ? 2 : 1;
  base::CheckedNumeric<int> y_row_bytes = layout.width;
  y_row_bytes *= bytes_per_sample;
  base::CheckedNumeric<int> uv_row_bytes = layout.width / 2 + layout.width % 2;
  uv_row_bytes *= 2 * bytes_per_sample;
  if (!y_row_bytes.IsValid() || !uv_row_bytes.IsValid() ||
      layout.stride < y_row_bytes.ValueOrDie() ||
      layout.stride < uv_row_bytes.ValueOrDie() ||
      layout.width == std::numeric_limits<int>::max() ||
      layout.height == std::numeric_limits<int>::max()) {
    return nullptr;
  }

  uint8_t* address = OH_AVBuffer_GetAddr(buffer);
  const int32_t capacity = OH_AVBuffer_GetCapacity(buffer);
  base::CheckedNumeric<size_t> data_end = attr.offset;
  data_end += attr.size;
  if (!address || capacity <= 0 || attr.offset < 0 || !data_end.IsValid() ||
      data_end.ValueOrDie() > static_cast<size_t>(capacity)) {
    return nullptr;
  }
  // SAFETY: AVCodecKit guarantees `capacity` bytes at `address` until the
  // output index is freed, which happens after this copy.
  auto data = UNSAFE_BUFFERS(base::span(address, static_cast<size_t>(capacity)))
                  .subspan(static_cast<size_t>(attr.offset),
                           static_cast<size_t>(attr.size));

  const size_t stride = static_cast<size_t>(layout.stride);
  const size_t uv_rows = static_cast<size_t>((layout.height + 1) / 2);
  base::CheckedNumeric<size_t> uv_offset = stride;
  uv_offset *= static_cast<size_t>(layout.slice_height);
  base::CheckedNumeric<size_t> required = stride;
  required *= uv_rows - 1;
  required += uv_row_bytes.ValueOrDie();
  required += uv_offset;
  if (!required.IsValid() || required.ValueOrDie() > data.size()) {
    MEDIA_LOG(ERROR, media_log_) << "Decoded picture of " << data.size()
                                 << " bytes is smaller than its layout needs";
    return nullptr;
  }

  const bool is_p010 = pixel_format == PIXEL_FORMAT_P010LE;
  if (is_p010 &&
      (layout.stride % sizeof(uint16_t) != 0 ||
       reinterpret_cast<uintptr_t>(data.data()) % alignof(uint16_t) != 0)) {
    MEDIA_LOG(ERROR, media_log_) << "Unaligned P010 decoder buffer";
    return nullptr;
  }

  const gfx::Rect visible_rect = ComputeVisibleRect(layout);
  // CPU P010 is not supported by VideoResourceUpdater's software-frame
  // upload path. Convert to planar, low-bit-aligned I010 while copying the
  // decoder output. This preserves all ten bits and the original PQ/HLG
  // metadata, unlike reducing the frame to NV12 or RGB8.
  const VideoPixelFormat frame_format =
      is_p010 ? PIXEL_FORMAT_YUV420P10 : pixel_format;
  // Both output formats have 2x2 chroma subsampling.
  const gfx::Size coded_size((layout.width + 1) & ~1, (layout.height + 1) & ~1);
  const gfx::Size natural_size =
      config_.aspect_ratio().GetNaturalSize(visible_rect);
  const auto timestamp = base::Microseconds(attr.pts);
  std::unique_ptr<base::MappedReadOnlyRegion> shared_memory;
  scoped_refptr<VideoFrame> frame;
  if (!gpu_task_runner_) {
    // Browser-hosted decoding sends CPU frames across Mojo. Write the final
    // planes directly into the IPC backing rather than allocating a heap frame
    // that VideoFrameDataPtr::CreateRegion must copy again. Each frame owns its
    // region; it is never recycled while a remote reader may still retain it.
    shared_memory = std::make_unique<base::MappedReadOnlyRegion>(
        base::ReadOnlySharedMemoryRegion::Create(
            VideoFrame::AllocationSize(frame_format, coded_size)));
    if (!shared_memory->IsValid()) {
      return nullptr;
    }
    frame = VideoFrame::WrapExternalData(
        frame_format, coded_size, visible_rect, natural_size,
        shared_memory->mapping.GetMemoryAsSpan<uint8_t>(), timestamp);
  } else {
    frame = VideoFrame::CreateFrame(frame_format, coded_size, visible_rect,
                                    natural_size, timestamp);
  }
  if (!frame) {
    return nullptr;
  }

  const auto uv_plane = data.subspan(uv_offset.ValueOrDie());
  if (is_p010) {
    if (libyuv::P010ToI010(
            reinterpret_cast<const uint16_t*>(data.data()), layout.stride / 2,
            reinterpret_cast<const uint16_t*>(uv_plane.data()),
            layout.stride / 2,
            reinterpret_cast<uint16_t*>(frame->writable_data(VideoFrame::kY)),
            frame->stride(VideoFrame::kY) / 2,
            reinterpret_cast<uint16_t*>(frame->writable_data(VideoFrame::kU)),
            frame->stride(VideoFrame::kU) / 2,
            reinterpret_cast<uint16_t*>(frame->writable_data(VideoFrame::kV)),
            frame->stride(VideoFrame::kV) / 2, layout.width, layout.height)) {
      return nullptr;
    }
    const int y_stride_samples = frame->stride(VideoFrame::kY) / 2;
    auto* y_dst =
        reinterpret_cast<uint16_t*>(frame->writable_data(VideoFrame::kY));
    if (layout.width & 1) {
      for (int row = 0; row < layout.height; ++row) {
        UNSAFE_TODO(y_dst[row * y_stride_samples + layout.width]) =
            UNSAFE_TODO(y_dst[row * y_stride_samples + layout.width - 1]);
      }
    }
    if (layout.height & 1) {
      UNSAFE_TODO(memcpy(
          y_dst + layout.height * y_stride_samples,
          y_dst + (layout.height - 1) * y_stride_samples,
          static_cast<size_t>(coded_size.width()) * sizeof(uint16_t)));
    }
  } else {
    uint8_t* y_dst = frame->writable_data(VideoFrame::Plane::kY);
    const int y_dst_stride =
        static_cast<int>(frame->stride(VideoFrame::Plane::kY));
    libyuv::CopyPlane(data.data(), layout.stride, y_dst, y_dst_stride,
                      y_row_bytes.ValueOrDie(), layout.height);
    if (layout.width & 1) {
      for (int row = 0; row < layout.height; ++row) {
        UNSAFE_TODO(y_dst[row * y_dst_stride + layout.width]) =
            UNSAFE_TODO(y_dst[row * y_dst_stride + layout.width - 1]);
      }
    }
    if (layout.height & 1) {
      UNSAFE_TODO(memcpy(
          y_dst + layout.height * y_dst_stride,
          y_dst + (layout.height - 1) * y_dst_stride,
          static_cast<size_t>(coded_size.width())));
    }
    libyuv::CopyPlane(uv_plane.data(), layout.stride,
                     frame->writable_data(VideoFrame::Plane::kUV),
                     static_cast<int>(frame->stride(VideoFrame::Plane::kUV)),
                     uv_row_bytes.ValueOrDie(), static_cast<int>(uv_rows));
  }

  if (shared_memory) {
    // Publish the read-only backing only after the last write; writable_data()
    // intentionally rejects STORAGE_SHMEM. The destruction observer keeps the
    // original writable mapping alive for the local frame's whole lifetime.
    frame->BackWithSharedMemory(&shared_memory->region);
    frame->AddDestructionObserver(base::BindOnce(
        [](std::unique_ptr<base::MappedReadOnlyRegion>) {},
        std::move(shared_memory)));
  }

  const gfx::ColorSpace& color_space = layout.color_space;
  if (color_space.IsValid()) {
    frame->set_color_space(color_space);
  }
  if (color_space.IsHDR()) {
    frame->set_hdr_metadata(config_.hdr_metadata());
  }
  if (!buffer_frame_logged_) {
    buffer_frame_logged_ = true;
    VLOG(1) << "OHOS video decoder: first buffer frame format="
            << VideoPixelFormatToString(frame_format)
            << " color_space=" << color_space.ToString();
  }
  // MojoVideoDecoderService DCHECKs this for every frame it ships.
  frame->metadata().power_efficient = true;
  return frame;
}

void OhosVideoDecoder::RenderNextSurfaceOutput() {
  if (!surface_ || rendered_output_ || surface_outputs_.empty() ||
      state_ == State::kError) {
    return;
  }
  if (!surface_frame_limit_) {
    // Query after codec startup: the producer can configure the queue during
    // Prepare/Start. Keep one slot free for its next render. NativeImage
    // releases on the phone use an independent sequence so RenderOutputBuffer
    // can wait for a return without preventing it. Also reserve producer room
    // when the platform exposes a smaller queue.
    surface_queue_size_ = surface_->GetBufferQueueSize();
    if (surface_queue_size_ == 1) {
      EnterErrorState("surface queue cannot retain a frame and render the next");
      return;
    }
    // If the optional capacity query fails, reserve one of the platform's
    // three default slots rather than assuming the old four-frame capacity.
    size_t max_acquired = kMaxSurfaceFramesInFlight;
    surface_frame_limit_ =
        surface_queue_size_ > 1
            ? std::min(max_acquired,
                       static_cast<size_t>(surface_queue_size_ - 1))
            : 2;
    VLOG(1) << "OHOS video surface queue: capacity=" << surface_queue_size_
            << " max_acquired=" << surface_frame_limit_;
  }
  const bool background = browser_sii_ && !ui::IsOhosApplicationVisible();
  if (background) {
    surface_resume_pending_ = true;
    surface_resume_.Stop();
  } else if (surface_resume_pending_) {
    // Application visibility precedes AVCodec service restoration. On the
    // phone, a successful RenderOutputBuffer in that gap was lost while the
    // service was still suspending/restoring its output buffers. Give that
    // asynchronous transition one bounded grace period before submitting any
    // queued output (including submissions triggered by buffer releases).
    // This does not extend an outstanding frame's ten-second deadline.
    if (!surface_resume_.IsRunning()) {
      surface_resume_.Start(
          FROM_HERE, base::Milliseconds(250),
          base::BindOnce(&OhosVideoDecoder::OnSurfacePresentationResumed,
                         weak_factory_.GetWeakPtr(), generation_));
    }
    return;
  }
  // A hidden phone's native producer can return success without a consumer
  // buffer, even with only two acquired frames. Keep codec outputs queued
  // until presentation resumes. Foreground keeps the four-frame budget;
  // the visibility observer explicitly restarts submission so retained
  // consumer frames cannot leave the queue waiting for another release.
  const size_t active_limit = background ? 0 : surface_frame_limit_;
  if (!surface_background_ || *surface_background_ != background) {
    surface_background_ = background;
    VLOG(1) << "OHOS video surface queue policy: background=" << background
            << " limit=" << active_limit
            << " acquired=" << surface_frames_in_flight_;
  }
  if (surface_frames_in_flight_ >= active_limit) {
    TRACE_EVENT2("media", "OhosVideoDecoder::SurfaceBackpressure", "in_flight",
                 surface_frames_in_flight_, "queued_output",
                 surface_outputs_.size());
    return;
  }
  TRACE_EVENT("media", "OhosVideoDecoder::SubmitSurfaceOutput", "in_flight",
              surface_frames_in_flight_, "queued_output",
              surface_outputs_.size(), "background", background);
  rendered_output_ = std::move(surface_outputs_.front());
  surface_outputs_.pop_front();
  PumpInput();
  const auto render_started = base::TimeTicks::Now();
  const auto render_result = OH_VideoDecoder_RenderOutputBuffer(
      codec_.get(), rendered_output_->index);
  const auto render_elapsed = base::TimeTicks::Now() - render_started;
  if (render_elapsed >= base::Milliseconds(50)) {
    LOG(WARNING) << "OHOS video surface render delayed: elapsed_ms="
                 << render_elapsed.InMilliseconds()
                 << " result=" << static_cast<int>(render_result)
                 << " in_flight=" << surface_frames_in_flight_
                 << " queued_output=" << surface_outputs_.size()
                 << " queue_capacity=" << surface_->GetBufferQueueSize();
  }
  if (render_result != AV_ERR_OK) {
    EnterErrorState("RenderOutputBuffer failed");
    return;
  }
  surface_wait_started_ = base::TimeTicks::Now();
  surface_timeout_.Start(
      FROM_HERE, base::Seconds(10),
      base::BindOnce(&OhosVideoDecoder::OnSurfaceFrameArrivalTimeout,
                     weak_factory_.GetWeakPtr(), generation_));
  // NativeImage availability callbacks can be coalesced or delayed across
  // background transitions. Probe the actual consumer queue while an output
  // is pending; normal callbacks cancel this before it fires. Polling never
  // restarts the ten-second failure deadline.
  surface_poll_.Start(
      FROM_HERE, base::Milliseconds(100),
      base::BindRepeating(&OhosVideoDecoder::OnSurfaceFramePoll,
                         weak_factory_.GetWeakPtr(), generation_));
}

void OhosVideoDecoder::OnSurfacePresentationVisibilityChanged(
    uint32_t generation, bool visible) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_)
    return;
  if (!visible) {
    surface_resume_pending_ = true;
    surface_resume_.Stop();
    return;
  }
  RenderNextSurfaceOutput();
}

void OhosVideoDecoder::OnSurfacePresentationResumed(uint32_t generation) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_ || !ui::IsOhosApplicationVisible()) {
    return;
  }
  surface_resume_pending_ = false;
  VLOG(1) << "OHOS video surface queue resume: acquired="
          << surface_frames_in_flight_
          << " queued_output=" << surface_outputs_.size()
          << " waiting_surface=" << rendered_output_.has_value();
  auto weak_this = weak_factory_.GetWeakPtr();
  RenderNextSurfaceOutput();
  if (weak_this && generation == generation_) {
    PumpInput();
  }
}

void OhosVideoDecoder::OnSurfaceFrameAvailable(uint32_t generation) {
  TryProcessSurfaceFrame(generation);
}

void OhosVideoDecoder::OnSurfaceFramePoll(uint32_t generation) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const auto wait = base::TimeTicks::Now() - surface_wait_started_;
  if (TryProcessSurfaceFrame(generation)) {
    LOG(WARNING) << "OHOS video acquired queued surface buffer before notification"
                 << " wait_ms=" << wait.InMilliseconds();
  }
}

void OhosVideoDecoder::OnSurfaceFrameArrivalTimeout(uint32_t generation) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_ || !surface_ || !rendered_output_ ||
      state_ == State::kError) {
    return;
  }
  // Before declaring decode failure, check whether only the native
  // notification was lost. Do not extend the original deadline when the
  // consumer queue is genuinely empty.
  const auto wait = base::TimeTicks::Now() - surface_wait_started_;
  const auto weak_this = weak_factory_.GetWeakPtr();
  if (TryProcessSurfaceFrame(generation)) {
    LOG(WARNING) << "OHOS video acquired queued surface buffer at deadline"
                 << " wait_ms=" << wait.InMilliseconds();
    return;
  }
  if (weak_this && generation == generation_ && state_ != State::kError) {
    EnterErrorState(
        "surface frame arrival timed out (native consumer queue empty)");
  }
}

bool OhosVideoDecoder::TryProcessSurfaceFrame(uint32_t generation) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_ || !surface_ || !rendered_output_) {
    return false;
  }
  TRACE_EVENT2("media", "OhosVideoDecoder::AcquireSurfaceFrame", "pts_us",
               rendered_output_->timestamp.InMicroseconds(), "in_flight",
               surface_frames_in_flight_);
  OHNativeWindowBuffer* buffer = nullptr;
  base::ScopedFD acquire_fence;
  base::OnceClosure release;
  auto released = base::BindPostTask(
      task_runner_, base::BindOnce(&OhosVideoDecoder::OnSurfaceFrameReleased,
                                   weak_factory_.GetWeakPtr(), generation));
  const auto acquired = surface_->Acquire(
      &buffer, &acquire_fence, &release, std::move(released));
  if (acquired == OhosVideoSurface::AcquireResult::kEmpty) {
    // Availability is a notification, not a reservation. A delayed callback
    // may follow a timeout-side acquire. The outstanding render keeps its
    // bounded deadline while an empty queue is retried by its next callback.
    TRACE_EVENT_INSTANT("media", "OhosVideoSurfaceEmptyNotification");
    return false;
  }
  if (acquired != OhosVideoSurface::AcquireResult::kAcquired) {
    EnterErrorState("could not acquire surface buffer");
    return false;
  }
  surface_timeout_.Stop();
  surface_poll_.Stop();
  SurfaceOutput output = std::move(*rendered_output_);
  rendered_output_.reset();
  ++surface_frames_in_flight_;
  // Surface release owns the completion callback. Its worker posts the
  // in-flight decrement only after returning the buffer to the native queue.
  // The lease also runs if conversion is cancelled before GPU import.
  auto pixmap = ui::CreateOhosVideoNativePixmap(
      buffer, &output.color_space, std::move(release));
  if (!pixmap) {
    EnterErrorState("unsupported decoder NativeBuffer");
    return false;
  }
  const gfx::Rect buffer_bounds(pixmap->GetBufferSize());
  if (!buffer_bounds.Contains(output.visible_rect)) {
    output.visible_rect.Intersect(buffer_bounds);
    if (output.visible_rect.IsEmpty()) {
      EnterErrorState("surface visible rect outside native allocation");
      return false;
    }
    output.natural_size =
        config_.aspect_ratio().GetNaturalSize(output.visible_rect);
  }
  auto native_format = pixmap->GetSharedImageFormat();
  native_format.ClearPrefersExternalSampler();
  if (RequiresP010(config_.profile()) &&
      native_format != viz::MultiPlaneFormat::kP010) {
    LOG(ERROR) << "OHOS video zero-copy: " << GetProfileName(config_.profile())
               << " requires P010 but received " << native_format.ToString();
    EnterErrorState("decoder did not preserve high bit depth output precision");
    return false;
  }
  ++pending_conversions_;
  gfx::GpuFenceHandle fence;
  fence.Adopt(std::move(acquire_fence));
  if (browser_sii_) {
    ConvertBrowserFrame(generation, std::move(pixmap), std::move(fence),
                        std::move(output));
    RenderNextSurfaceOutput();
    return true;
  }
  gpu_task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(
          &OhosVideoFrameConverter::Convert, frame_converter_,
          generation, std::move(pixmap), std::move(fence), output.visible_rect,
          output.natural_size, output.color_space, output.hdr_metadata,
          output.timestamp,
          base::BindPostTask(
              task_runner_,
              base::BindOnce(&OhosVideoDecoder::OnSurfaceFrameConverted,
                             weak_factory_.GetWeakPtr(), generation))));
  RenderNextSurfaceOutput();
  return true;
}

void OhosVideoDecoder::ConvertBrowserFrame(
    uint32_t generation,
    scoped_refptr<gfx::NativePixmap> pixmap,
    gfx::GpuFenceHandle fence,
    SurfaceOutput output) {
  TRACE_EVENT0("media", "OhosVideoDecoder::ConvertBrowserFrame");
  if (!pixmap || output.visible_rect.IsEmpty() ||
      !gfx::Rect(pixmap->GetBufferSize()).Contains(output.visible_rect)) {
    LOG(ERROR) << "OHOS video zero-copy: browser frame visible rect "
               << output.visible_rect.ToString() << " exceeds allocation "
               << (pixmap ? pixmap->GetBufferSize().ToString() : "null");
    OnSurfaceFrameConverted(generation, nullptr);
    return;
  }
  int endpoints[2];
  if (!browser_sii_ || browser_sii_->IsLost() ||
      socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, endpoints)) {
    OnSurfaceFrameConverted(generation, nullptr);
    return;
  }
  base::ScopedFD receiver(endpoints[0]), sender(endpoints[1]);
  auto handle = [&] {
    TRACE_EVENT0("media", "OhosVideoDecoder::ExportBrowserNativePixmap");
    return ui::ExportOhosVideoNativePixmap(*pixmap, std::move(sender));
  }();
  if (handle.ohos_buffer_prefix.empty()) {
    OnSurfaceFrameConverted(generation, nullptr);
    return;
  }
  surface_overlay_sdr_pristine_ &=
      !output.color_space.IsHDR() && output.hdr_metadata.IsEmpty();
  const uint64_t overlay_token =
      ui::RegisterOhosVideoOverlay(pixmap, surface_overlay_sdr_pristine_);
  handle.ohos_overlay_token = overlay_token;
  auto pixel_format = SharedImageFormatToVideoPixelFormat([&] {
    auto format = pixmap->GetSharedImageFormat();
    format.ClearPrefersExternalSampler();
    return format;
  }());
  CHECK(pixel_format);
  gpu::SharedImageUsageSet usage = gpu::SHARED_IMAGE_USAGE_DISPLAY_READ |
                                   gpu::SHARED_IMAGE_USAGE_RASTER_READ;
  if (overlay_token)
    usage |= gpu::SHARED_IMAGE_USAGE_SCANOUT;
  if (allow_webgpu_native_video_)
    usage |= gpu::SHARED_IMAGE_USAGE_WEBGPU_READ;
  const gpu::SharedImageInfo info(pixmap->GetSharedImageFormat(),
                                  pixmap->GetBufferSize(), output.color_space,
                                  kTopLeft_GrSurfaceOrigin, kOpaque_SkAlphaType,
                                  usage, "OhosPhoneVideo");
  auto image = [&] {
    TRACE_EVENT0("media", "OhosVideoDecoder::CreateBrowserSharedImage");
    return browser_sii_->CreateSharedImage(
        info, gfx::GpuMemoryBufferHandle(std::move(handle)));
  }();
  gpu::SyncToken ready;
  if (!image) {
    WaitBrowserFrameLease(generation, std::move(receiver), std::move(pixmap),
                          nullptr, overlay_token);
    return;
  }
  ready = image->creation_sync_token();
  if (!fence.is_null()) {
    TRACE_EVENT0("media", "OhosVideoDecoder::AttachBrowserAcquireFence");
    ready = image->BackingWasExternallyUpdated(
        std::make_unique<gfx::GpuFence>(std::move(fence)));
  }
  {
    TRACE_EVENT0("media", "OhosVideoDecoder::VerifyBrowserReadyToken");
    browser_sii_->VerifySyncToken(ready);
  }
  auto frame = VideoFrame::WrapSharedImage(
      *pixel_format, image, ready,
      base::BindOnce(
          [](scoped_refptr<gpu::SharedImageInterface> sii,
             scoped_refptr<gpu::ClientSharedImage> image,
             const gpu::SyncToken& token) {
            TRACE_EVENT0("media", "OhosVideoDecoder::ReleaseBrowserSharedImage");
            image->UpdateDestructionSyncToken(token);
            image.reset();
            {
              TRACE_EVENT0("media", "OhosVideoDecoder::VerifyBrowserReleaseFlush");
              sii->VerifyFlush();
            }
          },
          browser_sii_, image),
      output.visible_rect, output.natural_size, output.timestamp);
  if (frame) {
    frame->set_color_space(output.color_space);
    frame->set_hdr_metadata(output.hdr_metadata);
    frame->metadata().power_efficient = true;
    // TransferableResource derives overlay eligibility from the SharedImage's
    // SCANOUT usage. VideoFrameMetadata no longer carries allow_overlay.
    // Graphite native reads retain the imported pixmap until the exported
    // Dawn completion fence signals (ohos_native_video::Retire).
    // WaitBrowserFrameLease consequently cannot return the decoder buffer
    // until both the SharedImage references and those GPU reads are gone.
    // Use ordinary resource-return sync tokens here: additionally requiring
    // Viz's recording-finished callback can strand the small decoder queue
    // when HDR fullscreen adds an intermediate render pass. The native fence
    // remains authoritative even after Viz returns the resource.
    frame->metadata().read_lock_fences_enabled =
        !browser_sii_->GetCapabilities()
             .supports_ohos_graphite_video_native_buffers;
    // WEBGPU_READ on the SharedImage carries import eligibility in 157.
  }
  WaitBrowserFrameLease(generation, std::move(receiver), std::move(pixmap),
                        std::move(frame), overlay_token);
}

void OhosVideoDecoder::WaitBrowserFrameLease(
    uint32_t generation,
    base::ScopedFD receiver,
    scoped_refptr<gfx::NativePixmap> pixmap,
    scoped_refptr<VideoFrame> frame,
    uint64_t overlay_token) {
  const bool graphite = browser_sii_->GetCapabilities()
                            .supports_ohos_graphite_video_native_buffers;
  base::OnceCallback<void(scoped_refptr<VideoFrame>)> ready;
  if (graphite) {
    ready = base::BindPostTask(
        task_runner_, base::BindOnce(&OhosVideoDecoder::OnBrowserFrameMetadataReady,
                                    weak_factory_.GetWeakPtr(), generation,
                                    browser_metadata_ordinal_++));
  } else {
    ready = base::BindPostTask(
        task_runner_, base::BindOnce(&OhosVideoDecoder::OnSurfaceFrameConverted,
                                    weak_factory_.GetWeakPtr(), generation));
  }
  // Non-Graphite keeps its existing immediate delivery. The monitor still owns
  // a separate decoder lease; neither callback delivery nor reset releases it.
  if (!graphite) {
    std::move(ready).Run(std::move(frame));
    ready.Reset();
  }
  OhosVideoLeaseMonitor::Get().Watch(std::move(receiver), std::move(pixmap),
                                     overlay_token, graphite, std::move(frame),
                                     std::move(ready));
}

void OhosVideoDecoder::OnBrowserFrameMetadataReady(
    uint32_t generation,
    uint64_t ordinal,
    scoped_refptr<VideoFrame> frame) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_ || state_ == State::kError)
    return;
  // Independent metadata workers can finish out of order. Preserve decoder
  // output order, including null failures, before invoking the media pipeline.
  browser_metadata_ready_.emplace(ordinal, std::move(frame));
  for (;;) {
    auto it = browser_metadata_ready_.find(browser_metadata_output_ordinal_);
    if (it == browser_metadata_ready_.end())
      return;
    auto next = std::move(it->second);
    browser_metadata_ready_.erase(it);
    ++browser_metadata_output_ordinal_;
    auto alive = weak_factory_.GetWeakPtr();
    OnSurfaceFrameConverted(generation, std::move(next));
    if (!alive || generation != generation_ || state_ == State::kError)
      return;
  }
}

void OhosVideoDecoder::OnSurfaceFrameConverted(
    uint32_t generation,
    scoped_refptr<VideoFrame> frame) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  --pending_conversions_;
  if (!frame) {
    EnterErrorState("surface SharedImage conversion failed");
    return;
  }
  if (++surface_frame_count_ == 1) {
    VLOG(1) << "OHOS video zero-copy: first SharedImage frame "
            << frame->coded_size().ToString()
            << " format=" << VideoPixelFormatToString(frame->format())
            << " color_space=" << frame->ColorSpace().ToString()
            << " hdr_metadata=" << !frame->hdr_metadata().IsEmpty()
            << "; CPU output copies=0";
  }
  auto weak_this = weak_factory_.GetWeakPtr();
  output_cb_.Run(std::move(frame));
  if (weak_this) {
    MaybeCompleteSurfaceDrain();
  }
}

void OhosVideoDecoder::OnSurfaceFrameReleased(uint32_t generation) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != generation_) {
    return;
  }
  TRACE_EVENT2("media", "OhosVideoDecoder::SurfaceFrameReleased", "in_flight",
               surface_frames_in_flight_, "queued_output",
               surface_outputs_.size());
  DCHECK_GT(surface_frames_in_flight_, 0u);
  --surface_frames_in_flight_;
  RenderNextSurfaceOutput();
}

void OhosVideoDecoder::MaybeCompleteSurfaceDrain() {
  if (surface_eos_ && surface_outputs_.empty() && !rendered_output_ &&
      pending_conversions_ == 0) {
    OnDrainComplete();
  }
}

void OhosVideoDecoder::OnDrainComplete() {
  if (state_ != State::kDraining) {
    return;
  }
  // The codec accepts no input after end of stream; restart it so decoding
  // can continue without a Reset(), as the VideoDecoder contract allows.
  if (!FlushAndRestartCodec()) {
    EnterErrorState("restart after end of stream failed");
    return;
  }
  state_ = State::kDecoding;
  std::move(eos_decode_cb_).Run(DecoderStatus::Codes::kOk);
  PumpInput();
}

void OhosVideoDecoder::EnterErrorState(const char* reason) {
  LOG(ERROR) << "OhosVideoDecoder error: " << reason
             << " generation=" << generation_
             << " surface_mode=" << surface_enabled_
             << " in_flight=" << surface_frames_in_flight_
             << " surface_queue_capacity=" << surface_queue_size_
             << " current_surface_queue_capacity="
             << (surface_ ? surface_->GetBufferQueueSize() : 0)
             << " surface_frame_limit=" << surface_frame_limit_
             << " surface_background=" << surface_background_.value_or(false)
             << " app_visible=" << ui::IsOhosApplicationVisible()
             << " queued_output=" << surface_outputs_.size()
             << " waiting_surface=" << rendered_output_.has_value()
             << " waiting_flags="
             << (rendered_output_ ? rendered_output_->flags : 0)
             << " waiting_pts_us="
             << (rendered_output_ ? rendered_output_->timestamp.InMicroseconds()
                                  : -1)
             << " waiting_age_ms="
             << (rendered_output_
                     ? (base::TimeTicks::Now() - surface_wait_started_)
                           .InMilliseconds()
                     : 0)
             << " pending_conversions=" << pending_conversions_
             << " surface_frames=" << surface_frame_count_;
  MEDIA_LOG(ERROR, media_log_) << "OhosVideoDecoder: " << reason;
  state_ = State::kError;
  DestroyCodec();
  AbortPendingDecodes(DecoderStatus::Codes::kPlatformDecodeFailure);
}

void OhosVideoDecoder::AbortPendingDecodes(DecoderStatus status) {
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
