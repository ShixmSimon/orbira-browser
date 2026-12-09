#include "ui/ozone/platform/ohos/ozone_platform_ohos.h"

#include <memory>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/logging.h"
#include "base/process/fork_server_ohos.h"
#include "ui/base/cursor/cursor_factory.h"
#include "ui/display/types/native_display_delegate.h"
#include "ui/events/ozone/layout/keyboard_layout_engine_manager.h"
#include "ui/events/ozone/layout/stub/stub_keyboard_layout_engine.h"
#include "ui/ozone/common/bitmap_cursor_factory.h"
#include "ui/ozone/platform/ohos/ohos_clipboard.h"
#include "ui/ozone/platform/ohos/ohos_event_source.h"
#include "ui/ozone/platform/ohos/ohos_gpu_child_channel.h"
#include "ui/ozone/platform/ohos/ohos_input_method.h"
#include "ui/ozone/platform/ohos/ohos_native_pixmap.h"
#include "ui/ozone/platform/ohos/ohos_overlay_presenter.h"
#include "ui/ozone/platform/ohos/ohos_phone_gpu_channel.h"
#include "ui/ozone/platform/ohos/ohos_platform_window.h"
#include "ui/ozone/platform/ohos/ohos_screen.h"
#include "ui/ozone/platform/ohos/ohos_surface_factory.h"
#include "ui/ozone/public/gpu_platform_support_host.h"
#include "ui/ozone/public/input_controller.h"
#include "ui/ozone/public/overlay_manager_ozone.h"
#include "ui/ozone/public/ozone_platform.h"
#include "ui/ozone/public/stub_input_controller.h"
#include "ui/ozone/public/system_input_injector.h"
#include "ui/platform_window/platform_window_init_properties.h"

namespace ui {

namespace {

class OzonePlatformOhos : public OzonePlatform {
 public:
  OzonePlatformOhos() = default;
  ~OzonePlatformOhos() override = default;

  SurfaceFactoryOzone* GetSurfaceFactoryOzone() override {
    return surface_factory_.get();
  }
  OverlayManagerOzone* GetOverlayManager() override {
    return overlay_manager_.get();
  }
  CursorFactory* GetCursorFactory() override { return cursor_factory_.get(); }
  InputController* GetInputController() override {
    return input_controller_.get();
  }
  GpuPlatformSupportHost* GetGpuPlatformSupportHost() override {
    return gpu_platform_support_host_.get();
  }
  std::unique_ptr<SystemInputInjector> CreateSystemInputInjector() override {
    return nullptr;
  }
  std::unique_ptr<PlatformWindow> CreatePlatformWindow(
      PlatformWindowDelegate* delegate,
      PlatformWindowInitProperties properties) override {
    // Popups, menus and tooltips are top-level windows too: the shell hosts
    // each in its own XComponent, placed where Chromium put it. They used not
    // to wait for that surface, so the GPU thread found none, gave up, and
    // the XComponent the shell added a moment later stayed black -- an
    // autofill list showed as a black box.
    const bool anchored = properties.type == PlatformWindowType::kPopup ||
                          properties.type == PlatformWindowType::kMenu ||
                          properties.type == PlatformWindowType::kTooltip;
    // Owned browser/dialog windows still need their own surface. Their parent
    // identifies transient ownership, not permission to render into the
    // opener's native buffer while the child XComponent is being created.
    const bool expects_native_surface =
        anchored || properties.type == PlatformWindowType::kWindow;
    return std::make_unique<OhosPlatformWindow>(
        delegate, properties.bounds, expects_native_surface, anchored);
  }
  bool IsWindowCompositingSupported() const override { return true; }

  const PlatformRuntimeProperties& GetPlatformRuntimeProperties() override {
    thread_local PlatformRuntimeProperties properties;
    properties.supports_overlays =
        IsOhosPhoneGpuChild() &&
        base::CommandLine::ForCurrentProcess()->HasSwitch("ohos-video-overlays");
    properties.supports_native_pixmaps =
        !IsOhosPhoneGpuChild() &&
        !(base::CommandLine::ForCurrentProcess()->HasSwitch(
              base::internal::kOhosPhoneFork) &&
          !base::CommandLine::ForCurrentProcess()->HasSwitch("in-process-gpu"));
    return properties;
  }

  // Video frames the renderer writes and the GPU samples: ohos_native_pixmap.h.
  bool IsNativePixmapConfigSupported(viz::SharedImageFormat format,
                                     gfx::BufferUsage usage) const override {
    // Video frames only: renderers write them. RGBA and BGRA buffers are
    // WebGPU's, allocated in the GPU process.
    return !IsOhosPhoneGpuChild() &&
           !(base::CommandLine::ForCurrentProcess()->HasSwitch(
                 base::internal::kOhosPhoneFork) &&
             !base::CommandLine::ForCurrentProcess()->HasSwitch(
                 "in-process-gpu")) &&
           format.is_multi_plane() && IsOhosNativePixmapFormat(format) &&
           (usage == gfx::BufferUsage::GPU_READ_CPU_READ_WRITE ||
            usage == gfx::BufferUsage::SCANOUT_CPU_READ_WRITE);
  }
  PlatformClipboard* GetPlatformClipboard() override {
    if (!clipboard_) {
      clipboard_ = std::make_unique<OhosClipboard>();
    }
    return clipboard_.get();
  }
  std::unique_ptr<display::NativeDisplayDelegate> CreateNativeDisplayDelegate()
      override {
    return nullptr;
  }
  std::unique_ptr<PlatformScreen> CreateScreen() override {
    return std::make_unique<OhosScreen>();
  }
  void InitScreen(PlatformScreen* screen) override { (void)screen; }
  std::unique_ptr<InputMethod> CreateInputMethod(
      ImeKeyEventDispatcher* ime_key_event_dispatcher,
      gfx::AcceleratedWidget widget) override {
    return std::make_unique<OhosInputMethod>(ime_key_event_dispatcher, widget);
  }

  bool InitializeUI(const InitParams& params) override {
    (void)params;
    // How --type=gpu-process is started when the GPU is not in this
    // process. Harmless when it is: nothing asks.
    InstallOhosGpuChildLauncher();
    surface_factory_ = std::make_unique<OhosSurfaceFactory>(base::FilePath());
    if (!PlatformEventSource::GetInstance()) {
      platform_event_source_ = std::make_unique<OhosEventSource>();
    }
    keyboard_layout_engine_ = std::make_unique<StubKeyboardLayoutEngine>();
    KeyboardLayoutEngineManager::SetKeyboardLayoutEngine(
        keyboard_layout_engine_.get());

    overlay_manager_ = CreateOhosOverlayManager();
    input_controller_ = std::make_unique<StubInputController>();
    cursor_factory_ = std::make_unique<BitmapCursorFactory>();
    gpu_platform_support_host_.reset(CreateStubGpuPlatformSupportHost());
    return true;
  }

  void InitializeGPU(const InitParams& params) override {
    (void)params;
    // In a GPU process of its own, Chromium's log stopped reaching hilog
    // once Chromium had started there; this is the first point on the GPU
    // side that runs after that, and before anything it wants to hear from.
    if (IsOhosGpuChildProcess()) {
      AttachOhosGpuChildLogging();
    }
    if (!overlay_manager_)
      overlay_manager_ = CreateOhosOverlayManager();
    if (!surface_factory_) {
      surface_factory_ = std::make_unique<OhosSurfaceFactory>(base::FilePath());
    }
  }

 private:
  std::unique_ptr<KeyboardLayoutEngine> keyboard_layout_engine_;
  std::unique_ptr<OhosSurfaceFactory> surface_factory_;
  std::unique_ptr<PlatformEventSource> platform_event_source_;
  std::unique_ptr<CursorFactory> cursor_factory_;
  std::unique_ptr<InputController> input_controller_;
  std::unique_ptr<GpuPlatformSupportHost> gpu_platform_support_host_;
  std::unique_ptr<OverlayManagerOzone> overlay_manager_;
  std::unique_ptr<OhosClipboard> clipboard_;
};

}  // namespace

OzonePlatform* CreateOzonePlatformOhos() {
  return new OzonePlatformOhos();
}

gfx::ClientNativePixmapFactory* CreateClientNativePixmapFactoryOhos() {
  return CreateOhosClientNativePixmapFactory().release();
}

}  // namespace ui
