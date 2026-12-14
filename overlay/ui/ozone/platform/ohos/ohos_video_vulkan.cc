// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include "ui/ozone/platform/ohos/ohos_video_vulkan.h"
#include <algorithm>
#include <atomic>
#include <list>
#include <optional>
#include <vector>
#include <native_buffer/native_buffer.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_ohos.h>
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/time/time.h"
#include "gpu/vulkan/vulkan_device_queue.h"
#include "gpu/vulkan/vulkan_function_pointers.h"
#include "gpu/vulkan/vulkan_image.h"
#include "gpu/vulkan/vulkan_ycbcr_info.h"
#include "ui/ozone/platform/ohos/ohos_native_pixmap.h"

namespace ui {
namespace {
using GetProperties = PFN_vkGetNativeBufferPropertiesOHOS;
GetProperties GetQuery(VkDevice device) {
  struct Cache {
    base::Lock lock;
    VkDevice device = VK_NULL_HANDLE;
    GetProperties fn = nullptr;
  };
  static base::NoDestructor<Cache> cache;
  base::AutoLock lock(cache->lock);
  if (cache->device != device) {
    cache->device = device;
    cache->fn = reinterpret_cast<GetProperties>(
        vkGetDeviceProcAddr(device, "vkGetNativeBufferPropertiesOHOS"));
  }
  return cache->fn;
}

std::optional<uint32_t> SelectNativeBufferMemoryType(
    gpu::VulkanDeviceQueue* queue,
    uint32_t memory_type_bits) {
  VkPhysicalDeviceMemoryProperties memory_properties{};
  {
    struct Cache {
      base::Lock lock;
      VkPhysicalDevice physical_device = VK_NULL_HANDLE;
      VkPhysicalDeviceMemoryProperties properties{};
    };
    static base::NoDestructor<Cache> cache;
    const VkPhysicalDevice phys = queue->GetVulkanPhysicalDevice();
    base::AutoLock lock(cache->lock);
    if (cache->physical_device != phys) {
      cache->physical_device = phys;
      vkGetPhysicalDeviceMemoryProperties(phys, &cache->properties);
    }
    memory_properties = cache->properties;
  }
  const uint32_t count =
      std::min<uint32_t>(memory_properties.memoryTypeCount, 32u);
  std::optional<uint32_t> fallback;
  for (uint32_t i = 0; i < count; ++i) {
    if (!(memory_type_bits & (1u << i)))
      continue;
    if (memory_properties.memoryTypes[i].propertyFlags &
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
      return i;
    }
    if (!fallback)
      fallback = i;
  }
  return fallback;
}

class OhosVideoVulkanCache {
 public:
  static constexpr size_t kMaxSlots = 8;
  static constexpr uint64_t kMaxBytes = 128ULL * 1024 * 1024;
  static constexpr base::TimeDelta kIdleTimeout = base::Seconds(10);

  struct Entry {
    VkDevice device = VK_NULL_HANDLE;
    OhosVideoVulkanCacheKey key;
    std::unique_ptr<gpu::VulkanImage> image;
    OH_NativeBuffer* allocation_ref = nullptr;
    uint64_t bytes = 0;
    base::TimeTicks last_used;
  };

  static OhosVideoVulkanCache& Get() {
    static base::NoDestructor<OhosVideoVulkanCache> cache;
    return *cache;
  }

  std::unique_ptr<gpu::VulkanImage> Take(VkDevice device,
                                         const OhosVideoVulkanCacheKey& key) {
    if (device == VK_NULL_HANDLE || !key.seq_num)
      return nullptr;
    std::vector<Entry> evicted;
    std::unique_ptr<gpu::VulkanImage> hit;
    const base::TimeTicks now = base::TimeTicks::Now();
    {
      base::AutoLock lock(lock_);
      PurgeExpiredLocked(now, &evicted);
      for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->device == device && it->key == key) {
          total_bytes_ -= it->bytes;
          hit = std::move(it->image);
          if (it->allocation_ref)
            OH_NativeBuffer_Unreference(it->allocation_ref);
          entries_.erase(it);
          break;
        }
      }
    }
    DestroyEntries(evicted);
    return hit;
  }

  void Put(VkDevice device,
           const OhosVideoVulkanCacheKey& key,
           std::unique_ptr<gpu::VulkanImage> image,
           OH_NativeBuffer* allocation_ref,
           uint64_t bytes) {
    if (!image)
      return;
    if (device == VK_NULL_HANDLE || !key.seq_num || !allocation_ref ||
        bytes > kMaxBytes) {
      if (allocation_ref)
        OH_NativeBuffer_Unreference(allocation_ref);
      image->Destroy();
      return;
    }
    std::vector<Entry> evicted;
    const base::TimeTicks now = base::TimeTicks::Now();
    {
      base::AutoLock lock(lock_);
      PurgeExpiredLocked(now, &evicted);
      for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->device == device && it->key == key) {
          total_bytes_ -= it->bytes;
          evicted.push_back(std::move(*it));
          it = entries_.erase(it);
        } else {
          ++it;
        }
      }
      total_bytes_ += bytes;
      entries_.push_front(Entry{device, key, std::move(image), allocation_ref,
                                bytes, now});
      while (entries_.size() > kMaxSlots || total_bytes_ > kMaxBytes) {
        total_bytes_ -= entries_.back().bytes;
        evicted.push_back(std::move(entries_.back()));
        entries_.pop_back();
      }
    }
    DestroyEntries(evicted);
  }

  void Clear(VkDevice device) {
    std::vector<Entry> evicted;
    {
      base::AutoLock lock(lock_);
      for (auto it = entries_.begin(); it != entries_.end();) {
        if (device == VK_NULL_HANDLE || it->device == device) {
          total_bytes_ -= it->bytes;
          evicted.push_back(std::move(*it));
          it = entries_.erase(it);
        } else {
          ++it;
        }
      }
    }
    DestroyEntries(evicted);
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

  static void DestroyEntries(std::vector<Entry>& entries) {
    for (auto& entry : entries) {
      if (entry.image) {
        entry.image->set_native_pixmap(nullptr);
        entry.image->Destroy();
      }
      if (entry.allocation_ref)
        OH_NativeBuffer_Unreference(entry.allocation_ref);
    }
  }

  base::Lock lock_;
  std::list<Entry> entries_;
  uint64_t total_bytes_ = 0;
};
}  // namespace

std::optional<OhosVideoVulkanCacheKey> MakeOhosVideoVulkanCacheKey(
    const gfx::NativePixmap& pixmap,
    const gfx::ColorSpace& color_space) {
  auto seq = GetOhosVideoNativePixmapId(pixmap);
  if (!seq || !*seq)
    return std::nullopt;
  auto format = pixmap.GetSharedImageFormat();
  if (!format.PrefersExternalSampler())
    return std::nullopt;
  format.ClearPrefersExternalSampler();
  if (format != viz::MultiPlaneFormat::kP010 &&
      format != viz::MultiPlaneFormat::kNV12)
    return std::nullopt;
  const gfx::Size size = pixmap.GetBufferSize();
  if (size.IsEmpty() || size.width() > 8192 || size.height() > 8192)
    return std::nullopt;
  return OhosVideoVulkanCacheKey{
      *seq,
      size.width(),
      size.height(),
      format == viz::MultiPlaneFormat::kP010,
      static_cast<int>(color_space.GetMatrixID()),
      static_cast<int>(color_space.GetRangeID()),
  };
}

void ReturnOhosVideoVulkanToCache(gpu::VulkanDeviceQueue* queue,
                                  const OhosVideoVulkanCacheKey& key,
                                  std::unique_ptr<gpu::VulkanImage> image,
                                  uint64_t bytes) {
  if (!image)
    return;
  OH_NativeBuffer* allocation_ref = nullptr;
  if (queue && queue->GetVulkanDevice() != VK_NULL_HANDLE &&
      image->native_pixmap()) {
    auto* raw = static_cast<OH_NativeBuffer*>(
        GetOhosNativeBuffer(*image->native_pixmap()));
    if (raw) {
      OH_NativeBuffer_Reference(raw);
      allocation_ref = raw;
    }
  }
  // Drop the per-frame ConsumerSurface lease immediately so the decoder slot
  // returns regardless of whether the VkImage is cached or destroyed.
  image->set_native_pixmap(nullptr);
  if (!allocation_ref) {
    image->Destroy();
    return;
  }
  OhosVideoVulkanCache::Get().Put(queue->GetVulkanDevice(), key,
                                  std::move(image), allocation_ref, bytes);
}

void ClearOhosVideoVulkanCache(gpu::VulkanDeviceQueue* queue) {
  OhosVideoVulkanCache::Get().Clear(
      queue ? queue->GetVulkanDevice() : VK_NULL_HANDLE);
}

bool CanImportOhosVideoVulkan(gpu::VulkanDeviceQueue* queue) {
  if (!queue ||
      !queue->enabled_extensions().contains(
          VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME) ||
      !queue->enabled_extensions().contains(
          VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) ||
      !queue->enabled_extensions().contains(
          VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME) ||
      !GetQuery(queue->GetVulkanDevice()))
    return false;
  // NativeBuffer-specific properties are checked again for every import.
  return true;
}

std::unique_ptr<gpu::VulkanImage> ImportOhosOffscreenVulkan(
    gpu::VulkanDeviceQueue* queue,
    gfx::GpuMemoryBufferHandle handle,
    const gfx::Size& size) {
  if (!CanImportOhosVideoVulkan(queue) || handle.type != gfx::NATIVE_PIXMAP)
    return nullptr;
  const auto& prefix = handle.native_pixmap_handle().ohos_buffer_prefix;
  if (prefix.size() != 14)
    return nullptr;
  viz::SharedImageFormat format;
  if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_RGBA_8888)
    format = viz::SinglePlaneFormat::kRGBA_8888;
  else if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_RGBX_8888)
    format = viz::SinglePlaneFormat::kRGBX_8888;
  else if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_BGRA_8888)
    format = viz::SinglePlaneFormat::kBGRA_8888;
  else if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_RGBA_1010102)
    format = viz::SinglePlaneFormat::kRGBA_1010102;
  else if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_RGBA16_FLOAT)
    format = viz::SinglePlaneFormat::kRGBA_F16;
  else
    return nullptr;
  return ImportOhosOffscreenVulkan(
      queue, ImportOhosOffscreenPixmap(
                 size, format, std::move(handle).native_pixmap_handle()));
}

std::unique_ptr<gpu::VulkanImage> ImportOhosOffscreenVulkan(
    gpu::VulkanDeviceQueue* queue,
    scoped_refptr<gfx::NativePixmap> pixmap) {
  if (!CanImportOhosVideoVulkan(queue) || !pixmap)
    return nullptr;
  const auto format = pixmap->GetSharedImageFormat();
  const bool rgbx = format == viz::SinglePlaneFormat::kRGBX_8888;
  const bool bgra = format == viz::SinglePlaneFormat::kBGRA_8888;
  const bool rgba10 = format == viz::SinglePlaneFormat::kRGBA_1010102;
  const bool half_float = format == viz::SinglePlaneFormat::kRGBA_F16;
  if (!rgbx && !bgra && !rgba10 && !half_float &&
      format != viz::SinglePlaneFormat::kRGBA_8888)
    return nullptr;
  const auto size = pixmap->GetBufferSize();
  if (size.IsEmpty() || size.width() > 8192 || size.height() > 8192)
    return nullptr;
  auto* native = static_cast<OH_NativeBuffer*>(GetOhosNativeBuffer(*pixmap));
  if (!native)
    return nullptr;
  OH_NativeBuffer_Config config{};
  OH_NativeBuffer_GetConfig(native, &config);
  const int native_format =
      half_float ? NATIVEBUFFER_PIXEL_FMT_RGBA16_FLOAT
                 : rgba10 ? NATIVEBUFFER_PIXEL_FMT_RGBA_1010102
                          : bgra ? NATIVEBUFFER_PIXEL_FMT_BGRA_8888
                                 : rgbx ? NATIVEBUFFER_PIXEL_FMT_RGBX_8888
                                        : NATIVEBUFFER_PIXEL_FMT_RGBA_8888;
  const VkFormat vk_format =
      half_float ? VK_FORMAT_R16G16B16A16_SFLOAT
                 : rgba10 ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
                          : bgra ? VK_FORMAT_B8G8R8A8_UNORM
                                 : VK_FORMAT_R8G8B8A8_UNORM;
  if (config.width != size.width() || config.height != size.height() ||
      config.format != native_format)
    return nullptr;
  const VkDevice device = queue->GetVulkanDevice();
  VkNativeBufferFormatPropertiesOHOS format_properties{
      VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
  VkNativeBufferPropertiesOHOS properties{
      VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
  properties.pNext = &format_properties;
  VkResult result = GetQuery(device)(device, native, &properties);
  constexpr VkFormatFeatureFlags required_features =
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
  if (result != VK_SUCCESS || !properties.memoryTypeBits ||
      !properties.allocationSize || properties.allocationSize > 128 * 1024 * 1024 ||
      (format_properties.format != VK_FORMAT_UNDEFINED &&
       format_properties.format != vk_format) ||
      (format_properties.formatFeatures & required_features) != required_features) {
    LOG(ERROR) << "OHOS offscreen Vulkan: invalid native properties result="
               << result << " format=" << format_properties.format
               << " features=" << format_properties.formatFeatures;
    return nullptr;
  }
  VkExternalMemoryImageCreateInfo external{
      VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
  VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  create.pNext = &external;
  // RGBA8/BGRA8 permit linear/sRGB view reinterpretation; F16/1010102 do not.
  create.flags = (half_float || rgba10) ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  create.imageType = VK_IMAGE_TYPE_2D;
  create.format = vk_format;
  create.extent = {static_cast<uint32_t>(size.width()),
                   static_cast<uint32_t>(size.height()), 1};
  create.mipLevels = create.arrayLayers = 1;
  create.samples = VK_SAMPLE_COUNT_1_BIT;
  create.tiling = VK_IMAGE_TILING_OPTIMAL;
  create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (format_properties.formatFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) {
    create.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  }
  if (format_properties.formatFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) {
    create.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  }
  if (format_properties.formatFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) {
    create.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }
  create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  result = vkCreateImage(device, &create, nullptr, &image);
  if (result == VK_ERROR_INVALID_EXTERNAL_HANDLE ||
      result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
    external.handleTypes = 0x00002000;
    result = vkCreateImage(device, &create, nullptr, &image);
  }
  if (result != VK_SUCCESS) {
    LOG(ERROR) << "OHOS offscreen Vulkan: image creation failed " << result;
    return nullptr;
  }
  const std::optional<uint32_t> type =
      SelectNativeBufferMemoryType(queue, properties.memoryTypeBits);
  if (!type) {
    LOG(ERROR) << "OHOS offscreen Vulkan: no valid memory type for bits 0x"
               << std::hex << properties.memoryTypeBits;
    vkDestroyImage(device, image, nullptr);
    return nullptr;
  }
  VkImportNativeBufferInfoOHOS import{
      VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS};
  import.buffer = native;
  VkMemoryDedicatedAllocateInfo dedicated{
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  dedicated.pNext = &import;
  dedicated.image = image;
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.pNext = &dedicated;
  allocate.allocationSize = properties.allocationSize;
  allocate.memoryTypeIndex = *type;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  result = vkAllocateMemory(device, &allocate, nullptr, &memory);
  if (result == VK_SUCCESS)
    result = vkBindImageMemory(device, image, memory, 0);
  if (result != VK_SUCCESS) {
    LOG(ERROR) << "OHOS offscreen Vulkan: memory import failed " << result;
    vkDestroyImage(device, image, nullptr);
    if (memory)
      vkFreeMemory(device, memory, nullptr);
    return nullptr;
  }
  auto imported = gpu::VulkanImage::Create(
      queue, image, memory, size, create.format, create.tiling,
      properties.allocationSize, *type, create.usage, create.flags);
  imported->set_queue_family_index(VK_QUEUE_FAMILY_FOREIGN_EXT);
  imported->set_native_pixmap(std::move(pixmap));
  return imported;
}

std::unique_ptr<gpu::VulkanImage> ImportOhosVideoVulkan(
    gpu::VulkanDeviceQueue* queue,
    gfx::GpuMemoryBufferHandle handle,
    const gfx::Size& size,
    const gfx::ColorSpace& color_space) {
  if (!CanImportOhosVideoVulkan(queue) || handle.type != gfx::NATIVE_PIXMAP)
    return nullptr;
  const auto& prefix = handle.native_pixmap_handle().ohos_buffer_prefix;
  if (prefix.size() != 14)
    return nullptr;
  viz::SharedImageFormat format;
  if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_YCBCR_P010)
    format = viz::MultiPlaneFormat::kP010;
  else if (prefix[8] == NATIVEBUFFER_PIXEL_FMT_YCBCR_420_SP)
    format = viz::MultiPlaneFormat::kNV12;
  else
    return nullptr;
  format.SetPrefersExternalSampler();
  auto pixmap = ImportOhosVideoNativePixmap(
      size, format, std::move(handle).native_pixmap_handle());
  return ImportOhosVideoVulkan(queue, std::move(pixmap), color_space);
}

std::unique_ptr<gpu::VulkanImage> ImportOhosVideoVulkan(
    gpu::VulkanDeviceQueue* queue,
    scoped_refptr<gfx::NativePixmap> pixmap,
    const gfx::ColorSpace& color_space) {
  if (!CanImportOhosVideoVulkan(queue) || !pixmap ||
      !GetOhosVideoNativePixmapId(*pixmap).has_value())
    return nullptr;
  auto format = pixmap->GetSharedImageFormat();
  if (!format.PrefersExternalSampler())
    return nullptr;
  format.ClearPrefersExternalSampler();
  if (format != viz::MultiPlaneFormat::kP010 &&
      format != viz::MultiPlaneFormat::kNV12)
    return nullptr;
  const bool p010 = format == viz::MultiPlaneFormat::kP010;
  const VkFormat expected_format =
      p010 ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
           : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  const auto size = pixmap->GetBufferSize();
  if (size.IsEmpty() || size.width() > 8192 || size.height() > 8192)
    return nullptr;
  auto* native = static_cast<OH_NativeBuffer*>(GetOhosNativeBuffer(*pixmap));
  if (!native)
    return nullptr;
  OH_NativeBuffer_Config config{};
  OH_NativeBuffer_GetConfig(native, &config);
  const int expected_native_format = p010 ? NATIVEBUFFER_PIXEL_FMT_YCBCR_P010
                                         : NATIVEBUFFER_PIXEL_FMT_YCBCR_420_SP;
  if (config.width != size.width() || config.height != size.height() ||
      config.format != expected_native_format)
    return nullptr;
  const VkDevice device = queue->GetVulkanDevice();
  if (auto cache_key = MakeOhosVideoVulkanCacheKey(*pixmap, color_space)) {
    if (auto cached = OhosVideoVulkanCache::Get().Take(device, *cache_key)) {
      cached->set_queue_family_index(VK_QUEUE_FAMILY_FOREIGN_EXT);
      cached->set_native_pixmap(std::move(pixmap));
      return cached;
    }
  }
  VkNativeBufferFormatPropertiesOHOS native_format{
      VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
  VkNativeBufferPropertiesOHOS properties{
      VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
  properties.pNext = &native_format;
  VkResult result = GetQuery(device)(device, native, &properties);
  if (result != VK_SUCCESS || !properties.memoryTypeBits ||
      !properties.allocationSize ||
      properties.allocationSize > 128 * 1024 * 1024 ||
      !(native_format.formatFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
    LOG(ERROR) << "OHOS video Vulkan: native properties rejected " << result;
    return nullptr;
  }
  // Dawn's standalone logging sink is not forwarded by the OHOS GPU process.
  // Record the driver's native-buffer sampling contract through Chromium's
  // existing process log, once per NV12/P010 format (never once per frame).
  static std::atomic<uint32_t> logged_formats{0};
  const uint32_t log_bit = p010 ? 2u : 1u;
  if (!(logged_formats.fetch_or(log_bit, std::memory_order_relaxed) & log_bit)) {
    const auto& components = native_format.samplerYcbcrConversionComponents;
    LOG(WARNING) << "OHOS video Vulkan: YUV sampling properties native="
                 << config.format << " vk=" << native_format.format
                 << " external=" << native_format.externalFormat
                 << " model=" << native_format.suggestedYcbcrModel
                 << " range=" << native_format.suggestedYcbcrRange
                 << " chroma=" << native_format.suggestedXChromaOffset << ","
                 << native_format.suggestedYChromaOffset
                 << " components=" << components.r << "," << components.g
                 << "," << components.b << "," << components.a
                 << " features=" << native_format.formatFeatures;
  }
  // Reject arbitrary component swizzles that VulkanYCbCrInfo cannot represent.
  const auto& components = native_format.samplerYcbcrConversionComponents;
  if ((components.r != VK_COMPONENT_SWIZZLE_IDENTITY &&
       components.r != VK_COMPONENT_SWIZZLE_R) ||
      (components.g != VK_COMPONENT_SWIZZLE_IDENTITY &&
       components.g != VK_COMPONENT_SWIZZLE_G) ||
      (components.b != VK_COMPONENT_SWIZZLE_IDENTITY &&
       components.b != VK_COMPONENT_SWIZZLE_B) ||
      (components.a != VK_COMPONENT_SWIZZLE_IDENTITY &&
       components.a != VK_COMPONENT_SWIZZLE_A)) {
    LOG(ERROR) << "OHOS video Vulkan: unsupported component swizzle";
    return nullptr;
  }
  // Check the native allocation's actual precision before handing it to Skia.
  if (native_format.format != VK_FORMAT_UNDEFINED &&
      native_format.format != expected_format) {
    LOG(ERROR) << "OHOS video Vulkan: unexpected native format "
               << native_format.format << " expected " << expected_format;
    return nullptr;
  }
  // Prefer the concrete multiplanar format. External-only formats require
  // the OHOS external-format YCbCr conversion extension in Skia as well.
  VkExternalFormatOHOS external_format{VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_OHOS};
  if (native_format.format == VK_FORMAT_UNDEFINED) {
    if (!native_format.externalFormat)
      return nullptr;
    external_format.externalFormat = native_format.externalFormat;
  }
  VkExternalMemoryImageCreateInfo external{
      VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  external.handleTypes =
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
  external.pNext = external_format.externalFormat ? &external_format : nullptr;
  VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  create.pNext = &external;
  create.imageType = VK_IMAGE_TYPE_2D;
  create.format = native_format.format;
  create.extent = {static_cast<uint32_t>(size.width()),
                   static_cast<uint32_t>(size.height()), 1};
  create.mipLevels = create.arrayLayers = 1;
  create.samples = VK_SAMPLE_COUNT_1_BIT;
  create.tiling = VK_IMAGE_TILING_OPTIMAL;
  create.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
  if (create.format != VK_FORMAT_UNDEFINED) {
    if (native_format.formatFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)
      create.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (native_format.formatFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)
      create.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }
  create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image = VK_NULL_HANDLE;
  result = vkCreateImage(device, &create, nullptr, &image);
  if (result == VK_ERROR_INVALID_EXTERNAL_HANDLE ||
      result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
    external.handleTypes = 0x00002000;
    result = vkCreateImage(device, &create, nullptr, &image);
  }
  if (result != VK_SUCCESS) {
    LOG(ERROR) << "OHOS video Vulkan: create failed " << result
               << " format=" << native_format.format;
    return nullptr;
  }
  const std::optional<uint32_t> type =
      SelectNativeBufferMemoryType(queue, properties.memoryTypeBits);
  if (!type) {
    LOG(ERROR) << "OHOS video Vulkan: no valid memory type for bits 0x"
               << std::hex << properties.memoryTypeBits;
    vkDestroyImage(device, image, nullptr);
    return nullptr;
  }
  VkImportNativeBufferInfoOHOS import{
      VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS};
  import.buffer = native;
  VkMemoryDedicatedAllocateInfo dedicated{
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  dedicated.pNext = &import;
  dedicated.image = image;
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.pNext = &dedicated;
  allocate.allocationSize = properties.allocationSize;
  allocate.memoryTypeIndex = *type;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  result = vkAllocateMemory(device, &allocate, nullptr, &memory);
  if (result == VK_SUCCESS)
    result = vkBindImageMemory(device, image, memory, 0);
  if (result != VK_SUCCESS) {
    LOG(ERROR) << "OHOS video Vulkan: bind failed " << result;
    vkDestroyImage(device, image, nullptr);
    if (memory)
      vkFreeMemory(device, memory, nullptr);
    return nullptr;
  }
  auto imported = gpu::VulkanImage::Create(
      queue, image, memory, size, create.format, create.tiling,
      properties.allocationSize, *type, create.usage, 0);
  imported->set_queue_family_index(VK_QUEUE_FAMILY_FOREIGN_EXT);
  auto model = native_format.suggestedYcbcrModel;
  if (model < VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709 ||
      model > VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020) {
    model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709;
  }
  if (color_space.GetMatrixID() == gfx::ColorSpace::MatrixID::BT2020_NCL)
    model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020;
  else if (color_space.GetMatrixID() == gfx::ColorSpace::MatrixID::BT709)
    model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709;
  else if (color_space.GetMatrixID() == gfx::ColorSpace::MatrixID::SMPTE170M ||
           color_space.GetMatrixID() == gfx::ColorSpace::MatrixID::BT470BG)
    model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601;
  auto range = color_space.GetRangeID() == gfx::ColorSpace::RangeID::FULL
                   ? VK_SAMPLER_YCBCR_RANGE_ITU_FULL
                   : VK_SAMPLER_YCBCR_RANGE_ITU_NARROW;
  imported->set_ycbcr_info(gpu::VulkanYCbCrInfo(
      create.format, external_format.externalFormat, model, range,
      native_format.suggestedXChromaOffset,
      native_format.suggestedYChromaOffset, native_format.formatFeatures));
  imported->set_native_pixmap(std::move(pixmap));
  static bool logged = false;
  if (!logged) {
    logged = true;
    LOG(WARNING) << "OHOS video Vulkan: imported decoder buffer format="
                 << create.format
                 << " external=" << external_format.externalFormat
                 << " size=" << size.ToString();
  }
  return imported;
}
}  // namespace ui
