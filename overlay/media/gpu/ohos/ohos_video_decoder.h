// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_GPU_OHOS_OHOS_VIDEO_DECODER_H_
#define MEDIA_GPU_OHOS_OHOS_VIDEO_DECODER_H_

#include <multimedia/player_framework/native_avcodec_base.h>
#include <stdint.h>

#include <deque>
#include <map>
#include <memory>
#include "base/files/scoped_file.h"
#include <optional>

#include "base/containers/circular_deque.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "gpu/config/gpu_driver_bug_workarounds.h"
#include "media/base/callback_registry.h"
#include "media/base/cdm_context.h"
#include "media/base/decoder_buffer.h"
#include "media/base/media_log.h"
#include "media/base/supported_video_decoder_config.h"
#include "media/base/video_decoder.h"
#include "media/base/video_decoder_config.h"
#include "media/gpu/media_gpu_export.h"
#include "media/gpu/ohos/ohos_video_frame_converter.h"
#include "media/gpu/ohos/ohos_video_surface.h"

namespace gpu {
class SharedImageInterface;
}

namespace media {

class VideoFrame;
using OhosGetSharedImageInterfaceCB = base::RepeatingCallback<void(
    base::OnceCallback<void(scoped_refptr<gpu::SharedImageInterface>,
                            gpu::GpuDriverBugWorkarounds)>)>;

// AVCodecKit hardware decoding. Eligible streams use Surface -> SharedImage by
// default, with Buffer mode as the compatibility fallback during initialization.
class MEDIA_GPU_EXPORT OhosVideoDecoder final : public VideoDecoder {
 public:
  // A null gpu_task_runner selects Buffer output without a GPU converter,
  // used by the browser-hosted phone media service.
  OhosVideoDecoder(scoped_refptr<base::SequencedTaskRunner> task_runner,
                   std::unique_ptr<MediaLog> media_log,
                   SupportedVideoDecoderConfigs supported_configs,
                   scoped_refptr<base::SequencedTaskRunner> gpu_task_runner,
                   OhosVideoFrameConverter::GetCommandBufferStubCB get_stub_cb,
                   const gpu::GpuDriverBugWorkarounds& workarounds,
                   OhosGetSharedImageInterfaceCB get_browser_sii = {});
  OhosVideoDecoder(const OhosVideoDecoder&) = delete;
  OhosVideoDecoder& operator=(const OhosVideoDecoder&) = delete;
  ~OhosVideoDecoder() override;

  // VideoDecoder implementation.
  void Initialize(const VideoDecoderConfig& config,
                  bool low_delay,
                  CdmContext* cdm_context,
                  InitCB init_cb,
                  const OutputCB& output_cb,
                  const WaitingCB& waiting_cb) override;
  void Decode(scoped_refptr<DecoderBuffer> buffer, DecodeCB decode_cb) override;
  void Reset(base::OnceClosure closure) override;
  bool NeedsBitstreamConversion() const override;
  bool CanReadWithoutStalling() const override;
  int GetMaxDecodeRequests() const override;
  bool IsPlatformDecoder() const override;
  VideoDecoderType GetDecoderType() const override;

 private:
  struct CallbackRelay;

  struct PendingDecode {
    PendingDecode(scoped_refptr<DecoderBuffer> buffer, DecodeCB decode_cb);
    PendingDecode(PendingDecode&&);
    PendingDecode& operator=(PendingDecode&&);
    ~PendingDecode();

    scoped_refptr<DecoderBuffer> buffer;
    DecodeCB decode_cb;
  };

  struct CodecDeleter {
    void operator()(OH_AVCodec* codec) const;
  };

  // A buffer AVCodecKit lent us through a callback. Bound into tasks as a
  // struct so the opaque OH_AVBuffer pointer is not a bare bound pointer.
  struct CodecBuffer {
    uint32_t index;
    // Owned by the codec; valid until the index is pushed or freed, or the
    // codec is flushed, which invalidates every outstanding index.
    RAW_PTR_EXCLUSION OH_AVBuffer* buffer;
  };

  struct OutputLayout {
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t slice_height;
    gfx::Rect crop_rect;
    gfx::ColorSpace color_space;
  };

  struct RawOutputLayoutSnapshot {
    std::optional<int32_t> width;
    std::optional<int32_t> height;
    std::optional<int32_t> stride;
    std::optional<int32_t> slice_height;
    std::optional<int32_t> crop_left;
    std::optional<int32_t> crop_top;
    std::optional<int32_t> crop_right;
    std::optional<int32_t> crop_bottom;
    std::optional<int32_t> range;
    std::optional<int32_t> primaries;
    std::optional<int32_t> transfer;
    std::optional<int32_t> matrix;
    std::optional<int32_t> pixel_format;
  };

  enum class QueueResult {
    kOk,
    kNoKey,
    kError,
  };

  struct SurfaceOutput {
    uint32_t index;
    base::TimeDelta timestamp;
    gfx::Rect visible_rect;
    gfx::Size natural_size;
    gfx::ColorSpace color_space;
    gfx::HDRMetadata hdr_metadata;
    uint32_t flags = 0;
  };

  enum class State {
    kUninitialized,
    kDecoding,
    // An end-of-stream buffer is in the codec; its decode callback runs once
    // the codec hands back the matching end-of-stream output.
    kDraining,
    kError,
  };

  // AVCodecKit invokes these on its own threads. They only post to
  // `task_runner_`; `user_data` is the CallbackRelay of the codec instance.
  static void OnCodecErrorThunk(OH_AVCodec* codec,
                                int32_t error_code,
                                void* user_data);
  static void OnStreamChangedThunk(OH_AVCodec* codec,
                                   OH_AVFormat* format,
                                   void* user_data);
  static void OnNeedInputBufferThunk(OH_AVCodec* codec,
                                     uint32_t index,
                                     OH_AVBuffer* buffer,
                                     void* user_data);
  static void OnNewOutputBufferThunk(OH_AVCodec* codec,
                                     uint32_t index,
                                     OH_AVBuffer* buffer,
                                     void* user_data);

  void OnCodecError(uint32_t generation, int32_t error_code);
  void OnStreamChanged(uint32_t generation, RawOutputLayoutSnapshot snapshot);
  void OnNeedInputBuffer(uint32_t generation, CodecBuffer input);
  void OnNewOutputBuffer(uint32_t generation, CodecBuffer output);

  void OnGpuInitialized(uint32_t generation, InitCB init_cb, bool supported);
  void OnBrowserGpuInitialized(uint32_t generation,
                               InitCB init_cb,
                               scoped_refptr<gpu::SharedImageInterface> sii,
                               gpu::GpuDriverBugWorkarounds workarounds);
  void OnBrowserFrameMetadataReady(uint32_t generation,
                                   uint64_t ordinal,
                                   scoped_refptr<VideoFrame> frame);
  uint64_t browser_metadata_ordinal_ = 0;
  uint64_t browser_metadata_output_ordinal_ = 0;
  std::map<uint64_t, scoped_refptr<VideoFrame>> browser_metadata_ready_;
  void WaitBrowserFrameLease(uint32_t generation,
                             base::ScopedFD receiver,
                             scoped_refptr<gfx::NativePixmap> pixmap,
                             scoped_refptr<VideoFrame> frame,
                             uint64_t overlay_token);
  void ConvertBrowserFrame(uint32_t generation,
                           scoped_refptr<gfx::NativePixmap> pixmap,
                           gfx::GpuFenceHandle fence,
                           SurfaceOutput output);
  void FinishInitialize(InitCB init_cb);
  void AdvanceGeneration();
  DecoderStatus CreateCodec();
  void RenderNextSurfaceOutput();
  void OnSurfacePresentationVisibilityChanged(uint32_t generation, bool visible);
  void OnSurfacePresentationResumed(uint32_t generation);
  void OnSurfaceFrameAvailable(uint32_t generation);
  bool TryProcessSurfaceFrame(uint32_t generation);
  void OnSurfaceFrameArrivalTimeout(uint32_t generation);
  void OnSurfaceFramePoll(uint32_t generation);
  void OnSurfaceFrameConverted(uint32_t generation,
                               scoped_refptr<VideoFrame> frame);
  void OnSurfaceFrameReleased(uint32_t generation);
  void MaybeCompleteSurfaceDrain();
  void DestroyCodec();
  // Drops every buffer index the codec has handed out and restarts it. Used
  // after end of stream (the codec takes no input in that state) and on
  // Reset().
  bool FlushAndRestartCodec();
  void PumpInput();
  void OnCdmEvent(CdmContext::Event event);
  QueueResult QueueInput(const CodecBuffer& input, const DecoderBuffer& buffer);
  bool UpdateOutputLayout(const RawOutputLayoutSnapshot* snapshot = nullptr);
  gfx::Rect ComputeVisibleRect(const OutputLayout& layout) const;
  scoped_refptr<VideoFrame> CopyOutput(OH_AVBuffer* buffer,
                                       const OH_AVCodecBufferAttr& attr);
  void OnDrainComplete();
  void RecordOutputTimestampAndUpdateFrameRate(int64_t pts_us);
  void EnterErrorState(const char* reason);
  void AbortPendingDecodes(DecoderStatus status);

  const scoped_refptr<base::SequencedTaskRunner> task_runner_;
  const std::unique_ptr<MediaLog> media_log_;
  const SupportedVideoDecoderConfigs supported_configs_;
  const scoped_refptr<base::SequencedTaskRunner> gpu_task_runner_;
  const scoped_refptr<OhosVideoFrameConverter> frame_converter_;

  const OhosGetSharedImageInterfaceCB get_browser_sii_;
  bool allow_webgpu_native_video_;
  scoped_refptr<gpu::SharedImageInterface> browser_sii_;
  State state_ = State::kUninitialized;
  VideoDecoderConfig config_;
  bool low_delay_ = false;
  std::optional<double> estimated_fps_;
  std::optional<double> last_reported_fps_;
  std::optional<int64_t> last_output_pts_us_;
  std::deque<int64_t> recent_frame_intervals_us_;
  OutputCB output_cb_;
  WaitingCB waiting_cb_;

  // For encrypted streams: the CDM whose DRM Kit session decrypts them. The
  // media service keeps it alive for as long as this decoder.
  raw_ptr<CdmContext> cdm_context_ = nullptr;
  std::unique_ptr<CallbackRegistration> cdm_event_registration_;
  // Encrypted input is held while the CDM has no usable key.
  bool waiting_for_key_ = false;

  // Identifies the current codec instance and flush epoch. Every callback
  // carries the value current when AVCodecKit invoked it, so tasks that refer
  // to a destroyed codec or to indices a flush invalidated are dropped.
  uint32_t generation_ = 0;
  // Declared before `codec_` so it is destroyed after it: the codec's threads
  // dereference the relay until OH_VideoDecoder_Destroy() returns.
  std::unique_ptr<CallbackRelay> relay_;
  std::unique_ptr<OH_AVCodec, CodecDeleter> codec_;

  base::circular_deque<CodecBuffer> free_inputs_;
  base::circular_deque<PendingDecode> pending_decodes_;
  DecodeCB eos_decode_cb_;
  std::optional<OutputLayout> output_layout_;

  bool surface_enabled_ = false;
  bool surface_overlay_sdr_pristine_ = false;
  class SurfaceVisibilityObserver;
  std::unique_ptr<SurfaceVisibilityObserver> surface_visibility_observer_;
  scoped_refptr<OhosVideoSurface> surface_;
  base::circular_deque<SurfaceOutput> surface_outputs_;
  // Only one rendered buffer awaits acquisition: consumer FIFO and this entry
  // have an unambiguous PTS association, including duplicate timestamps.
  std::optional<SurfaceOutput> rendered_output_;
  base::OneShotTimer surface_resume_;
  bool surface_resume_pending_ = false;
  base::OneShotTimer surface_timeout_;
  base::RepeatingTimer surface_poll_;
  base::TimeTicks surface_wait_started_;
  size_t surface_frames_in_flight_ = 0;
  size_t surface_frame_limit_ = 0;
  std::optional<bool> surface_background_;
  int surface_queue_size_ = 0;
  size_t pending_conversions_ = 0;
  bool surface_eos_ = false;
  uint64_t surface_frame_count_ = 0;
  bool buffer_frame_logged_ = false;

  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<OhosVideoDecoder> weak_factory_{this};
};

}  // namespace media

#endif  // MEDIA_GPU_OHOS_OHOS_VIDEO_DECODER_H_
