// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "content/browser/media/key_system_support_ohos.h"

#include <multimedia/drm_framework/native_mediakeysystem.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avcodec_base.h>

#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/flat_set.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/task/thread_pool.h"
#include "media/base/audio_codecs.h"
#include "media/base/content_decryption_module.h"
#include "media/base/encryption_scheme.h"
#include "media/base/video_codecs.h"

namespace content {

namespace {

// DRM Kit's own key systems that the engine serves; OhosCdm handles exactly
// these.
constexpr char kWisePlayKeySystem[] = "com.wiseplay.drm";

OH_AVCapability* GetHardwareDecoderCapability(const char* mime) {
  OH_AVCapability* cap =
      OH_AVCodec_GetCapabilityByCategory(mime, /*isEncoder=*/false, HARDWARE);
  return (cap && OH_AVCapability_IsHardware(cap)) ? cap : nullptr;
}

base::flat_set<media::VideoCodecProfile> GetSupportedHevcProfiles(
    OH_AVCapability* cap) {
  base::flat_set<media::VideoCodecProfile> result;
  if (!cap) {
    return result;
  }
  const int32_t* profiles = nullptr;
  uint32_t count = 0;
  if (OH_AVCapability_GetSupportedProfiles(cap, &profiles, &count) ==
          AV_ERR_OK &&
      profiles) {
    auto profile_span = UNSAFE_BUFFERS(base::span(profiles, count));
    for (int32_t profile : profile_span) {
      if (profile == HEVC_PROFILE_MAIN) {
        result.insert(media::HEVCPROFILE_MAIN);
      } else if (profile == HEVC_PROFILE_MAIN_10) {
        result.insert(media::HEVCPROFILE_MAIN10);
      }
    }
  }
  if (result.empty()) {
    result.insert(media::HEVCPROFILE_MAIN);
  }
  return result;
}

media::CdmCapabilityOrStatus QueryCapability(const std::string& key_system) {
  if (key_system != kWisePlayKeySystem ||
      !OH_MediaKeySystem_IsSupported(key_system.c_str())) {
    VLOG(1) << "OHOS key system " << key_system << ": unsupported";
    return base::unexpected(
        media::CdmCapabilityQueryStatus::kUnsupportedKeySystem);
  }
  // Query codec-specific MIME types per native_mediakeysystem.h, with MP4
  // container MIME compatibility fallback.
  bool supports_avc = OH_MediaKeySystem_IsSupported2(
      key_system.c_str(), OH_AVCODEC_MIMETYPE_VIDEO_AVC);
  bool supports_hevc = OH_MediaKeySystem_IsSupported2(
      key_system.c_str(), OH_AVCODEC_MIMETYPE_VIDEO_HEVC);
  const bool mp4_video =
      OH_MediaKeySystem_IsSupported2(key_system.c_str(), "video/mp4");
  if (!supports_avc && !supports_hevc && mp4_video) {
    supports_avc = supports_hevc = true;
  }
  bool audio = OH_MediaKeySystem_IsSupported2(key_system.c_str(), "audio/mp4");
  if (!supports_avc && !supports_hevc && !audio) {
    VLOG(1) << "OHOS key system " << key_system
            << ": no answer for AVC/HEVC/MP4; assuming hardware defaults";
    supports_avc = supports_hevc = audio = true;
  }
  media::CdmCapability capability;
  if (supports_avc &&
      GetHardwareDecoderCapability(OH_AVCODEC_MIMETYPE_VIDEO_AVC)) {
    capability.video_codecs.emplace(media::VideoCodec::kH264,
                                    media::VideoCodecInfo());
  }
  if (supports_hevc) {
    if (OH_AVCapability* hevc_cap =
            GetHardwareDecoderCapability(OH_AVCODEC_MIMETYPE_VIDEO_HEVC)) {
      capability.video_codecs.emplace(
          media::VideoCodec::kHEVC,
          media::VideoCodecInfo(GetSupportedHevcProfiles(hevc_cap)));
    }
  }
  if (audio) {
    capability.audio_codecs.insert(media::AudioCodec::kAAC);
  }
  capability.encryption_schemes = {media::EncryptionScheme::kCenc,
                                   media::EncryptionScheme::kCbcs};
  // OhosCdm has no persistent licenses yet.
  capability.session_types = {media::CdmSessionType::kTemporary};
  VLOG(1) << "OHOS key system " << key_system << ": avc=" << supports_avc
          << " hevc=" << supports_hevc << " audio=" << audio;
  if (capability.video_codecs.empty()) {
    return base::unexpected(
        media::CdmCapabilityQueryStatus::kNoSupportedVideoCodec);
  }
  return capability;
}

}  // namespace

void GetOhosCdmCapability(const std::string& key_system,
                          CdmInfo::Robustness robustness,
                          media::CdmCapabilityCB cdm_capability_cb) {
  if (robustness == CdmInfo::Robustness::kHardwareSecure) {
    // Hardware security needs DRM Kit's secure video path, which OhosCdm
    // does not do yet.
    std::move(cdm_capability_cb)
        .Run(base::unexpected(
            media::CdmCapabilityQueryStatus::kHardwareSecureCodecNotSupported));
    return;
  }
  // DRM Kit answers over IPC to its service; keep that off the UI thread.
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&QueryCapability, key_system),
      std::move(cdm_capability_cb));
}

}  // namespace content
