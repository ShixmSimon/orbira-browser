// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef UI_OZONE_PLATFORM_OHOS_OHOS_PHONE_GPU_SHARED_BUFFER_H_
#define UI_OZONE_PLATFORM_OHOS_OHOS_PHONE_GPU_SHARED_BUFFER_H_
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include "ui/ozone/platform/ohos/ohos_buffer_color_policy.h"
#include "ui/ozone/platform/ohos/ohos_phone_gpu_shared_transport.h"

struct OH_NativeBuffer;
namespace ui::phone_gpu {
// Browser only, BEFORE StartOhosForkServer; never initializes EGL.
bool PrepareSharedBufferAllocator();
bool SharedBufferAllocatorReady();
// Browser only. Allocates an offscreen GPU image and exports owned parcel FDs.
// The reply holds the allocation alive without a Surface queue lease or a CPU
// mapping; the importing process owns its native reference after receipt.
bool AllocateSharedImage(uint32_t width,
                         uint32_t height,
                         uint32_t native_format,
                         SharedMessage* response);
// Exports an existing offscreen allocation without copying pixels. The caller
// supplies a kImage packet's dimensions/format/sequence; message owns its FDs.
bool ExportSharedImage(OH_NativeBuffer* native, SharedMessage* message);
// Reconstructs only the verified parcel schema; owns a native reference on
// success.
OH_NativeBuffer* ImportSharedBuffer(const SharedMessage& message);
// Single-threaded per-window cache tracking applied NativeWindowHandleOpt
// settings, per-buffer OH_NativeBuffer_GetSeqNum() color tags, and previously
// exported seqNums. Holds native references to active windows and must be
// invalidated on OH_NativeWindow_CleanCache, resize, or lease detachment.
class SharedBufferWindowCache {
 public:
  SharedBufferWindowCache() = default;
  ~SharedBufferWindowCache();
  SharedBufferWindowCache(const SharedBufferWindowCache&) = delete;
  SharedBufferWindowCache& operator=(const SharedBufferWindowCache&) = delete;

  bool MatchesConfig(void* window,
                     int32_t format,
                     uint64_t usage,
                     uint32_t width,
                     uint32_t height) const;
  void RecordConfig(void* window,
                    uint64_t widget,
                    int32_t format,
                    uint64_t usage,
                    uint32_t width,
                    uint32_t height,
                    uint32_t queue_size = 0);
  uint32_t QueueSize(void* window) const;
  bool HasColor(void* window, uint32_t seq, const OhosOutputColor& color) const;
  void RecordColor(void* window, uint32_t seq, const OhosOutputColor& color);
  bool IsExported(void* window, uint32_t seq) const;
  void MarkExported(void* window, uint32_t seq);
  void InvalidateWindow(void* window);
  void Prune();
  void Reset();

 private:
  struct Entry {
    uint64_t widget = 0;
    bool configured = false;
    int32_t format = 0;
    uint64_t usage = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t queue_size = 0;
    std::map<uint32_t, OhosOutputColor> colors;
    std::set<uint32_t> exported;
  };
  std::map<void*, Entry> windows_;
};
// Browser receiver only, serialized by its presentation lock. Owns references
// to HDR-tagged queues until clean; Reset runs after outstanding leases retire.
class SharedBufferColorState {
 public:
  SharedBufferColorState() = default;
  ~SharedBufferColorState();
  SharedBufferColorState(const SharedBufferColorState&) = delete;
  SharedBufferColorState& operator=(const SharedBufferColorState&) = delete;
  bool Prepare(void* window,
               uint64_t widget,
               const OhosOutputColor& color,
               bool idle,
               bool* cleaned_cache = nullptr);
  void Prune();
  void Reset();

 private:
  struct WindowState {
    uint64_t widget;
    OhosHdrBufferState color;
  };
  std::map<void*, WindowState> windows_;
};
class SharedBufferLease {
 public:
  SharedBufferLease();
  ~SharedBufferLease();
  SharedBufferLease(const SharedBufferLease&) = delete;
  SharedBufferLease& operator=(const SharedBufferLease&) = delete;
  enum class AcquireResult { kAcquired, kUnavailable, kFailed };
  AcquireResult Acquire(void* window,
                        SharedMessage* message,
                        SharedBufferWindowCache* cache = nullptr,
                        const uint32_t* client_cached_keys = nullptr,
                        size_t client_cached_key_count = 0,
                        bool allow_cached_reply = false);
  // In-process acquisition for Pad/PC Graphite: avoids IPC parcel serialization
  // and returns an owned OH_NativeBuffer reference when provided.
  AcquireResult AcquireLocal(void* window,
                             SharedMessage* message,
                             SharedBufferWindowCache* cache,
                             OH_NativeBuffer** out_native,
                             uint64_t* out_allocation_bytes);
  // Consumes completion_fd. Flush failure does not return an in-flight buffer
  // to the queue; a disconnected lease is detached instead.
  bool Present(int completion_fd,
               bool* disconnected = nullptr,
               const DamageRect* damage = nullptr);
  void CancelBeforeDrawing();
  void* window() const { return window_; }

 private:
  void* window_ = nullptr;
  void* buffer_ = nullptr;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  bool resolved_ = false;
};
}  // namespace ui::phone_gpu
#endif
