// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef UI_OZONE_PLATFORM_OHOS_OHOS_PHONE_GPU_CHANNEL_H_
#define UI_OZONE_PLATFORM_OHOS_OHOS_PHONE_GPU_CHANNEL_H_

#include <string>
#include <utility>
#include <vector>

#include "base/files/scoped_file.h"
#include "base/process/process_handle.h"
#include "base/time/time.h"
#include "ui/ozone/platform/ohos/ohos_phone_gpu_shared_transport.h"
#include "ui/ozone/platform/ohos/ohos_phone_gpu_transport.h"

namespace ui {
base::ProcessId LaunchOhosPhoneGpuChild(
    const std::string& params,
    const std::vector<std::pair<int, int>>& fds);
bool OhosPhoneGpuHasPresented();
// Phone GPU only. A failed Vulkan generation stays on GL until app restart.
bool AllowOhosPhoneVulkan();
// Phone GPU only. True only when the phone GPU child is up AND the user has
// not turned Vulkan off from settings (--ohos-disable-vulkan). This is the
// single gate for creating the phone Vulkan output device / implementation;
// IsOhosPhoneGpuChild() alone is no longer enough once a settings toggle
// exists that can disable Vulkan to work around frame drops on some phones.
bool IsOhosPhoneVulkanEnabled();
// Registers Graphite separately so a failed Dawn generation preserves Ganesh.
bool AllowOhosPhoneGraphite();
// GL color negotiation is independent of a failed Vulkan backend.
bool AllowOhosPhoneGlColor();
void ReportOhosPhoneVulkanFailure();
void ReportOhosPhoneOutputColorFailure();
bool ReportOhosPhoneOutputColorReady(uint64_t widget,
                                  const OhosOutputColor& color,
                                  uint64_t color_generation);
// The browser owns the display-service connection. Never initialize or reuse
// that service's Binder client in the forked GPU process.
bool QueryOhosPhoneHdrDisplay(uint64_t* display_id, bool hlg = false);
bool ProbeOhosPhoneOutputColor(uint64_t widget,
                               const OhosOutputColor& color,
                               phone_gpu::SharedMessage* response);
bool AcquireOhosPhoneGpuBuffer(phone_gpu::Frame frame,
                               phone_gpu::SharedMessage* response,
                               const OhosOutputColor& color = {},
                               uint64_t color_generation = 0,
                               const uint32_t* cached_keys = nullptr,
                               size_t cached_key_count = 0);
// Takes ownership of completion_fd; -1 is an already-complete frame.
phone_gpu::Result PresentOhosPhoneGpuBuffer(
    uint64_t widget,
    uint64_t lease,
    int completion_fd,
    const OhosOutputColor& color = {},
    uint64_t color_generation = 0,
    const phone_gpu::DamageRect* damage = nullptr);
void DiscardOhosPhoneGpuBuffer(uint64_t widget, uint64_t lease);
bool CancelOhosPhoneGpuBuffer(uint64_t widget, uint64_t lease);
bool GetOhosPhoneGpuTiming(uint64_t widget,
                           base::TimeTicks* timebase,
                           base::TimeDelta* interval);
void SetOhosPhoneGpuFrameInterval(uint64_t widget, base::TimeDelta interval);
// Takes a copy above the inherited FD high-water mark. Call before ChromeMain.
bool InitializeOhosPhoneGpuChild(int received_fd);
bool IsOhosPhoneGpuChild();
base::ScopedFD OpenOhosPhoneOverlayChannel(uint64_t widget);
bool ReportOhosPhoneOverlayPresented(uint64_t widget);
int OhosPhoneGpuMinimumBufferFd();
// Offscreen RGBA/BGRA allocation is brokered by the browser. No window or
// display color state is consulted, and no pixels cross this channel.
bool AllocateOhosPhoneGpuImage(uint32_t width,
                               uint32_t height,
                               uint32_t native_format,
                               phone_gpu::SharedMessage* response);
phone_gpu::Result SubmitOhosPhoneGpuFrame(phone_gpu::Frame frame,
                                          int buffer_fd);
}  // namespace ui
#endif
