// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef UI_OZONE_PLATFORM_OHOS_OHOS_OUTPUT_COLOR_CONFIG_H_
#define UI_OZONE_PLATFORM_OHOS_OHOS_OUTPUT_COLOR_CONFIG_H_
#include <optional>
#include "base/functional/callback.h"
#include "base/time/time.h"
#include "ui/gfx/display_color_spaces.h"
#include "ui/ozone/platform/ohos/ohos_display_brightness.h"
#include "ui/ozone/platform/ohos/ohos_output_color.h"
#include "ui/gfx/native_ui_types.h"
struct OH_NativeBuffer;
struct NativeWindow;
typedef struct NativeWindow OHNativeWindow;
namespace ui {
inline constexpr char kOhosGraphiteFailedMarker[] = "GpuGraphiteFailed";
bool OhosGraphiteFailed();
void NoteOhosGraphiteFailure(const char* reason);
// Browser-side state, populated before ChromeMain and updated by ArkTS events.
void UpdateOhosDisplayBrightness(
    std::optional<OhosDisplayBrightness> brightness);
std::optional<OhosDisplayBrightness> GetOhosDisplayBrightness();
void SetOhosDisplayBrightnessChangedCallback(base::RepeatingClosure callback);
void ApplyOhosDisplayBrightness(gfx::DisplayColorSpaces& spaces);
// Browser-only capability, set after the current GPU imports an HDR probe.
// Reset on color/Vulkan failure or replacement of that GPU generation.
void SetOhosVerifiedPhoneHdrOutput(bool available);
bool HasOhosVerifiedPhoneHdrOutput();
void SetOhosVerifiedPhoneP3Output(bool available);
bool HasOhosVerifiedPhoneP3Output();
// Browser-side ordinary WSI capabilities, scoped to live opaque outputs.
// The native-child channel validates its GPU generation before updating these.
void SetOhosVerifiedWsiOutput(gfx::AcceleratedWidget widget, bool hdr, bool p3);
void ResetOhosVerifiedWsiOutputs();
bool HasOhosVerifiedWsiHdrOutput();
bool HasOhosVerifiedWsiP3Output();
// Independent of the primary framebuffer's color: the allowlisted native RS
// delegate can display original P010 PQ video beneath an SDR webpage primary.
void SetOhosVerifiedOverlayOutput(gfx::AcceleratedWidget widget, bool hdr);
void ResetOhosVerifiedOverlayOutputs();
bool HasOhosVerifiedOverlayHdrOutput();
// GPU-sequence-only hook for shared GL framebuffers. Initialize before Viz
// copies capabilities, while the GL context is current. Unregister on Destroy.
class OhosGlOutputColorClient {
 public:
  virtual void InitializeOutputColor(bool requires_alpha) = 0;
  virtual void SetReshapeOutputColor(const OhosOutputColor& color) = 0;
 protected:
  virtual ~OhosGlOutputColorClient() = default;
};
void RegisterOhosGlOutputColorClient(const void* surface,
                                   OhosGlOutputColorClient* client);
void InitializeOhosGlOutputColor(const void* surface, bool requires_alpha);
void SetOhosGlReshapeOutputColor(const void* surface, const OhosOutputColor& color);
// GPU-local capabilities of live native EGL and phone shared GL outputs.
// Keyed by GLSurface address so transparent popups keep their own SDR contract.
void SetOhosEglOutputColorSpaces(
    const void* surface, std::optional<gfx::DisplayColorSpaces> spaces);
std::optional<gfx::DisplayColorSpaces> GetOhosEglOutputColorSpaces(
    const void* surface);
// A recreated EGL swapchain gets new buffers. Explicitly restore native SDR
// tags before it allocates them, so former HDR metadata is not reused.
bool SetOhosWindowOutputColor(OHNativeWindow* window,
                              const OhosOutputColor& color);
// Browser-side display-service query; never called from a fork GPU.
bool OhosSingleDisplaySupportsP3();
bool OhosDynamicOutputLuminance();
inline constexpr char kOhosOutputColorFailedMarker[] = "GpuOutputColorFailed";
// Desired mode only. Output devices must validate an actual allocation before
// publishing it through their per-output capabilities and browser screen info.
OhosOutputColor GetOhosRequestedOutputColor();
// Phone fork GPU queries are brokered by the browser. Other processes retain
// the native display-service path. Details are logged only for startup probes.
bool OhosSingleDisplaySupportsHdr10(uint64_t* display_id = nullptr,
                                    bool log_details = false);
bool OhosSingleDisplaySupportsHlg(uint64_t* display_id = nullptr,
                                  bool log_details = false);
// Poll at most once a second while drawing; hotplug revokes HDR on the next
// check. Display-manager IPC is not added to every 120 Hz frame.
class OhosHdrDisplayGuard {
 public:
  bool Validate(bool hlg = false);

 private:
  std::optional<uint64_t> display_id_;
  base::TimeTicks checked_;
  bool checked_hlg_ = false;
  bool valid_ = false;
};
gfx::DisplayColorSpaces MakeOhosOutputColorSpaces(const OhosOutputColor& color);
bool SetOhosBufferOutputColor(OH_NativeBuffer* buffer,
                              const OhosOutputColor& color);
bool OhosOutputColorFailed();
void NoteOhosOutputColorFailure(const char* reason);
}  // namespace ui
#endif
