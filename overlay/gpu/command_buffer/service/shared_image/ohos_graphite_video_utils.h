// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_OHOS_GRAPHITE_VIDEO_UTILS_H_
#define GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_OHOS_GRAPHITE_VIDEO_UTILS_H_

#include <list>
#include <optional>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/time/time.h"
#include "gpu/command_buffer/service/dawn_context_provider.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "gpu/vulkan/vulkan_ycbcr_info.h"
#include "ui/ozone/platform/ohos/ohos_native_pixmap.h"  // nogncheck
#include "ui/ozone/platform/ohos/ohos_video_graphite_metadata.h"  // nogncheck

namespace gpu {
inline bool SupportsOhosGraphiteVideo(SharedContextState* context) {
  if (!context || context->context_lost() || !context->IsGraphiteDawnVulkan())
    return false;
  const auto device = context->dawn_context_provider()->GetDevice();
  return device.HasFeature(wgpu::FeatureName::SharedTextureMemoryAHardwareBuffer) &&
         device.HasFeature(wgpu::FeatureName::SharedFenceSyncFD) &&
         device.HasFeature(wgpu::FeatureName::OpaqueYCbCrAndroidForExternalTexture) &&
         device.HasFeature(wgpu::FeatureName::YCbCrVulkanSamplers) &&
         device.HasFeature(wgpu::FeatureName::StaticSamplers);
}

inline ui::OhosVideoGraphiteMetadata OhosGraphiteVideoMetadata(
    const VulkanYCbCrInfo& info, const gfx::Size& size) {
  return {{{ui::OhosVideoGraphiteMetadata::kMagic, 1,
            static_cast<uint32_t>(size.width()), static_cast<uint32_t>(size.height()),
            info.image_format, static_cast<uint32_t>(info.external_format),
            static_cast<uint32_t>(info.external_format >> 32),
            info.suggested_ycbcr_model, info.suggested_ycbcr_range,
            info.suggested_xchroma_offset, info.suggested_ychroma_offset,
            info.format_features}}};
}

struct OhosGraphiteVideoImport {
  wgpu::SharedTextureMemory memory;
  VulkanYCbCrInfo info;
};

struct OhosGraphiteVideoCacheKey {
  WGPUDevice raw_device = nullptr;
  uint32_t seq_num = 0;
  int width = 0;
  int height = 0;
  bool is_p010 = false;
  int matrix_id = 0;
  int range_id = 0;
  bool operator==(const OhosGraphiteVideoCacheKey&) const = default;
};

class OhosVideoGraphiteCache {
 public:
  static constexpr size_t kMaxSlots = 8;
  static constexpr uint64_t kMaxBytes = 128ULL * 1024 * 1024;
  static constexpr base::TimeDelta kIdleTimeout = base::Seconds(10);

  struct Entry {
    OhosGraphiteVideoCacheKey key;
    wgpu::SharedTextureMemory memory;
    VulkanYCbCrInfo info;
    scoped_refptr<gfx::NativePixmap> allocation_ref;
    uint64_t bytes = 0;
    base::TimeTicks last_used;
  };

  static OhosVideoGraphiteCache& Get() {
    static base::NoDestructor<OhosVideoGraphiteCache> cache;
    return *cache;
  }

  std::optional<OhosGraphiteVideoImport> Take(
      const OhosGraphiteVideoCacheKey& key) {
    if (!key.raw_device || !key.seq_num)
      return std::nullopt;
    std::vector<Entry> evicted;
    std::optional<OhosGraphiteVideoImport> hit;
    const base::TimeTicks now = base::TimeTicks::Now();
    {
      base::AutoLock lock(lock_);
      PurgeExpiredLocked(now, &evicted);
      for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->key == key) {
          total_bytes_ -= it->bytes;
          hit.emplace(OhosGraphiteVideoImport{std::move(it->memory), it->info});
          entries_.erase(it);
          break;
        }
      }
    }
    return hit;
  }

  void Put(const OhosGraphiteVideoCacheKey& key,
           wgpu::SharedTextureMemory memory,
           const VulkanYCbCrInfo& info,
           scoped_refptr<gfx::NativePixmap> allocation_ref,
           uint64_t bytes) {
    if (!memory || !key.raw_device || !key.seq_num || !allocation_ref ||
        bytes > kMaxBytes)
      return;
    std::vector<Entry> evicted;
    const base::TimeTicks now = base::TimeTicks::Now();
    {
      base::AutoLock lock(lock_);
      PurgeExpiredLocked(now, &evicted);
      for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->key == key) {
          total_bytes_ -= it->bytes;
          evicted.push_back(std::move(*it));
          it = entries_.erase(it);
        } else {
          ++it;
        }
      }
      total_bytes_ += bytes;
      entries_.push_front(Entry{key, std::move(memory), info,
                                std::move(allocation_ref), bytes, now});
      while (entries_.size() > kMaxSlots || total_bytes_ > kMaxBytes) {
        total_bytes_ -= entries_.back().bytes;
        evicted.push_back(std::move(entries_.back()));
        entries_.pop_back();
      }
    }
  }

  void Clear(WGPUDevice raw_device) {
    std::vector<Entry> evicted;
    {
      base::AutoLock lock(lock_);
      for (auto it = entries_.begin(); it != entries_.end();) {
        if (!raw_device || it->key.raw_device == raw_device) {
          total_bytes_ -= it->bytes;
          evicted.push_back(std::move(*it));
          it = entries_.erase(it);
        } else {
          ++it;
        }
      }
    }
  }

 private:
  void PurgeExpiredLocked(base::TimeTicks now, std::vector<Entry>* evicted) {
    while (!entries_.empty() &&
           now - entries_.back().last_used > kIdleTimeout) {
      total_bytes_ -= entries_.back().bytes;
      evicted->push_back(std::move(entries_.back()));
      entries_.pop_back();
    }
  }

  base::Lock lock_;
  std::list<Entry> entries_;
  uint64_t total_bytes_ = 0;
};

inline std::optional<OhosGraphiteVideoCacheKey> MakeOhosGraphiteVideoCacheKey(
    SharedContextState* context,
    const gfx::NativePixmap& pixmap,
    const gfx::ColorSpace& color_space) {
  if (!SupportsOhosGraphiteVideo(context))
    return std::nullopt;
  auto seq = ui::GetOhosVideoNativePixmapId(pixmap);
  if (!seq || !*seq)
    return std::nullopt;
  auto format = pixmap.GetSharedImageFormat();
  if (!format.PrefersExternalSampler())
    return std::nullopt;
  format.ClearPrefersExternalSampler();
  const gfx::Size size = pixmap.GetBufferSize();
  if (size.IsEmpty() || size.width() > 8192 || size.height() > 8192)
    return std::nullopt;
  return OhosGraphiteVideoCacheKey{
      context->dawn_context_provider()->GetDevice().Get(),
      *seq,
      size.width(),
      size.height(),
      format == viz::MultiPlaneFormat::kP010,
      static_cast<int>(color_space.GetMatrixID()),
      static_cast<int>(color_space.GetRangeID()),
  };
}

inline void ReturnOhosGraphiteVideoToCache(
    SharedContextState* context,
    const gfx::NativePixmap& pixmap,
    const gfx::ColorSpace& color_space,
    wgpu::SharedTextureMemory memory,
    const VulkanYCbCrInfo& info,
    uint64_t bytes) {
  if (!memory)
    return;
  auto key = MakeOhosGraphiteVideoCacheKey(context, pixmap, color_space);
  if (!key)
    return;
  auto allocation_ref = ui::CloneOhosVideoNativePixmapForImport(pixmap);
  if (!allocation_ref)
    return;
  OhosVideoGraphiteCache::Get().Put(*key, std::move(memory), info,
                                    std::move(allocation_ref), bytes);
}

inline void ClearOhosGraphiteVideoCache(WGPUDevice raw_device) {
  OhosVideoGraphiteCache::Get().Clear(raw_device);
}

// Query the actual allocation on the active Dawn device. Never create a
// second Vulkan device in the browser, or infer external-format IDs from P010.
inline std::optional<OhosGraphiteVideoImport> ImportOhosGraphiteVideo(
    SharedContextState* context,
    const gfx::NativePixmap& pixmap,
    const gfx::ColorSpace& color_space) {
  if (!SupportsOhosGraphiteVideo(context))
    return std::nullopt;
  if (auto cache_key =
          MakeOhosGraphiteVideoCacheKey(context, pixmap, color_space)) {
    if (auto cached = OhosVideoGraphiteCache::Get().Take(*cache_key))
      return cached;
  }
  wgpu::SharedTextureMemoryAHardwareBufferDescriptor native{};
  native.handle = ui::GetOhosNativeBuffer(pixmap);
  if (!native.handle)
    return std::nullopt;
  wgpu::SharedTextureMemoryDescriptor descriptor{};
  descriptor.label = "OhosGraphiteDecoderNativeBuffer";
  descriptor.nextInChain = &native;
  auto memory = context->dawn_context_provider()->GetDevice()
                    .ImportSharedTextureMemory(&descriptor);
  wgpu::SharedTextureMemoryAHardwareBufferProperties native_properties{};
  wgpu::SharedTextureMemoryProperties properties{};
  properties.nextInChain = &native_properties;
  if (!memory || memory.GetProperties(&properties) != wgpu::Status::Success ||
      properties.format != wgpu::TextureFormat::OpaqueYCbCrAndroid ||
      properties.size.width != static_cast<uint32_t>(pixmap.GetBufferSize().width()) ||
      properties.size.height != static_cast<uint32_t>(pixmap.GetBufferSize().height()))
    return std::nullopt;
  const auto& yuv = native_properties.yCbCrInfo;
  // VulkanYCbCrInfo cannot transport arbitrary component swizzles. Refuse
  // such allocations instead of promising a different sampler to Viz.
  if ((yuv.vkComponentSwizzleRed != VK_COMPONENT_SWIZZLE_IDENTITY &&
       yuv.vkComponentSwizzleRed != VK_COMPONENT_SWIZZLE_R) ||
      (yuv.vkComponentSwizzleGreen != VK_COMPONENT_SWIZZLE_IDENTITY &&
       yuv.vkComponentSwizzleGreen != VK_COMPONENT_SWIZZLE_G) ||
      (yuv.vkComponentSwizzleBlue != VK_COMPONENT_SWIZZLE_IDENTITY &&
       yuv.vkComponentSwizzleBlue != VK_COMPONENT_SWIZZLE_B) ||
      (yuv.vkComponentSwizzleAlpha != VK_COMPONENT_SWIZZLE_IDENTITY &&
       yuv.vkComponentSwizzleAlpha != VK_COMPONENT_SWIZZLE_A) ||
      (!yuv.vkFormat && !yuv.externalFormat))
    return std::nullopt;
  uint32_t model = yuv.vkYCbCrModel;
  switch (color_space.GetMatrixID()) {
    case gfx::ColorSpace::MatrixID::BT709:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709;
      break;
    case gfx::ColorSpace::MatrixID::BT2020_NCL:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020;
      break;
    case gfx::ColorSpace::MatrixID::SMPTE170M:
    case gfx::ColorSpace::MatrixID::BT470BG:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601;
      break;
    default:
      // Unspecified stream metadata keeps the allocation's driver suggestion.
      if (model < VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709 ||
          model > VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020)
        return std::nullopt;
      break;
  }
  const uint32_t range = color_space.GetRangeID() == gfx::ColorSpace::RangeID::FULL
                            ? VK_SAMPLER_YCBCR_RANGE_ITU_FULL
                            : VK_SAMPLER_YCBCR_RANGE_ITU_NARROW;
  uint32_t features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  if (yuv.vkChromaFilter == wgpu::FilterMode::Linear)
    features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_YCBCR_CONVERSION_LINEAR_FILTER_BIT;
  return OhosGraphiteVideoImport{std::move(memory), VulkanYCbCrInfo(
      yuv.vkFormat, yuv.externalFormat, model, range, yuv.vkXChromaOffset,
      yuv.vkYChromaOffset, features)};
}
}  // namespace gpu
#endif
