// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/ohos/aura_shell_runtime_bridge.h"

#include "chrome/browser/devtools/devtools_window.h"
#include "chrome/browser/ui/ohos/shell_accessibility_ohos.h"
#include "chrome/browser/ui/ohos/device_authenticator_ohos.h"
#include "chrome/browser/ui/ohos/screen_orientation_delegate_ohos.h"
#include "chrome/browser/ui/ohos/shell_permission_prompt_ohos.h"
#include "chrome/browser/ui/ohos/shell_context_menu_image_ohos.h"
#include "chrome/browser/ui/ohos/shell_drag_drop_ohos.h"
#include "chrome/browser/ui/ohos/shell_extensions_ohos.h"
#include "chrome/browser/ui/ohos/shell_extension_updates_ohos.h"
#include "chrome/browser/ui/ohos/shell_page_position_ohos.h"
#include "chrome/browser/ui/ohos/shell_store_user_agent_ohos.h"
#include "chrome/browser/ui/ohos/shell_tab_groups_ohos.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/views/overlay/video_overlay_window_views.h"
#include "content/public/browser/video_picture_in_picture_window_controller.h"
#include "chrome/browser/ui/tabs/tab_group_model.h"
#include "components/tabs/public/tab_group.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/self_deleting.h"
#include "base/no_destructor.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_split.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/values.h"
#include "cc/input/browser_controls_offset_tag_modifications.h"
#include "cc/input/browser_controls_state.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/lifetime/application_lifetime.h"
#include "chrome/browser/performance_manager/public/background_tab_loading_policy.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/ohos/adblock/adblock.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/sessions/exit_type_service.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/sessions/session_service.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/ui/browser_tabrestore.h"
#include "components/sessions/core/command_storage_read_status.h"
#include "components/sessions/core/session_service_commands.h"
#include "components/sessions/core/session_types.h"
#include "chrome/browser/sessions/tab_restore_service_factory.h"
#include "components/sessions/core/tab_restore_service.h"
#include "components/sessions/core/tab_restore_service_observer.h"
#include "base/base64.h"
#include "base/strings/stringprintf.h"
#include "base/system/sys_info.h"
#include "base/scoped_observation.h"
#include "chrome/browser/extensions/extension_action_runner.h"
#include "chrome/browser/ui/toolbar/toolbar_actions_model.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_action_icon_factory.h"
#include "chrome/browser/extensions/chrome_zipfile_installer.h"
#include "chrome/browser/extensions/extension_install_prompt.h"
#include "extensions/browser/crx_installer.h"
#include "extensions/browser/extension_file_task_runner.h"
#include "extensions/browser/extension_registrar.h"
#include "extensions/browser/zipfile_installer.h"
#include "extensions/browser/install/crx_install_error.h"
#include "extensions/browser/install/sandboxed_unpacker_failure_reason.h"
#include "extensions/browser/install_prompt_data.h"
#include "chrome/browser/extensions/extension_view_host.h"
#include "chrome/browser/extensions/extension_view_host_factory.h"
#include "chrome/browser/ui/views/extensions/extension_popup.h"
#include "chrome/browser/ui/extensions/extension_popup_types.h"
#include "base/strings/strcat.h"
#include "ui/views/bubble/bubble_border.h"
#include "ui/views/widget/widget_observer.h"
#include "skia/ext/image_operations.h"
#include "base/containers/lru_cache.h"
#include "chrome/browser/dom_distiller/tab_utils.h"
#include "ui/gfx/codec/png_codec.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "base/strings/stringprintf.h"
#include "components/dom_distiller/content/browser/distillability_driver.h"
#include "components/dom_distiller/content/browser/distillable_page_utils.h"
#include "components/dom_distiller/core/url_constants.h"
#include "components/dom_distiller/core/url_utils.h"
#include "components/sessions/core/tab_restore_types.h"
#include "components/zoom/zoom_controller.h"
#include "components/zoom/zoom_observer.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "components/payments/mojom/payment_request_data.mojom.h"
#include "content/public/browser/ohos_contacts_picker.h"
#include "content/public/browser/ohos_popup_menu.h"
#include "services/device/public/mojom/nfc.mojom.h"
#include "content/public/browser/ohos_speech_recognizer.h"
#include "media/mojo/mojom/speech_recognition_error_code.mojom.h"
#include "third_party/blink/public/mojom/contacts/contacts_manager.mojom.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/choosers/date_time_chooser.mojom.h"
#include "third_party/blink/public/mojom/choosers/popup_menu.mojom.h"
#include "third_party/blink/public/mojom/webshare/share_error.mojom.h"
#include "ui/base/ime/text_input_type.h"
#include "third_party/blink/public/mojom/webshare/webshare.mojom.h"
#include "chrome/browser/permissions/system/system_permission_common.h"
#include "chrome/browser/permissions/system/system_permission_settings_ohos.h"
#include "chrome/browser/ui/ohos/shell_context_menu_ohos.h"
#include "chrome/browser/ui/ohos/shell_downloads_ohos.h"
#include "chrome/browser/ui/ohos/shell_services_ohos.h"
#include "chrome/browser/ui/ohos/system_geolocation_source_ohos.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#include "services/device/public/cpp/geolocation/location_system_permission_status.h"
#include "components/content_settings/core/browser/content_settings_observer.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "chrome/browser/ui/zoom/chrome_zoom_level_prefs.h"
#include "components/ohos_system_service/system_service_ohos.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/embedder_support/user_agent_utils.h"
#include "components/sessions/content/session_tab_helper.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "chrome/common/chrome_switches.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "chrome/browser/printing/print_view_manager.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_features.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/exclusive_access/exclusive_access_manager.h"
#include "chrome/browser/ui/exclusive_access/fullscreen_controller.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/side_panel/side_panel_entry_id.h"
#include "chrome/browser/ui/side_panel/side_panel_ui.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/side_panel/side_panel.h"
#include "chrome/browser/ui/views/toolbar/app_menu.h"
#include "chrome/browser/ui/web_applications/app_browser_controller.h"
#include "chrome/browser/ui/web_applications/web_app_menu_model.h"
#include "chrome/browser/web_applications/web_app_command_scheduler.h"
#include "components/webapps/browser/installable/installable_metrics.h"
#include "components/webapps/browser/uninstall_result_code.h"
#include "chrome/browser/web_applications/web_app_icon_manager.h"
#include "chrome/browser/web_applications/web_app_provider.h"
#include "chrome/browser/web_applications/web_app_registrar.h"
#include "chrome/browser/ui/web_applications/web_app_dialog_utils.h"  // nogncheck
#include "base/scoped_multi_source_observation.h"
#include "components/find_in_page/find_notification_details.h"
#include "components/find_in_page/find_result_observer.h"
#include "components/find_in_page/find_tab_helper.h"
#include "components/find_in_page/find_types.h"
#include "components/printing/browser/print_to_pdf/pdf_print_result.h"
#include "components/printing/browser/print_to_pdf/pdf_print_utils.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/media_capture_devices.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "base/trace_event/trace_event.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/overscroll_configuration.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/document_service.h"
#include "content/public/browser/render_frame_host.h"
#include "services/metrics/public/cpp/ukm_source_id.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "content/public/common/content_switches.h"
#include "content/public/common/referrer.h"
#include "content/public/renderer/render_thread.h"
#include "skia/ext/font_utils.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/base_window.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/models/button_menu_item_model.h"
#include "ui/base/models/menu_model.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/pointer/touch_ui_controller.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/window_open_disposition.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/native_theme/native_theme.h"
#include "ui/gfx/animation/tween.h"
#include "ui/ozone/platform/ohos/ohos_event_source.h"
#include "ui/ozone/platform/ohos/ohos_native_window_registry.h"
#include "ui/shell_dialogs/select_file_dialog_ohos.h"
#include "ui/views/controls/menu/menu_runner.h"
#include "ui/views/focus/focus_manager.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/views/background.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "base/strings/escape.h"
#include "build/build_config.h"
#include "url/url_constants.h"

namespace chrome::ohos {

// The shell's own pickers, defined with BindAuraShellDateTimeChooser below.
//
// How many are open. The shell shows them as ArkUI dialogs in the same
// window, which takes focus from the engine's component: passed on, that
// blur made Blink take the <select> or date input's request back the moment
// the picker appeared, and the answer found nothing to go to. While one is
// open, losing focus is not passed on. Read from the shell's thread.
std::atomic<int> g_open_shell_pickers{0};
void CompleteShellDateTimePicker(const base::DictValue& command);
void CompleteShellSelectPopup(const base::DictValue& command);
void CompleteShellContactsPicker(const base::DictValue& command);
void ForwardShellNfcCommand(std::string_view name,
                            const base::DictValue& command);
void LaunchShellWebApp(const base::DictValue& command);
void ListShellWebApps(gfx::AcceleratedWidget widget,
                      const base::DictValue& command);
void UninstallShellWebApp(gfx::AcceleratedWidget widget,
                          const base::DictValue& command);
void ExportShellWebAppIcon(gfx::AcceleratedWidget widget,
                           const base::DictValue& command);
void ForwardShellSpeechEvent(const base::DictValue& command);
void StartShellSpeechRecognition(int session_id,
                                 content::GlobalRenderFrameHostId frame,
                                 const std::string& language,
                                 bool continuous,
                                 bool interim_results);
void ShowShellContactsPicker(
    content::RenderFrameHost* frame,
    bool multiple,
    bool include_names,
    bool include_emails,
    bool include_tel,
    bool include_addresses,
    bool include_icons,
    base::OnceCallback<
        void(std::optional<std::vector<blink::mojom::ContactInfoPtr>>)> done);
void ShowShellSelectPopup(
    content::RenderFrameHost* frame,
    mojo::PendingRemote<blink::mojom::PopupMenuClient> client,
    int32_t selected_item,
    std::vector<blink::mojom::MenuItemPtr> items,
    bool allow_multiple_selection);


// Defined further down, past this namespace: the settings switch that says
// who draws the browser, as opposed to the screen changing shape.
void SetAuraShellBrowserChrome(const std::string& mode);

namespace {

// A windowless runtime has no browser window to keep the process alive.
std::unique_ptr<ScopedKeepAlive>& WindowlessKeepAlive() {
  static base::NoDestructor<std::unique_ptr<ScopedKeepAlive>> keep_alive;
  return *keep_alive;
}

}  // namespace
namespace {

// Attaches a desktop-site TabStateWatcher to a WebContents; forward-declared
// here so the browser-state snapshot loop below can call it before its
// definition further down.
void WatchTabState(content::WebContents* contents);

constexpr int kMaxBrowserLookupAttempts = 50;
constexpr base::TimeDelta kBrowserLookupDelay = base::Milliseconds(100);
constexpr base::TimeDelta kThemeFontRendererRestartDelay =
    base::Milliseconds(250);
// The browser state is rebuilt on events; this poll only catches what no
// event reported, and stops while the app is in the background.
constexpr base::TimeDelta kBrowserStatePollInterval = base::Seconds(2);
// Enough for a shell's startup burst; anything past it is dropped and logged.
constexpr size_t kMaxPendingCommands = 64;

struct RuntimeBridgeState {
  base::Lock lock;
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner GUARDED_BY(lock);
  // Commands the shell sent before Chromium's UI thread was up -- the shell
  // starts talking as its page appears, which is earlier -- run once it is.
  std::vector<std::pair<gfx::AcceleratedWidget, base::DictValue>>
      pending_commands GUARDED_BY(lock);
  std::optional<GURL> pending_url GUARDED_BY(lock);
  std::optional<std::string> pending_theme_font_id GUARDED_BY(lock);
  std::optional<std::string> requested_theme_font_id GUARDED_BY(lock);
  std::string ui_family GUARDED_BY(lock) = "mobile_phone";
  bool free_window_mode GUARDED_BY(lock) = false;
  std::string color_scheme GUARDED_BY(lock) = "light";
  std::string print_output_directory GUARDED_BY(lock);
  AuraShellBrowserStateCallback browser_state_callback GUARDED_BY(lock);
  AuraShellDefaultBrowserStateCallback default_browser_state_callback
      GUARDED_BY(lock);
  std::optional<bool> is_default_browser GUARDED_BY(lock);
  bool huawei_wallet_available GUARDED_BY(lock) = false;
  std::map<gfx::AcceleratedWidget, std::string> last_browser_state_json
      GUARDED_BY(lock);
  std::map<gfx::AcceleratedWidget, std::string> activation_target_signature
      GUARDED_BY(lock);
  std::map<gfx::AcceleratedWidget, int> activation_epoch GUARDED_BY(lock);
  uint64_t browser_generation GUARDED_BY(lock) = 0;
  bool app_visible GUARDED_BY(lock) = true;
  bool app_focused GUARDED_BY(lock) = true;
  bool app_focus_applied GUARDED_BY(lock) = false;
  std::map<gfx::AcceleratedWidget, bool> window_visibility GUARDED_BY(lock);
  std::map<gfx::AcceleratedWidget, bool> window_focus GUARDED_BY(lock);
  std::set<gfx::AcceleratedWidget> observed_browser_widgets GUARDED_BY(lock);
  // Whether the page in each window was fullscreen at the last poll, so a
  // change is reported once. See IsPageFullscreen().
  std::map<gfx::AcceleratedWidget, bool> page_fullscreen GUARDED_BY(lock);
  // How much of the bottom of each window's page the shell covers with its
  // own floating bar, in DIP. See ApplyViewportInsets().
  std::map<gfx::AcceleratedWidget, int> viewport_bottom_inset GUARDED_BY(lock);
  struct BrowserControlsMetrics {
    int top_height = 0;
    int top_min_height = 0;
    int bottom_height = 0;
    float last_shown_ratio = -1.0f;
  };
  // Per-window shell bar metrics, in DIP, keyed by browser widget so one
  // window's shell chrome never bleeds into secondary/incognito/PWA windows.
  std::map<gfx::AcceleratedWidget, BrowserControlsMetrics> browser_controls
      GUARDED_BY(lock);
  // The last page each window's controls were shown for, by the navigation
  // entry's unique id: a new page starts with both bars showing.
  std::map<gfx::AcceleratedWidget, int> controls_shown_for_entry
      GUARDED_BY(lock);
  // The view each window last had its controls shown on. Compared, never
  // dereferenced: it tells the poll that a different view is now current -- a
  // tab switch, or a navigation that swapped in a new renderer, which starts
  // over with the renderer's default constraints.
  std::map<gfx::AcceleratedWidget, uintptr_t> controls_shown_for
      GUARDED_BY(lock);
  // Until this time, a ratio that drops is the fresh renderer settling, not
  // the reader scrolling: following it pulled the shell's top bar up for a
  // moment on every load and refresh (the "bar jumps" report, 2026-10-21).
  base::TimeTicks controls_ratio_hold_until GUARDED_BY(lock);
  bool pending_shutdown GUARDED_BY(lock) = false;

  BrowserControlsMetrics GetControlsLocked(gfx::AcceleratedWidget widget) const
      EXCLUSIVE_LOCKS_REQUIRED(lock) {
    if (auto it = browser_controls.find(widget); it != browser_controls.end()) {
      return it->second;
    }
    if (widget == gfx::kNullAcceleratedWidget) {
      if (browser_controls.size() == 1) {
        return browser_controls.begin()->second;
      }
      return {};
    }
    if (ui::IsOhosPrimaryLogicalWindow(widget)) {
      if (auto it = browser_controls.find(gfx::kNullAcceleratedWidget);
          it != browser_controls.end()) {
        return it->second;
      }
    }
    return {};
  }

  bool IsCameraForeground() const EXCLUSIVE_LOCKS_REQUIRED(lock) {
    return app_visible &&
           (window_visibility.empty() ||
            std::ranges::any_of(window_visibility,
                               [](const auto& item) { return item.second; }));
  }
};

RuntimeBridgeState& GetState() {
  static base::NoDestructor<RuntimeBridgeState> state;
  return *state;
}

struct PwaMenuSession {
  int id = 0;
  gfx::AcceleratedWidget widget = gfx::kNullAcceleratedWidget;
  bool sheet = false;
  std::unique_ptr<WebAppMenuModel> model;
  // Keep the native menu after its model so destruction happens first.
  std::unique_ptr<AppMenu> popup;
};

std::map<int, std::unique_ptr<PwaMenuSession>>& GetPwaMenuSessions() {
  static base::NoDestructor<std::map<int, std::unique_ptr<PwaMenuSession>>>
      sessions;
  return *sessions;
}

int NextPwaMenuSessionId() {
  static int next_session_id = 1;
  if (next_session_id == std::numeric_limits<int>::max()) {
    next_session_id = 1;
  }
  return next_session_id++;
}

BrowserWindowInterface* GetActiveBrowser() {
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  return browsers ? browsers->GetLastActiveBrowser() : nullptr;
}

gfx::AcceleratedWidget GetBrowserWidget(BrowserWindowInterface* browser) {
  if (!browser) {
    return gfx::kNullAcceleratedWidget;
  }
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
      browser);
  views::Widget* widget = browser_view ? browser_view->GetWidget() : nullptr;
  aura::Window* native_window = widget ? widget->GetNativeWindow() : nullptr;
  return native_window && native_window->GetHost()
             ? native_window->GetHost()->GetAcceleratedWidget()
             : gfx::kNullAcceleratedWidget;
}

// Installed web apps have their own surface and no Lumie toolbar or dock.
bool IsWebAppBrowser(BrowserWindowInterface* browser) {
  return browser &&
         (browser->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
          browser->GetType() == BrowserWindowInterface::Type::TYPE_APP_POPUP);
}

// A desktop shortcut identifies the installed window, even before its first tab
// is inserted and after its page navigates outside the app's scope.
void PopulateWebAppIdentity(BrowserWindowInterface* browser,
                            AuraShellWindowMetadata& metadata) {
  metadata.is_pwa = IsWebAppBrowser(browser);
  if (!metadata.is_pwa) {
    return;
  }
  const auto* controller = web_app::AppBrowserController::From(browser);
  if (!controller) {
    return;
  }
  metadata.app_id = controller->app_id();
  auto* provider = web_app::WebAppProvider::GetForWebApps(browser->GetProfile());
  if (provider && provider->on_registry_ready().is_signaled()) {
    metadata.start_url =
        provider->registrar_unsafe().GetAppStartUrl(metadata.app_id).spec();
  }
}

BrowserWindowInterface* FindBrowserForWidget(gfx::AcceleratedWidget widget) {
  if (widget == gfx::kNullAcceleratedWidget) {
    return GetActiveBrowser();
  }
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  BrowserWindowInterface* match = nullptr;
  if (browsers) {
    browsers->ForEach([widget, &match](BrowserWindowInterface* browser) {
      if (GetBrowserWidget(browser) == widget) {
        match = browser;
        return false;
      }
      return true;
    });
  }
  return match;
}

BrowserWindowInterface* FindBrowserForWebContents(
    content::WebContents* contents) {
  if (!contents) {
    return nullptr;
  }
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  BrowserWindowInterface* match = nullptr;
  if (browsers) {
    browsers->ForEach([contents, &match](BrowserWindowInterface* browser) {
      TabStripModel* tabs = browser->GetTabStripModel();
      if (tabs &&
          tabs->GetIndexOfWebContents(contents) != TabStripModel::kNoTab) {
        match = browser;
        return false;
      }
      return true;
    });
  }
  return match;
}

DevToolsWindow* DevToolsForBrowser(BrowserWindowInterface* browser) {
  TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
  return tabs ? DevToolsWindow::AsDevToolsWindow(tabs->GetActiveWebContents())
              : nullptr;
}

bool MoveWebPopupToTab(BrowserWindowInterface* popup) {
  if (!popup ||
      popup->GetType() != BrowserWindowInterface::Type::TYPE_POPUP) {
    return false;
  }
  TabStripModel* source = popup->GetTabStripModel();
  if (!source || source->count() != 1) {
    return false;
  }
  content::WebContents* contents = source->GetWebContentsAt(0);
  content::WebContents* opener = chrome::ohos::PageOpenerOf(contents);
  BrowserWindowInterface* destination = FindBrowserForWebContents(opener);
  auto usable = [popup](BrowserWindowInterface* candidate) {
    return candidate && candidate != popup &&
           candidate->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
           candidate->GetProfile() == popup->GetProfile();
  };
  if (!usable(destination)) {
    destination = nullptr;
    if (auto* browsers = GlobalBrowserCollection::GetInstance()) {
      browsers->ForEach([&](BrowserWindowInterface* candidate) {
        if (usable(candidate)) {
          destination = candidate;
          return false;
        }
        return true;
      });
    }
  }
  if (!destination || !destination->GetTabStripModel()) {
    return false;
  }
  TabStripModel* target = destination->GetTabStripModel();
  const int opener_index = target->GetIndexOfWebContents(opener);
  const int index = (opener_index == TabStripModel::kNoTab
                         ? target->active_index()
                         : opener_index) + 1;
  const auto group = chrome::ohos::GroupForPageOpenedFrom(target, opener);
  // Transfer the existing page, including its JS state and renderer opener.
  // Detaching the last tab closes the empty popup; never reload its URL.
  auto detached = source->DetachWebContentsAtForInsertion(0);
  const int inserted_index = target->InsertWebContentsAt(
      index, std::move(detached),
      AddTabTypes::ADD_ACTIVE | AddTabTypes::ADD_INHERIT_OPENER, group);
  if (opener_index != TabStripModel::kNoTab) {
    target->SetOpenerOfTabAt(inserted_index, target->GetTabAtIndex(opener_index));
  }
  chrome::ohos::RecordPageOpener(contents, opener);
  destination->GetWindow()->Show();
  destination->GetWindow()->Activate();
  LOG(WARNING) << "OHOS web popup moved to opener window as a tab";
  return true;
}

void DispatchRuntimeEvent(gfx::AcceleratedWidget widget,
                          base::DictValue event) {
  event.Set("version", 1);
  std::string event_json;
  if (!base::JSONWriter::Write(event, &event_json)) {
    // Silent until now: a reply that could not be written never reached
    // the shell, which waited for it until it timed out.
    const std::string* name = event.FindString("event");
    LOG(ERROR) << "OHOS Aura shell dropped an event it could not write: "
               << (name ? *name : std::string("?"));
    return;
  }

  AuraShellBrowserStateCallback callback;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    callback = state.browser_state_callback;
  }
  if (callback) {
    callback.Run(widget, event_json);
  }
}

// Reports find-in-page results to the shell's find bar: the match count and
// which one is active, for whichever tab the shell last searched in.
class FindResultRelay : public find_in_page::FindResultObserver {
 public:
  static FindResultRelay& Get() {
    static base::NoDestructor<FindResultRelay> relay;
    return *relay;
  }

  void Watch(find_in_page::FindTabHelper* helper) {
    if (helper && !observation_.IsObservingSource(helper)) {
      observation_.AddObservation(helper);
    }
  }

  void OnFindResultAvailable(content::WebContents* web_contents) override;

  void OnFindTabHelperDestroyed(find_in_page::FindTabHelper* helper) override {
    if (observation_.IsObservingSource(helper)) {
      observation_.RemoveObservation(helper);
    }
  }

 private:
  friend class base::NoDestructor<FindResultRelay>;
  FindResultRelay() = default;

  base::ScopedMultiSourceObservation<find_in_page::FindTabHelper,
                                     find_in_page::FindResultObserver>
      observation_{this};
};

void DispatchRuntimeEvent(base::DictValue event) {
  DispatchRuntimeEvent(gfx::kNullAcceleratedWidget, std::move(event));
}

const char* MenuItemTypeName(ui::MenuModel::ItemType type) {
  switch (type) {
    case ui::MenuModel::TYPE_COMMAND:
      return "command";
    case ui::MenuModel::TYPE_CHECK:
      return "check";
    case ui::MenuModel::TYPE_RADIO:
      return "radio";
    case ui::MenuModel::TYPE_SEPARATOR:
      return "separator";
    case ui::MenuModel::TYPE_BUTTON_ITEM:
      return "buttonRow";
    case ui::MenuModel::TYPE_SUBMENU:
      return "submenu";
    case ui::MenuModel::TYPE_ACTIONABLE_SUBMENU:
      return "actionableSubmenu";
    case ui::MenuModel::TYPE_HIGHLIGHTED:
      return "highlighted";
    case ui::MenuModel::TYPE_TITLE:
      return "title";
  }
  return "command";
}

base::ListValue SerializeButtonMenuItem(ui::ButtonMenuItemModel* model) {
  base::ListValue buttons;
  if (!model) {
    return buttons;
  }
  for (size_t index = 0; index < model->GetItemCount(); ++index) {
    base::DictValue button;
    switch (model->GetTypeAt(index)) {
      case ui::ButtonMenuItemModel::TYPE_SPACE:
        button.Set("type", "space");
        break;
      case ui::ButtonMenuItemModel::TYPE_BUTTON:
        button.Set("type", "button");
        break;
      case ui::ButtonMenuItemModel::TYPE_BUTTON_LABEL:
        button.Set("type", "label");
        break;
    }
    button.Set("commandId", model->GetCommandIdAt(index));
    button.Set("label", base::UTF16ToUTF8(model->GetLabelAt(index)));
    button.Set("enabled", model->IsEnabledAt(index));
    button.Set("dismissesMenu", model->DismissesMenuAt(index));
    buttons.Append(std::move(button));
  }
  return buttons;
}

base::ListValue SerializeMenuModel(ui::MenuModel* model) {
  base::ListValue items;
  if (!model) {
    return items;
  }
  for (size_t index = 0; index < model->GetItemCount(); ++index) {
    if (!model->IsVisibleAt(index)) {
      continue;
    }
    const ui::MenuModel::ItemType type = model->GetTypeAt(index);
    base::DictValue item;
    item.Set("type", MenuItemTypeName(type));
    item.Set("commandId", model->GetCommandIdAt(index));
    item.Set("label", base::UTF16ToUTF8(model->GetLabelAt(index)));
    item.Set("secondaryLabel",
             base::UTF16ToUTF8(model->GetSecondaryLabelAt(index)));
    item.Set("minorText", base::UTF16ToUTF8(model->GetMinorTextAt(index)));
    item.Set("enabled", model->IsEnabledAt(index));
    item.Set("checked", model->IsItemCheckedAt(index));
    item.Set("groupId", model->GetGroupIdAt(index));
    if (type == ui::MenuModel::TYPE_SEPARATOR) {
      item.Set("separatorType",
               static_cast<int>(model->GetSeparatorTypeAt(index)));
    } else if (type == ui::MenuModel::TYPE_BUTTON_ITEM) {
      item.Set("buttons",
               SerializeButtonMenuItem(model->GetButtonMenuItemAt(index)));
    } else if (type == ui::MenuModel::TYPE_SUBMENU ||
               type == ui::MenuModel::TYPE_ACTIONABLE_SUBMENU) {
      item.Set("children", SerializeMenuModel(model->GetSubmenuModelAt(index)));
    }
    items.Append(std::move(item));
  }
  return items;
}

bool ActivateMenuCommand(ui::MenuModel* model,
                         int command_id,
                         int event_flags) {
  if (!model) {
    return false;
  }
  for (size_t index = 0; index < model->GetItemCount(); ++index) {
    if (!model->IsVisibleAt(index)) {
      continue;
    }
    const ui::MenuModel::ItemType type = model->GetTypeAt(index);
    if (type == ui::MenuModel::TYPE_BUTTON_ITEM) {
      ui::ButtonMenuItemModel* buttons = model->GetButtonMenuItemAt(index);
      if (!buttons) {
        continue;
      }
      for (size_t button_index = 0; button_index < buttons->GetItemCount();
           ++button_index) {
        if (buttons->GetCommandIdAt(button_index) == command_id &&
            buttons->IsEnabledAt(button_index)) {
          buttons->ActivatedAt(button_index);
          return true;
        }
      }
      continue;
    }
    if (model->GetCommandIdAt(index) == command_id &&
        model->IsEnabledAt(index) && type != ui::MenuModel::TYPE_SEPARATOR &&
        type != ui::MenuModel::TYPE_TITLE) {
      model->ActivatedAt(index, event_flags);
      return true;
    }
    if ((type == ui::MenuModel::TYPE_SUBMENU ||
         type == ui::MenuModel::TYPE_ACTIONABLE_SUBMENU) &&
        ActivateMenuCommand(model->GetSubmenuModelAt(index), command_id,
                            event_flags)) {
      return true;
    }
  }
  return false;
}

void DispatchPwaMenuClosed(gfx::AcceleratedWidget widget,
                           int session_id,
                           bool activated) {
  ui::OhosEventSource::ResetPointerCaptures(widget);
  base::DictValue event;
  event.Set("event", "pwaMenuClosed");
  event.Set("menuSessionId", session_id);
  event.Set("activated", activated);
  DispatchRuntimeEvent(widget, std::move(event));
}

void FinishPwaMenuSession(int session_id, bool activated) {
  auto& sessions = GetPwaMenuSessions();
  auto found = sessions.find(session_id);
  if (found == sessions.end()) {
    return;
  }
  std::unique_ptr<PwaMenuSession> session = std::move(found->second);
  sessions.erase(found);
  if (session->sheet && session->model) {
    session->model->MenuWillClose();
  }
  const gfx::AcceleratedWidget widget = session->widget;
  session.reset();
  DispatchPwaMenuClosed(widget, session_id, activated);
}

void SchedulePwaMenuSessionFinish(int session_id) {
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&FinishPwaMenuSession, session_id, false));
}

void ClosePwaMenuSessionsForWidget(gfx::AcceleratedWidget widget) {
  std::vector<int> sheet_sessions;
  std::vector<AppMenu*> popup_menus;
  for (const auto& [session_id, session] : GetPwaMenuSessions()) {
    if (session->widget != widget) {
      continue;
    }
    if (session->sheet) {
      sheet_sessions.push_back(session_id);
    } else if (session->popup) {
      popup_menus.push_back(session->popup.get());
    }
  }
  for (AppMenu* popup : popup_menus) {
    popup->CloseMenu();
  }
  for (int session_id : sheet_sessions) {
    FinishPwaMenuSession(session_id, false);
  }
}

std::unique_ptr<WebAppMenuModel> CreatePwaMenuModel(
    BrowserWindowInterface* browser,
    BrowserView* browser_view) {
  if (!browser || !browser_view) {
    return nullptr;
  }
  auto model = std::make_unique<WebAppMenuModel>(
      browser_view, browser);
  model->Init();
  return model;
}

void ShowPwaMenuSheet(gfx::AcceleratedWidget widget,
                      BrowserWindowInterface* browser,
                      BrowserView* browser_view) {
  ClosePwaMenuSessionsForWidget(widget);
  auto model = CreatePwaMenuModel(browser, browser_view);
  if (!model) {
    return;
  }
  model->MenuWillShow();

  auto session = std::make_unique<PwaMenuSession>();
  session->id = NextPwaMenuSessionId();
  session->widget = widget;
  session->sheet = true;
  session->model = std::move(model);
  const int session_id = session->id;

  base::DictValue event;
  event.Set("event", "pwaMenuModel");
  event.Set("presentation", "sheet");
  event.Set("menuSessionId", session_id);
  event.Set("items", SerializeMenuModel(session->model.get()));
  GetPwaMenuSessions().emplace(session_id, std::move(session));
  DispatchRuntimeEvent(widget, std::move(event));
}

gfx::Rect GetPwaMenuAnchor(const base::DictValue& command,
                           views::Widget* parent) {
  const gfx::Rect window_bounds = parent->GetWindowBoundsInScreen();
  const int width = std::max(1, command.FindInt("anchorWidth").value_or(36));
  const int height = std::max(1, command.FindInt("anchorHeight").value_or(36));
  const int default_x = std::max(window_bounds.x(), window_bounds.right() - 52);
  const int default_y = window_bounds.y() + 8;
  return gfx::Rect(command.FindInt("anchorX").value_or(default_x),
                   command.FindInt("anchorY").value_or(default_y), width,
                   height);
}

void ShowPwaMenuPopup(gfx::AcceleratedWidget widget,
                      BrowserWindowInterface* browser,
                      BrowserView* browser_view,
                      const base::DictValue& command) {
  views::Widget* parent = browser_view ? browser_view->GetWidget() : nullptr;
  if (!parent) {
    return;
  }
  ClosePwaMenuSessionsForWidget(widget);
  auto model = CreatePwaMenuModel(browser, browser_view);
  if (!model) {
    return;
  }

  auto session = std::make_unique<PwaMenuSession>();
  session->id = NextPwaMenuSessionId();
  session->widget = widget;
  session->model = std::move(model);
  const int session_id = session->id;
  session->popup = std::make_unique<AppMenu>(
      browser, session->model.get(),
      views::MenuRunner::NO_FLAGS,
      base::BindRepeating(&SchedulePwaMenuSessionFinish, session_id));
  AppMenu* popup = session->popup.get();
  GetPwaMenuSessions().emplace(session_id, std::move(session));
  popup->RunMenu(parent, GetPwaMenuAnchor(command, parent));
}

void ActivatePwaMenuSession(int session_id, int command_id, int event_flags) {
  auto found = GetPwaMenuSessions().find(session_id);
  if (found == GetPwaMenuSessions().end() || !found->second->sheet ||
      !found->second->model) {
    return;
  }
  const bool activated =
      ActivateMenuCommand(found->second->model.get(), command_id, event_flags);
  FinishPwaMenuSession(session_id, activated);
}

void DispatchPrintFailure(gfx::AcceleratedWidget widget, std::string reason) {
  base::DictValue event;
  event.Set("event", "systemPrintFailed");
  event.Set("reason", std::move(reason));
  DispatchRuntimeEvent(widget, std::move(event));
}

const char* FilePickerTypeName(ui::SelectFileDialog::Type type) {
  switch (type) {
    case ui::SelectFileDialog::SELECT_FOLDER:
    case ui::SelectFileDialog::SELECT_UPLOAD_FOLDER:
    case ui::SelectFileDialog::SELECT_EXISTING_FOLDER:
      return "folder";
    case ui::SelectFileDialog::SELECT_SAVEAS_FILE:
      return "save";
    case ui::SelectFileDialog::SELECT_OPEN_MULTI_FILE:
      return "openMultiple";
    case ui::SelectFileDialog::SELECT_OPEN_FILE:
      return "open";
    case ui::SelectFileDialog::SELECT_NONE:
      return "none";
  }
}

void DispatchFilePickerRequest(const ui::OhosSelectFileDialogRequest& request) {
  base::DictValue event;
  event.Set("event", "filePickerRequested");
  event.Set("requestId", request.request_id);
  event.Set("pickerType", FilePickerTypeName(request.type));
  event.Set("title", request.title);
  event.Set("defaultName", request.default_name);
  event.Set("fileTypeIndex", request.file_type_index);
  base::ListValue filters;
  for (const std::string& filter : request.suffix_filters) {
    filters.Append(filter);
  }
  event.Set("suffixFilters", std::move(filters));
  // From the page's <input type=file>, absent for Chromium's own pickers: the
  // accept list lets the shell offer the gallery for "image/*" or
  // "video/*", and capture asks for the camera straight away.
  base::ListValue accept_types;
  for (const std::string& type : request.accept_types) {
    accept_types.Append(type);
  }
  event.Set("acceptTypes", std::move(accept_types));
  event.Set("capture", request.use_media_capture);
  DispatchRuntimeEvent(std::move(event));
}

// Declaring a permission in module.json5 only makes it requestable; until
// something asks the user, the process holds none of them and every
// hardware-backed web API fails as though the platform had no backend. Asking
// for all of them at startup is the other extreme -- the user meets four
// prompts before opening a page. These are the permissions each web permission
// actually needs, requested when the site is granted the web one.
std::vector<const char*> OhosPermissionsFor(ContentSettingsType content_type) {
  switch (content_type) {
    case ContentSettingsType::GEOLOCATION:
      return {"ohos.permission.LOCATION",
              "ohos.permission.APPROXIMATELY_LOCATION"};
    case ContentSettingsType::MEDIASTREAM_CAMERA:
      return {"ohos.permission.CAMERA"};
    case ContentSettingsType::MEDIASTREAM_MIC:
      return {"ohos.permission.MICROPHONE"};
    case ContentSettingsType::SENSORS:
      return {"ohos.permission.ACCELEROMETER", "ohos.permission.GYROSCOPE"};
    default:
      return {};
  }
}

// The content settings whose OS permission Chromium must wait for before it
// uses the capability.
//
// system_permission_settings treats a type it has never heard of as allowed,
// which is right for a desktop where the OS does not gate these at all, and
// wrong here: Chromium started the camera the moment the site was allowed,
// while the HarmonyOS prompt was still on screen, and the first getUserMedia
// failed. Registering them makes IsAllowed() honest, so the media path asks
// through Request() and waits for the answer.
//
// Registering a permission the app already holds costs one round trip and no
// UI: requestPermissionsFromUser returns a granted permission immediately.
void RegisterOhosManagedPermissions() {
  for (ContentSettingsType type :
       {ContentSettingsType::MEDIASTREAM_CAMERA,
        ContentSettingsType::MEDIASTREAM_MIC}) {
    if (::system_permission_settings::GetOhosSystemPermission(type) ==
        ::system_permission_settings::SystemPermission::kNotDetermined) {
      ::system_permission_settings::SetOhosSystemPermission(
          type, ::system_permission_settings::SystemPermission::kNotDetermined);
    }
  }
}

// The content setting an OHOS permission name belongs to, for turning the
// shell's answer back into something Chromium understands.
std::optional<ContentSettingsType> ContentTypeForOhosPermission(
    std::string_view permission) {
  if (permission == "ohos.permission.CAMERA") {
    return ContentSettingsType::MEDIASTREAM_CAMERA;
  }
  if (permission == "ohos.permission.MICROPHONE") {
    return ContentSettingsType::MEDIASTREAM_MIC;
  }
  return std::nullopt;
}

constexpr ContentSettingsType kOhosBackedPermissions[] = {
    ContentSettingsType::GEOLOCATION,
    ContentSettingsType::MEDIASTREAM_CAMERA,
    ContentSettingsType::MEDIASTREAM_MIC,
    ContentSettingsType::SENSORS,
};

std::set<std::string>& PermissionsAlreadyRequested() {
  static base::NoDestructor<std::set<std::string>> requested;
  return *requested;
}

// Keyed by the request id the shell echoes back, so every caller waiting on a
// specific permission is answered once that request finishes.
std::map<int, std::vector<base::OnceClosure>>& PendingPermissionRequests() {
  static base::NoDestructor<std::map<int, std::vector<base::OnceClosure>>>
      pending;
  return *pending;
}

std::map<std::string, int>& InFlightPermissionRequests() {
  static base::NoDestructor<std::map<std::string, int>> in_flight;
  return *in_flight;
}

int& NextPermissionRequestId() {
  static int id = 0;
  return id;
}

// Ask the shell for the permissions this content setting needs. Each is asked
// for at most once per run; re-prompting for one the user declined is nagging.
// If another caller already started the OS prompt for one of these permissions,
// queue `done` behind that in-flight request so we never answer early while
// the HarmonyOS prompt is still on screen.
void RequestOhosPermissionsFor(ContentSettingsType content_type,
                               base::OnceClosure done = base::OnceClosure()) {
  base::ListValue wanted;
  std::optional<int> in_flight_request_id;
  for (const char* permission : OhosPermissionsFor(content_type)) {
    if (auto it = InFlightPermissionRequests().find(permission);
        it != InFlightPermissionRequests().end()) {
      in_flight_request_id = it->second;
      continue;
    }
    if (!PermissionsAlreadyRequested().insert(permission).second) {
      continue;
    }
    wanted.Append(permission);
  }
  if (wanted.empty()) {
    if (done) {
      if (in_flight_request_id) {
        PendingPermissionRequests()[*in_flight_request_id].push_back(
            std::move(done));
      } else {
        if (::system_permission_settings::GetOhosSystemPermission(
                content_type) ==
            ::system_permission_settings::SystemPermission::kNotDetermined) {
          ::system_permission_settings::SetOhosSystemPermission(
              content_type,
              ::system_permission_settings::SystemPermission::kDenied);
        }
        std::move(done).Run();
      }
    }
    return;
  }
  const int request_id = ++NextPermissionRequestId();
  for (const base::Value& entry : wanted) {
    if (const std::string* permission = entry.GetIfString()) {
      InFlightPermissionRequests()[*permission] = request_id;
    }
  }
  if (done) {
    PendingPermissionRequests()[request_id].push_back(std::move(done));
  }
  base::DictValue event;
  event.Set("event", "permissionsRequested");
  event.Set("requestId", request_id);
  event.Set("permissions", std::move(wanted));
  DispatchRuntimeEvent(std::move(event));
}

// The engine HAR's "fontscale" service reports Configuration.fontSizeScale.
// Like Chrome Android, send it to Blink's accessibility font scale rather
// than multiplying page zoom. Off with --disable-features=OhosFollowSystemFontSize.
BASE_FEATURE(kOhosFollowSystemFontSize,
             "OhosFollowSystemFontSize",
             base::FEATURE_ENABLED_BY_DEFAULT);

class OhosSystemFontScaleWatcher {
 public:
  static OhosSystemFontScaleWatcher& GetInstance() {
    static base::NoDestructor<OhosSystemFontScaleWatcher> instance;
    return *instance;
  }

  float scale() const { return scale_; }

  void Start() {
    if (std::exchange(started_, true) ||
        !base::FeatureList::IsEnabled(kOhosFollowSystemFontSize)) {
      return;
    }
    events_ = ohos_system_service::SubscribeToEvents(
        kService, base::BindRepeating(&OhosSystemFontScaleWatcher::OnEvent,
                                      base::Unretained(this)));
    Query(/*attempt=*/0);
  }

 private:
  friend class base::NoDestructor<OhosSystemFontScaleWatcher>;

  static constexpr char kService[] = "fontscale";
  static constexpr int kMaxQueryAttempts = 5;
  static constexpr base::TimeDelta kQueryRetryDelay = base::Seconds(2);

  OhosSystemFontScaleWatcher() = default;

  // The current scale; later changes arrive as events. An engine HAR without
  // the service answers with an error, and the scale stays 1.
  void Query(int attempt) {
    ohos_system_service::Call(
        kService, "get", base::DictValue(),
        base::BindOnce(&OhosSystemFontScaleWatcher::OnReply,
                       base::Unretained(this), attempt));
  }

  void OnReply(int attempt, ohos_system_service::Reply reply) {
    if (reply.ok) {
      Apply(reply.result_dict().FindDouble("scale"));
      return;
    }
    // ArkTS may not be attached yet this early in startup.
    if (!ohos_system_service::IsAvailable() &&
        attempt + 1 < kMaxQueryAttempts) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(&OhosSystemFontScaleWatcher::Query,
                         base::Unretained(this), attempt + 1),
          kQueryRetryDelay);
      return;
    }
    LOG(WARNING) << "OHOS font scale: unavailable (" << reply.error << ")";
  }

  void OnEvent(const std::string& event, const base::DictValue& data) {
    if (event == "scale") {
      Apply(data.FindDouble("scale"));
    }
  }

  void Apply(std::optional<double> scale) {
    DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
    if (!scale || !std::isfinite(*scale) || !(*scale > 0)) {
      return;
    }
    // Preserve the existing supported system-font range independently of zoom.
    const float next = static_cast<float>(std::clamp(*scale, 0.8, 2.0));
    if (next == scale_) {
      return;
    }
    scale_ = next;
    LOG(WARNING) << "OHOS font scale: Blink text " << scale_;
    // New pages read scale_ in OverrideWebPreferences. Update existing tabs
    // (including background, incognito and app windows) without a navigation.
    // WebContents also propagates these preferences to its inner contents.
    auto* browsers = GlobalBrowserCollection::GetInstance();
    if (!browsers) {
      return;
    }
    browsers->ForEach([](BrowserWindowInterface* browser) {
      if (TabStripModel* tabs = browser->GetTabStripModel()) {
        for (int index = 0; index < tabs->count(); ++index) {
          if (auto* contents = tabs->GetWebContentsAt(index)) {
            contents->OnWebPreferencesChanged();
          }
        }
      }
      return true;
    });
  }

  float scale_ = 1.0f;
  bool started_ = false;
  std::unique_ptr<ohos_system_service::EventSubscription> events_;
};

// Watches every profile's content settings so that granting a site one of the
// web permissions above pulls in the HarmonyOS permission behind it.
class OhosWebPermissionWatcher : public content_settings::Observer,
                                 public ProfileManagerObserver {
 public:
  static OhosWebPermissionWatcher& GetInstance() {
    static base::NoDestructor<OhosWebPermissionWatcher> instance;
    return *instance;
  }

  void Start() {
    if (std::exchange(started_, true)) {
      return;
    }
    ProfileManager* manager =
        g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!manager) {
      return;
    }
    manager->AddObserver(this);
    for (Profile* profile : manager->GetLoadedProfiles()) {
      OnProfileAdded(profile);
    }
  }

  // ProfileManagerObserver:
  void OnProfileAdded(Profile* profile) override {
    // 冷启即建广告过滤服务：规则编译（约 15 万条，实测 20s 量级）放到启动阶段
    // 后台跑，避免首次导航才触发编译、让首屏一直等 initialized_。
    chrome::ohos::adblock::EnsureService(profile);
    HostContentSettingsMap* map =
        HostContentSettingsMapFactory::GetForProfile(profile);
    if (!map || !observed_maps_.insert(map).second) {
      return;
    }
    map->AddObserver(this);
  }

  // content_settings::Observer:
  void OnContentSettingChanged(
      const ContentSettingsPattern& primary_pattern,
      const ContentSettingsPattern& secondary_pattern,
      ContentSettingsTypeSet content_type_set) override {
    for (ContentSettingsType content_type : kOhosBackedPermissions) {
      // Camera and mic are registered with system_permission_settings so the
      // media permission flow awaits RequestOhosPermissionsFor() directly.
      if (content_type == ContentSettingsType::MEDIASTREAM_CAMERA ||
          content_type == ContentSettingsType::MEDIASTREAM_MIC) {
        continue;
      }
      if (content_type_set.Contains(content_type) &&
          AnySiteAllows(content_type)) {
        RequestOhosPermissionsFor(content_type);
      }
    }
  }

 private:
  friend class base::NoDestructor<OhosWebPermissionWatcher>;

  OhosWebPermissionWatcher() = default;
  ~OhosWebPermissionWatcher() override = default;

  // The change notification does not carry the new value, and a change to
  // BLOCK is not a reason to ask the platform for anything.
  bool AnySiteAllows(ContentSettingsType content_type) const {
    for (HostContentSettingsMap* map : observed_maps_) {
      for (const ContentSettingPatternSource& setting :
           map->GetSettingsForOneType(content_type)) {
        if (setting.GetContentSetting() == CONTENT_SETTING_ALLOW) {
          return true;
        }
      }
    }
    return false;
  }

  bool started_ = false;
  std::set<HostContentSettingsMap*> observed_maps_;
};

bool WritePdfFile(const base::FilePath& path,
                  scoped_refptr<base::RefCountedMemory> data) {
  return data && data->size() > 0 && base::CreateDirectory(path.DirName()) &&
         base::WriteFile(
             path, base::span<const uint8_t>(data->front(), data->size()));
}

void OnPdfFileWritten(gfx::AcceleratedWidget widget,
                      base::FilePath path,
                      std::string title,
                      std::string url,
                      bool written) {
  if (!written) {
    DispatchPrintFailure(widget, "writePdfFailed");
    return;
  }
  base::DictValue event;
  event.Set("event", "systemPrintReady");
  event.Set("filePath", path.value());
  event.Set("title", std::move(title));
  event.Set("url", std::move(url));
  DispatchRuntimeEvent(widget, std::move(event));
}

void OnPdfGenerated(gfx::AcceleratedWidget widget,
                    base::FilePath path,
                    std::string title,
                    std::string url,
                    print_to_pdf::PdfPrintResult result,
                    scoped_refptr<base::RefCountedMemory> data) {
  if (result != print_to_pdf::PdfPrintResult::kPrintSuccess || !data) {
    DispatchPrintFailure(widget, print_to_pdf::PdfPrintResultToString(result));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&WritePdfFile, path, std::move(data)),
      base::BindOnce(&OnPdfFileWritten, widget, std::move(path),
                     std::move(title), std::move(url)));
}

bool IsMobileUiFamily(std::string_view ui_family) {
  return ui_family == "mobile_phone";
}

blink::UserAgentOverride BuildOhosUserAgentOverride(bool mobile) {
  blink::UserAgentOverride ua_override;
  ua_override.ua_string_override =
      embedder_support::GetUserAgentForOhos(mobile);
  ua_override.ua_metadata_override =
      embedder_support::GetUserAgentMetadataForOhos(mobile);
  return ua_override;
}

// Tabs whose user agent was set on purpose. A WebContents is erased from
// here when it goes away, so the set cannot outlive its entries.
class PinnedUserAgent : public content::WebContentsUserData<PinnedUserAgent> {
 public:
  ~PinnedUserAgent() override = default;

 private:
  friend class content::WebContentsUserData<PinnedUserAgent>;
  explicit PinnedUserAgent(content::WebContents* contents)
      : content::WebContentsUserData<PinnedUserAgent>(*contents) {}
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(PinnedUserAgent);

bool ApplyUserAgentToWebContents(content::WebContents* contents,
                                 bool mobile,
                                 bool reload) {
  if (!contents) {
    return false;
  }
  // Internal pages (chrome://, chrome-extension://, file://) are laid out and
  // scripted for the device and must never take a site's desktop agent. The
  // home and navigate commands already clear any override before reaching
  // them, and DidStartNavigation leaves their agent alone. Applying the "every
  // site" desktop agent to, say, the new-tab page and reloading it to take
  // effect is what thrashed it: an internal page drops the override on reload,
  // so the next state poll set it again and reloaded once more -- a tight
  // reload ping-pong on the home screen -- and that reload racing a pending
  // extension-page navigation aborted it (ERR_ABORTED), which is the "tap an
  // extension tile on the home screen, bounced straight back to home" bug.
  // Leave internal pages on the device agent and never reload them for UA.
  const GURL& visible = contents->GetVisibleURL();
  if (!visible.is_valid() || !visible.SchemeIsHTTPOrHTTPS()) {
    // Diagnostic (1.0.219): the state poll fires far more often than a
    // navigation; one line per skipped internal page pins down whether any
    // caller still tries to reach internal pages through here.
    LOG(WARNING) << "OHOS UA: internal page skipped url=" << visible.spec()
                 << " mobile=" << mobile << " reload=" << reload;
    return false;
  }
  // Someone asked for this tab's user agent by name -- "desktop site", or
  // the web store, which cannot install anything to a mobile one. Following
  // the device here would undo that, and did: this runs on every state poll,
  // so both were being reverted about a tenth of a second after they were
  // set, and the store's own script then sent the tab to /unsupported.
  if (IsAuraShellUserAgentPinned(contents)) {
    return false;
  }
  const blink::UserAgentOverride desired = BuildOhosUserAgentOverride(mobile);
  if (contents->GetUserAgentOverride() == desired) {
    return false;
  }

  contents->SetUserAgentOverride(desired, /*override_in_new_tabs=*/true);
  // Not a tab with no page in it -- restored and not opened yet, or
  // discarded: it takes the new agent when it loads, and reloading it here
  // loaded every restored tab at once, behind the user's back.
  if (reload && contents->GetController().GetLastCommittedEntry() &&
      !contents->GetController().NeedsReload()) {
    // Diagnostic (1.0.219): the only browser-side UA reload. If the new tab
    // page ping-pongs again, this line names or clears this call site.
    LOG(WARNING) << "OHOS UA: reload for agent change url="
                 << contents->GetVisibleURL().spec();
    contents->GetController().Reload(content::ReloadType::NORMAL,
                                     /*check_for_repost=*/false);
  }
  return true;
}

void ApplyUserAgentToAllTabs(bool mobile, bool reload) {
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  if (!browsers) {
    return;
  }
  browsers->ForEach([mobile, reload](BrowserWindowInterface* browser) {
    TabStripModel* tabs = browser->GetTabStripModel();
    // Not an installed web app's window: its session service
    // (AppSessionService) does not record user agent overrides and
    // NOTREACHED()s on one, which crashed the browser as a page installed as
    // an app moved into its window. An app keeps the agent it was given.
    if (!tabs ||
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP_POPUP) {
      return true;
    }
    for (int index = 0; index < tabs->count(); ++index) {
      ApplyUserAgentToWebContents(tabs->GetWebContentsAt(index), mobile,
                                  reload);
    }
    return true;
  });
}

// Whether Chromium's own UI -- the address bar, most often -- holds the
// focus, rather than a page or the side panel.
bool FocusIsOnBrowserUi(BrowserView* browser_view) {
  if (!browser_view) {
    return false;
  }
  views::FocusManager* focus_manager = browser_view->GetFocusManager();
  views::View* focused =
      focus_manager ? focus_manager->GetFocusedView() : nullptr;
  if (!focused) {
    return false;
  }
  views::View* contents = browser_view->contents_container();
  if (contents && contents->Contains(focused)) {
    return false;
  }
  SidePanel* side_panel = browser_view->side_panel();
  return !(side_panel && side_panel->Contains(focused));
}

struct BrowserTargetState {
  bool side_panel_visible = false;
  std::string side_panel_entry_id;
  std::string focused_target = "webContents";
  int activation_epoch = 0;
};

BrowserTargetState BuildBrowserTargetState(gfx::AcceleratedWidget widget,
                                           BrowserWindowInterface* browser,
                                           int active_tab_index) {
  BrowserTargetState target;
  if (SidePanelUI* side_panel_ui = SidePanelUI::From(browser)) {
    target.side_panel_visible = side_panel_ui->IsSidePanelShowing();
    if (target.side_panel_visible) {
      if (std::optional<SidePanelEntryId> entry_id =
              side_panel_ui->GetCurrentEntryId()) {
        target.side_panel_entry_id = SidePanelEntryIdToString(*entry_id);
      }
      BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
          browser);
      SidePanel* side_panel =
          browser_view ? browser_view->side_panel() : nullptr;
      views::FocusManager* focus_manager =
          browser_view ? browser_view->GetFocusManager() : nullptr;
      views::View* focused_view =
          focus_manager ? focus_manager->GetFocusedView() : nullptr;
      if (side_panel && focused_view && side_panel->Contains(focused_view)) {
        target.focused_target = "sidePanel";
      }
    }
  }

  const std::string signature = base::NumberToString(active_tab_index) + ":" +
                                target.side_panel_entry_id + ":" +
                                target.focused_target;
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  std::string& previous = state.activation_target_signature[widget];
  int& epoch = state.activation_epoch[widget];
  if (epoch == 0 || previous != signature) {
    previous = signature;
    epoch = epoch == std::numeric_limits<int>::max() ? 1 : epoch + 1;
  }
  target.activation_epoch = epoch;
  return target;
}

// The engine's own new-tab-page URL shapes. The shell uses the same set to
// decide whether it must draw its own home surface, so both sides have to
// agree on what counts as "home".
bool IsAuraShellNewTabUrl(const GURL& url) {
  const std::string_view spec = url.possibly_invalid_spec();
  return spec.starts_with("chrome://newtab") ||
         spec.starts_with("chrome://new-tab-page") ||
         spec.starts_with("chrome-native://newtab");
}

// The URL as the shell sees it. The state is rebuilt, serialised and compared
// on the UI thread up to ten times a second, so its cost is paid in touch
// latency: one 137 KB data: URL made each rebuild take 25 ms (48 ms worst)
// instead of 0.7 ms, holding touch input back for up to six frames. The shell
// only displays it, so a data: URL is reported by its header and anything else
// is capped.
std::string ShellVisibleUrl(const GURL& url) {
  constexpr size_t kMaxShellUrlLength = 2048;
  const std::string& spec = url.possibly_invalid_spec();
  if (url.SchemeIs(url::kDataScheme)) {
    const size_t comma = spec.find(',');
    return spec.substr(0, std::min({comma, spec.size(), kMaxShellUrlLength}));
  }
  return spec.size() <= kMaxShellUrlLength
             ? spec
             : spec.substr(0, kMaxShellUrlLength);
}

// A tab's stable id as the shell sees it. Empty when the tab has no session
// id yet, which the shell reads as "not addressable".
std::string ShellTabId(content::WebContents* contents) {
  if (!contents) {
    return std::string();
  }
  const SessionID id = sessions::SessionTabHelper::IdForTab(contents);
  return id.is_valid() ? base::NumberToString(id.id()) : std::string();
}

std::string ShellBackNavigationId(content::WebContents* contents) {
  if (contents->IsBeingDestroyed()) {
    return {};
  }
  const auto* entry = contents->GetController().GetLastCommittedEntry();
  auto* frame = contents->GetPrimaryMainFrame();
  if (!entry || !frame || !frame->IsActive() || !frame->IsRenderFrameLive()) {
    return {};
  }
  // A reload can reuse the history entry. The primary page's source ID
  // comes from the last committed cross-document navigation.
  const ukm::SourceId document_id = frame->GetPageUkmSourceId();
  if (document_id == ukm::kInvalidSourceId) {
    return {};
  }
  return base::StrCat({base::NumberToString(entry->GetUniqueID()), ":",
                       base::NumberToString(document_id)});
}

bool MatchesShellBackTarget(content::WebContents* active,
                            const base::DictValue& command) {
  if (!command.Find("tabId")) {
    return true;
  }
  const std::string* tab = command.FindString("tabId");
  if (!active || !tab || tab->empty() || *tab != ShellTabId(active)) {
    return false;
  }
  if (command.Find("navigationId")) {
    const std::string* navigation = command.FindString("navigationId");
    if (!navigation || navigation->empty() ||
        *navigation != ShellBackNavigationId(active)) {
      return false;
    }
  }
  if (command.Find("url")) {
    const std::string* url = command.FindString("url");
    return url && *url == ShellVisibleUrl(active->GetVisibleURL());
  }
  return true;
}

content::WebContents* FindTabById(TabStripModel* tabs,
                                  const std::string* id) {
  if (!tabs || !id || id->empty()) {
    return nullptr;
  }
  for (int index = 0; index < tabs->count(); ++index) {
    content::WebContents* contents = tabs->GetWebContentsAt(index);
    if (ShellTabId(contents) == *id) {
      return contents;
    }
  }
  return nullptr;
}

// The index a command means: by id when it gives one, since an index the
// shell read before someone else closed a tab now points at the wrong tab.
std::optional<int> ReadTabIndex(TabStripModel* tabs,
                                const base::DictValue& command) {
  if (content::WebContents* contents =
          FindTabById(tabs, command.FindString("id"))) {
    const std::optional<int> index = tabs->GetIndexOfWebContents(contents);
    if (index) {
      return index;
    }
  }
  const std::optional<int> index = command.FindInt("index");
  return index && tabs->ContainsIndex(*index) ? index : std::nullopt;
}

// Whether this tab is asking sites for their desktop pages. Phones send a
// mobile user agent by default, so an override means desktop.
bool IsRequestingDesktopSite(content::WebContents* contents) {
  if (!contents) {
    return false;
  }
  content::NavigationEntry* entry =
      contents->GetController().GetLastCommittedEntry();
  return entry && entry->GetIsOverridingUserAgent();
}

// Ask this tab's site for its desktop pages, or stop. Chrome for Android
// does the same three things: swap the user agent, mark the entry so a
// back-forward step keeps the choice, and reload from the original URL so a
// server that redirected us to its mobile host gets another say.
void SetRequestDesktopSite(content::WebContents* contents, bool enabled) {
  if (!contents) {
    return;
  }
  blink::UserAgentOverride override;
  if (enabled) {
    override = AuraShellDesktopSiteUserAgent();
  }
  contents->SetUserAgentOverride(override, /*override_in_new_tabs=*/false);
  SetAuraShellUserAgentPinned(contents, enabled);
  content::NavigationController& controller = contents->GetController();
  bool was_enabled = false;
  if (content::NavigationEntry* entry = controller.GetLastCommittedEntry()) {
    was_enabled = entry->GetIsOverridingUserAgent();
    entry->SetIsOverridingUserAgent(enabled);
  }
  // Already in the requested state: nothing to re-fetch. This is the common
  // case for "mobile again" under the global switch -- the desktop-site sweep
  // in SetDesktopSites has just released this tab (same steps, same reload),
  // and reloading a second time flashed the page for no gain.
  if (was_enabled == enabled) {
    return;
  }
  // Not a plain reload: a site that redirected us to its mobile host would
  // just redirect again. Chromium own ToggleRequestTabletSite does the same
  // thing for the same reason.
  controller.LoadOriginalRequestURL();
}

// Hosts the shell wants opened as desktop sites, kept in sync by its
// "setDesktopSites" command. The shell owns the persistent copy; the engine
// only needs the current list so it can apply it to every tab, including tabs
// the shell never navigates itself (background tabs opened by an extension).
// Defined further down, beside the desktop user agent it compares against.
// |before| is the host list this call replaced.
void ReleaseStaleDesktopSiteOverrides(const std::set<std::string>& before,
                                      bool was_everywhere);

std::set<std::string>& DesktopSiteHosts() {
  static base::NoDestructor<std::set<std::string>> hosts;
  return *hosts;
}

bool& DesktopSiteEverywhere() {
  static bool everywhere = false;
  return everywhere;
}

// Hosts the reader sent back to the mobile agent from the menu while the
// "every site" switch is on. Wins over both the switch and the desktop host
// list: with the switch on, every http(s) page counted as a desktop site, so
// the navigation watcher re-installed the desktop agent right after
// SetRequestDesktopSite(false) reloaded the page -- the menu's "back to
// mobile" did nothing at all (2026-10-26 report).
std::set<std::string>& MobileSiteOverrides() {
  static base::NoDestructor<std::set<std::string>> hosts;
  return *hosts;
}

void SetDesktopSites(const std::string* sites,
                     bool everywhere,
                     const std::string* mobile_sites) {
  const bool was_everywhere = DesktopSiteEverywhere();
  DesktopSiteEverywhere() = everywhere;
  std::set<std::string>& hosts = DesktopSiteHosts();
  // Kept so the tabs this list used to cover can be told apart from the ones
  // the reader turned into desktop sites by hand.
  const std::set<std::string> before = hosts;
  hosts.clear();
  if (sites) {
    for (const std::string& line :
         base::SplitString(*sites, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      hosts.insert(base::ToLowerASCII(line));
    }
  }
  // The list decides what an open tab should be, not only the next
  // navigation: a host leaving the list would otherwise leave its tab pinned
  // to the desktop agent, and state polls skip pinned tabs by design.
  // The reader's per-site "mobile again" overrides. Replaced wholesale like the
  // desktop list; empty means none, which is the state a reader who never used
  // the menu under the global switch stays in.
  std::set<std::string>& mobile = MobileSiteOverrides();
  mobile.clear();
  if (mobile_sites) {
    for (const std::string& line :
         base::SplitString(*mobile_sites, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      mobile.insert(base::ToLowerASCII(line));
    }
  }
  LOG(WARNING) << "OHOS desktop sites: parsed=" << hosts.size()
               << " before=" << before.size()
               << " everywhere=" << everywhere
               << " was_everywhere=" << was_everywhere
               << " mobile=" << mobile.size();
  ReleaseStaleDesktopSiteOverrides(before, was_everywhere);
}

bool IsDesktopSiteHost(const GURL& url) {
  // Ahead of the "every site" switch on purpose: with that switch on, an
  // internal page such as chrome://newtab matched as well and took the
  // desktop override, which laid the new tab page out at desktop width and
  // left it scaled.
  if (!url.SchemeIsHTTPOrHTTPS()) {
    return false;
  }
  const std::string host = base::ToLowerASCII(url.host());
  // Ahead of both: this is the reader overruling the switch for one site.
  if (MobileSiteOverrides().count(host) > 0) {
    return false;
  }
  if (DesktopSiteEverywhere()) {
    return true;
  }
  return DesktopSiteHosts().count(host) > 0;
}

// Anchor rectangles the shell reported, per window. Small, rewritten whenever
// the shell's layout changes, and read when a bubble is about to be shown.
using AnchorRects = std::map<std::string, gfx::Rect>;

std::map<gfx::AcceleratedWidget, AnchorRects>& AnchorStore() {
  static base::NoDestructor<std::map<gfx::AcceleratedWidget, AnchorRects>>
      store;
  return *store;
}

// Where the page's component sits in the shell's window, in vp, per window.
//
// Anchors arrive in the window's coordinates, but Chromium's window is the
// component, not the shell's whole window: its screen origin already
// includes whatever the shell draws above it -- a tab strip on a 2in1.
// Adding that origin to a window-relative anchor counted the tab strip
// twice, and the extension popup opened about 40vp below its button.
std::map<gfx::AcceleratedWidget, gfx::Vector2d>& SurfaceOffsetStore() {
  static base::NoDestructor<std::map<gfx::AcceleratedWidget, gfx::Vector2d>>
      store;
  return *store;
}

void SetAuraShellSurfaceOffset(gfx::AcceleratedWidget widget,
                               const base::DictValue& command) {
  SurfaceOffsetStore()[widget] =
      gfx::Vector2d(static_cast<int>(command.FindDouble("x").value_or(0.0)),
                    static_cast<int>(command.FindDouble("y").value_or(0.0)));
  // Diagnostic, with the extension bubble's anchor line: which offset the
  // anchors were taken back by.
  LOG(WARNING) << "OHOS surface offset in window: "
               << SurfaceOffsetStore()[widget].ToString();
}

void SetAuraShellAnchorRects(gfx::AcceleratedWidget widget,
                             const base::DictValue& command) {
  AnchorRects rects;
  if (const base::ListValue* anchors = command.FindList("anchors")) {
    for (const base::Value& value : *anchors) {
      const base::DictValue* anchor = value.GetIfDict();
      const std::string* id = anchor ? anchor->FindString("id") : nullptr;
      if (!id || id->empty()) {
        continue;
      }
      rects[*id] = gfx::Rect(
          static_cast<int>(anchor->FindDouble("x").value_or(0.0)),
          static_cast<int>(anchor->FindDouble("y").value_or(0.0)),
          static_cast<int>(anchor->FindDouble("width").value_or(0.0)),
          static_cast<int>(anchor->FindDouble("height").value_or(0.0)));
    }
  }
  // Replaces wholesale: the shell reports its whole set on every layout, so
  // an anchor it stops sending is one it stopped drawing.
  AnchorStore()[widget] = std::move(rects);
}

// --- Extensions. ----------------------------------------------------------
//
// A shell drawing its own toolbar needs the buttons that would have been on
// Chromium's. The popup a button opens stays Chromium's -- it is the
// extension's own page, and it points at wherever the shell said it drew the
// button (see setAnchorRects).

std::string EncodeExtensionIcon(const gfx::Image& image, int size_px) {
  if (image.IsEmpty()) {
    return std::string();
  }
  SkBitmap bitmap = image.AsBitmap();
  // The action icon is 16 or 20 dip; the shell draws it at 32vp and would be
  // scaling up a small bitmap. Resizing here means it scales once, with a
  // filter, rather than on every frame.
  if (size_px > 0 && bitmap.width() != size_px) {
    bitmap = skia::ImageOperations::Resize(
        bitmap, skia::ImageOperations::RESIZE_LANCZOS3, size_px, size_px);
  }
  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, /*discard_transparency=*/false);
  return png ? base::Base64Encode(*png) : std::string();
}

// An extension that never calls setIcon has no explicitly set icon, and
// GetExplicitlySetIcon() returns nothing for it -- which is why every icon
// reached the shell empty. The manifest icon is what should be shown, and
// reaching it means the same factory the toolbar button uses: setIcon first,
// then action.default_icon, then icons, then the extension's placeholder.
//
// That factory loads the manifest icon asynchronously, so the first request
// after startup legitimately gets a placeholder. It reports the real one
// through OnIconUpdated, and the shell already refetches the list on
// extensionActionsChanged, so that is what this sends. The factories live as
// long as the profile does, one per extension, because the icon has to stay
// watched for the update to arrive at all.
class ExtensionIconSource : public extensions::ExtensionActionIconFactory::
                                Observer {
 public:
  ExtensionIconSource(Profile* profile,
                      const extensions::Extension& extension,
                      extensions::ExtensionAction* action)
      : profile_(profile), action_(action), factory_(&extension, action, this) {}
  ExtensionIconSource(const ExtensionIconSource&) = delete;
  ExtensionIconSource& operator=(const ExtensionIconSource&) = delete;
  ~ExtensionIconSource() override = default;

  gfx::Image GetIcon(int tab_id) { return factory_.GetIcon(tab_id); }

  // The action this was built for. Updating or reloading an extension gives
  // it a new ExtensionAction and destroys the old one, which the factory
  // still points at.
  const extensions::ExtensionAction* action() const { return action_; }

  // extensions::ExtensionActionIconFactory::Observer:
  void OnIconUpdated() override {
    base::DictValue event;
    event.Set("event", "extensionActionsChanged");
    DispatchAuraShellRuntimeEventToProfile(profile_, event);
  }

 private:
  const raw_ptr<Profile> profile_;
  const raw_ptr<const extensions::ExtensionAction> action_;
  extensions::ExtensionActionIconFactory factory_;
};

using IconSourceKey = std::pair<Profile*, std::string>;

ExtensionIconSource* IconSourceFor(Profile* profile,
                                   const extensions::Extension& extension,
                                   extensions::ExtensionAction* action) {
  static base::NoDestructor<
      std::map<IconSourceKey, std::unique_ptr<ExtensionIconSource>>>
      sources;
  if (!profile || !action) {
    return nullptr;
  }
  const IconSourceKey key(profile, extension.id());
  auto it = sources->find(key);
  if (it != sources->end() && it->second->action() != action) {
    // Same extension, new action object: the old one is gone, and the
    // factory built on it with it.
    sources->erase(it);
    it = sources->end();
  }
  if (it == sources->end()) {
    it = sources->emplace(key, std::make_unique<ExtensionIconSource>(
                                   profile, extension, action))
             .first;
  }
  return it->second.get();
}

// Tells every window of a profile that a list it may be drawing has changed,
// so it refetches rather than showing a stale one. One watcher per profile,
// created the first time that profile is asked for the list.
class ShellListWatcher : public sessions::TabRestoreServiceObserver,
                         public ToolbarActionsModel::Observer {
 public:
  explicit ShellListWatcher(Profile* profile) : profile_(profile) {
    if (auto* restore = TabRestoreServiceFactory::GetForProfile(profile)) {
      restore_observation_.Observe(restore);
    }
    if (auto* toolbar = ToolbarActionsModel::Get(profile)) {
      toolbar_observation_.Observe(toolbar);
    }
  }
  ShellListWatcher(const ShellListWatcher&) = delete;
  ShellListWatcher& operator=(const ShellListWatcher&) = delete;
  ~ShellListWatcher() override = default;

  // sessions::TabRestoreServiceObserver:
  void TabRestoreServiceChanged(sessions::TabRestoreService*) override {
    Notify("recentlyClosedChanged");
  }
  void TabRestoreServiceDestroyed(sessions::TabRestoreService*) override {
    restore_observation_.Reset();
  }

  // ToolbarActionsModel::Observer:
  void OnToolbarActionAdded(const ToolbarActionsModel::ActionId&) override {
    Notify("extensionActionsChanged");
  }
  void OnToolbarActionRemoved(const ToolbarActionsModel::ActionId&) override {
    Notify("extensionActionsChanged");
  }
  void OnToolbarActionUpdated(const ToolbarActionsModel::ActionId&) override {
    Notify("extensionActionsChanged");
  }
  void OnToolbarModelInitialized() override {
    Notify("extensionActionsChanged");
  }
  void OnToolbarPinnedActionsChanged() override {
    Notify("extensionActionsChanged");
  }

 private:
  void Notify(std::string_view name) {
    base::DictValue event;
    event.Set("event", name);
    DispatchAuraShellRuntimeEventToProfile(profile_, event);
  }

  const raw_ptr<Profile> profile_;
  base::ScopedObservation<sessions::TabRestoreService,
                          sessions::TabRestoreServiceObserver>
      restore_observation_{this};
  base::ScopedObservation<ToolbarActionsModel, ToolbarActionsModel::Observer>
      toolbar_observation_{this};
};

void EnsureShellListWatcher(Profile* profile) {
  static base::NoDestructor<
      std::map<Profile*, std::unique_ptr<ShellListWatcher>>>
      watchers;
  if (!profile || watchers->contains(profile)) {
    return;
  }
  watchers->emplace(profile, std::make_unique<ShellListWatcher>(profile));
}

void SendExtensionActions(gfx::AcceleratedWidget widget,
                          BrowserWindowInterface* browser,
                          const base::DictValue& command) {
  base::ListValue items;
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  EnsureShellListWatcher(profile);
  // The shell draws these at 32vp and is the only side that knows the
  // density, so it says how many pixels that is. 32 when it says nothing,
  // which is right at 1x and merely soft above it.
  const int icon_size_px = command.FindInt("iconSizePx").value_or(32);
  ToolbarActionsModel* model = profile ? ToolbarActionsModel::Get(profile)
                                       : nullptr;
  if (model) {
    extensions::ExtensionActionManager* actions =
        extensions::ExtensionActionManager::Get(profile);
    extensions::ExtensionRegistry* registry =
        extensions::ExtensionRegistry::Get(profile);
    content::WebContents* active =
        browser->GetTabStripModel()->GetActiveWebContents();
    // Per-tab state -- a badge, a greyed-out icon -- is keyed on the tab the
    // user is looking at.
    const int tab_id =
        active ? sessions::SessionTabHelper::IdForTab(active).id() : -1;

    for (const ToolbarActionsModel::ActionId& id : model->action_ids()) {
      const extensions::Extension* extension =
          registry ? registry->enabled_extensions().GetByID(id) : nullptr;
      if (!extension) {
        continue;
      }
      extensions::ExtensionAction* action =
          actions ? actions->GetExtensionAction(*extension) : nullptr;
      base::DictValue item;
      item.Set("id", id);
      item.Set("name", extension->name());
      // The page draws the extension's **logo**, not its toolbar button.
      // Many extensions ship a monochrome action icon (floccus is one: a grey
      // cloud) and a colour logo under "icons" -- chrome://extensions shows the
      // logo, and the shell looked wrong next to it (grey on an enabled row).
      // So: manifest icon first, action icon only when the manifest declares
      // none (extensions that only set action.default_icon).
      // The manifest icon loads asynchronously and reports OnIconUpdated /
      // extensionActionsChanged when it lands, and the shell refetches then.
      gfx::Image icon =
          chrome::ohos::ExtensionManifestIcon(profile, *extension, icon_size_px);
      if (icon.IsEmpty()) {
        ExtensionIconSource* icons = IconSourceFor(profile, *extension, action);
        icon = icons ? icons->GetIcon(tab_id) : gfx::Image();
      }
      item.Set("iconPngBase64", EncodeExtensionIcon(icon, icon_size_px));
      item.Set("badgeText",
               action ? action->GetDisplayBadgeText(tab_id) : std::string());
      // #AARRGGBB, which is what the shell's colour parser takes.
      item.Set("badgeColor",
               base::StringPrintf(
                   "#%08X",
                   action ? action->GetBadgeBackgroundColor(tab_id) : 0u));
      item.Set("enabled", action ? action->GetIsVisible(tab_id) : true);
      item.Set("pinned", model->IsActionPinned(id));
      chrome::ohos::AddExtensionPageFields(profile, *extension, &item);
      items.Append(std::move(item));
    }

    // The toolbar model holds enabled extensions only. An extensions page
    // lists the switched-off ones too, after the others, greyed out by the
    // shell: `enabled` and `userEnabled` are both false.
    for (const scoped_refptr<const extensions::Extension>& extension :
         chrome::ohos::DisabledExtensionsForPage(profile)) {
      extensions::ExtensionAction* action =
          actions ? actions->GetExtensionAction(*extension) : nullptr;
      base::DictValue item;
      item.Set("id", extension->id());
      item.Set("name", extension->name());
      // Same order as the enabled rows above: the logo, then the action icon.
      gfx::Image icon =
          chrome::ohos::ExtensionManifestIcon(profile, *extension, icon_size_px);
      if (icon.IsEmpty()) {
        ExtensionIconSource* icons = IconSourceFor(profile, *extension, action);
        icon = icons ? icons->GetIcon(tab_id) : gfx::Image();
      }
      item.Set("iconPngBase64", EncodeExtensionIcon(icon, icon_size_px));
      item.Set("badgeText", std::string());
      item.Set("badgeColor", "#00000000");
      item.Set("enabled", false);
      item.Set("pinned", model->IsActionPinned(extension->id()));
      chrome::ohos::AddExtensionPageFields(profile, *extension, &item);
      items.Append(std::move(item));
    }
  }
  base::DictValue event;
  event.Set("event", "extensionActions");
  event.Set("requestId", command.FindInt("requestId").value_or(0));
  // Said for each request: the shell timed out waiting for several of these,
  // and this tells whether the request arrived and was answered.
  LOG(WARNING) << "OHOS extension actions: request "
               << command.FindInt("requestId").value_or(0) << " answered with "
               << items.size() << " items";
  event.Set("items", std::move(items));
  DispatchRuntimeEvent(widget, std::move(event));
}

// Where to put the popup, in screen coordinates.
//
// The shell draws the toolbar, so it is the only side that knows where the
// button is, and it reports that under the same two names the install bubble
// already uses: the extension's own button when it is pinned, the extensions
// button otherwise.
//
// A phone has no toolbar to pin anything to: the popup is anchored at the
// bottom of the screen, clear of the shell's dock, and opens upward
// (BOTTOM_CENTER). Content scrolls inside when it would run past the screen.
struct ExtensionPopupAnchor {
  gfx::Rect rect;
  views::BubbleBorder::Arrow arrow;
};

ExtensionPopupAnchor ExtensionPopupAnchorFor(BrowserWindowInterface* browser,
                                             views::Widget* parent,
                                             const std::string& extension_id) {
  const gfx::AcceleratedWidget widget = GetBrowserWidget(browser);
  const gfx::Rect window = parent->GetWindowBoundsInScreen();

  gfx::Rect rect =
      GetAuraShellAnchorRect(widget, base::StrCat({"extension:", extension_id}));
  if (rect.IsEmpty()) {
    rect = GetAuraShellAnchorRect(widget, "extensions");
  }
  if (!rect.IsEmpty()) {
    // Relative to the page's component (GetAuraShellAnchorRect takes the
    // shell's window coordinates there); a bubble anchors in screen ones.
    rect.Offset(window.OffsetFromOrigin());
    return {rect, views::BubbleBorder::TOP_RIGHT};
  }

  // Nothing reported -- a phone, with no toolbar to point at: a point at
  // the middle of the window's width, clear of the shell's dock, so the popup
  // opens upward from there, centred. The dock hides with the page and is
  // therefore not always in the page's bottom inset; it is showing whenever
  // an extension button is tapped. Clear its largest footprint: dock extent
  // (60vp classic, 48vp chrome) + float margin (16vp) + bottom safe area
  // (28vp) = 92vp. A constant floor keeps the popup's bottom from moving with
  // the dock's visibility or the page's viewport inset.
  int bottom_inset = 0;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    auto inset = state.viewport_bottom_inset.find(widget);
    if (inset != state.viewport_bottom_inset.end()) {
      bottom_inset = inset->second;
    }
    if (!IsWebAppBrowser(browser)) {
      bottom_inset += state.GetControlsLocked(widget).bottom_height;
    }
  }
  constexpr int kDockCover = 92;
  const int reserved = std::max(bottom_inset, kDockCover);
  const gfx::Rect screen_bounds =
      display::Screen::Get()
          ->GetDisplayNearestPoint(window.CenterPoint())
          .bounds();
  return {gfx::Rect(window.CenterPoint().x(),
                    screen_bounds.bottom() - reserved, 0, 0),
          views::BubbleBorder::BOTTOM_CENTER};
}

// The same thing as clicking the button on Chromium's toolbar: the extension
// gets its onClicked event, or its popup opens -- drawn by Chromium, anchored
// at wherever the shell said it put the button.
// --- Installing a downloaded .crx. -------------------------------------------
//
// Sites other than the web store offer extensions as .crx links. Chromium
// will not install from a link on another site -- it downloads the file
// instead, which is upstream's rule and stays. The shell then offers to
// install what arrived, and this is what "Install" does: the same install
// chrome://extensions runs for a dropped file, Chromium's own confirmation
// dialog included, allowed off the store for the same reason -- the reader
// chose this file themselves.

// What went wrong, as a word the shell can switch on. `message` in the event
// is Chromium's own sentence for it, already in the reader's language.
std::string_view ExtensionInstallFailureReason(
    const extensions::CrxInstallError& error) {
  using extensions::CrxInstallErrorDetail;
  if (error.type() ==
          extensions::CrxInstallErrorType::SANDBOXED_UNPACKER_FAILURE) {
    return error.sandbox_failure_detail() ==
                   extensions::SandboxedUnpackerFailureReason::
                       CRX_FILE_NOT_READABLE
               ? "notFound"
               : "invalid";
  }
  switch (error.detail()) {
    case CrxInstallErrorDetail::USER_CANCELED:
    case CrxInstallErrorDetail::USER_ABORTED:
      return "cancelled";
    case CrxInstallErrorDetail::DISALLOWED_BY_POLICY:
    case CrxInstallErrorDetail::EXTENSION_IS_BLOCKLISTED:
    case CrxInstallErrorDetail::INSTALL_NOT_ENABLED:
    case CrxInstallErrorDetail::OFFSTORE_INSTALL_DISALLOWED:
    case CrxInstallErrorDetail::KIOSK_MODE_ONLY:
      return "blocked";
    case CrxInstallErrorDetail::UNSUPPORTED_REQUIREMENTS:
      return "unsupported";
    case CrxInstallErrorDetail::MANIFEST_INVALID:
    case CrxInstallErrorDetail::CANT_LOAD_EXTENSION:
      return "invalid";
    case CrxInstallErrorDetail::CANT_DOWNGRADE_VERSION:
      return "newerInstalled";
    default:
      return "other";
  }
}

void DispatchExtensionInstallFailed(gfx::AcceleratedWidget widget,
                                    const std::string& path,
                                    std::string_view reason,
                                    const std::u16string& message) {
  const std::string message_utf8 = base::UTF16ToUTF8(message);
  LOG(WARNING) << "OHOS extension install failed: reason=" << reason
               << " message=" << message_utf8;
  base::DictValue event;
  event.Set("event", "extensionInstallFailed");
  event.Set("path", path);
  event.Set("reason", reason);
  event.Set("message", message_utf8);
  DispatchRuntimeEvent(widget, std::move(event));
}

// installExtensionFromFile { path }. Success is extensionActionsChanged,
// which the toolbar model already sends when the extension arrives.
void InstallExtensionFromFile(gfx::AcceleratedWidget widget,
                              BrowserWindowInterface* browser,
                              const base::DictValue& command) {
  const std::string* path_value = command.FindString("path");
  const std::string path = path_value ? *path_value : std::string();
  const base::FilePath file = base::FilePath::FromUTF8Unsafe(path);
  content::WebContents* active =
      browser ? browser->GetTabStripModel()->GetActiveWebContents() : nullptr;
  if (path.empty() || !file.IsAbsolute() || file.ReferencesParent()) {
    DispatchExtensionInstallFailed(widget, path, "notFound", u"");
    return;
  }
  // A zip is an unpacked extension in transit -- what the extensions page
  // takes for a dropped .zip (DeveloperPrivateInstallDroppedFileFunction):
  // unzip it into the unpacked extensions directory and let the extension
  // service pick it up from there. Only the shape of the install differs;
  // the reader chose the file themselves either way.
  const bool is_zip = file.MatchesExtension(FILE_PATH_LITERAL(".zip"));
  if (!is_zip && !file.MatchesExtension(FILE_PATH_LITERAL(".crx"))) {
    DispatchExtensionInstallFailed(widget, path, "notCrx", u"");
    return;
  }
  if (!browser || (!active && !is_zip)) {
    DispatchExtensionInstallFailed(widget, path, "other", u"");
    return;
  }

  if (is_zip) {
    extensions::ExtensionRegistrar* registrar =
        extensions::ExtensionRegistrar::Get(browser->GetProfile());
    extensions::ZipFileInstaller::DoneCallback register_cb =
        extensions::MakeRegisterInExtensionServiceCallback(
            browser->GetProfile());
    extensions::ZipFileInstaller::Create(
        extensions::GetExtensionFileTaskRunner(),
        base::BindOnce(
            [](gfx::AcceleratedWidget widget, std::string path,
               extensions::ZipFileInstaller::DoneCallback inner,
               const base::FilePath& zip_file, const base::FilePath& unzip_dir,
               const std::string& error) {
              if (!error.empty()) {
                // .zip 不走确认框，失败时若只留给注册回调，外壳会一直停在
                // 「正在安装…」且用户看不到任何反馈——这里补一条失败事件。
                DispatchExtensionInstallFailed(
                    widget, path, "other",
                    base::UTF8ToUTF16(error.substr(0, 200)));
              }
              std::move(inner).Run(zip_file, unzip_dir, error);
            },
            widget, path, std::move(register_cb)))
        ->InstallZipFileToUnpackedExtensionsDir(
            file, registrar->unpacked_install_directory());
    return;
  }

  // As DeveloperPrivateInstallDroppedFileFunction does it.
  auto prompt = std::make_unique<ExtensionInstallPrompt>(
      active, std::make_unique<extensions::InstallPromptData>(
                  extensions::InstallPromptData::UNSET_PROMPT_TYPE));
  scoped_refptr<extensions::CrxInstaller> installer =
      extensions::CrxInstaller::Create(browser->GetProfile(),
                                       std::move(prompt));
  installer->set_error_on_unsupported_requirements(true);
  installer->set_off_store_install_allow_reason(
      extensions::CrxInstaller::OffStoreInstallAllowedFromSettingsPage);
  installer->set_install_immediately(true);
  installer->AddInstallerCallback(base::BindOnce(
      [](gfx::AcceleratedWidget widget, std::string path,
         const std::optional<extensions::CrxInstallError>& error) {
        if (!error) {
          LOG(WARNING) << "OHOS extension installed from file";
          return;
        }
        DispatchExtensionInstallFailed(widget, path,
                                       ExtensionInstallFailureReason(*error),
                                       error->message());
      },
      widget, path));
  installer->InstallCrx(file);
}

namespace {

// Set while RunExtensionAction tears down the previous popup before opening a
// new one. That teardown is a replacement, not the user closing the popup, and
// must not reach the shell: the shell would clear the home-surface hold that
// the popup about to open depends on.
bool g_replacing_extension_popup = false;

// A sheet behind the popup: hides what is underneath and closes the popup on a
// tap outside the popup's own controls. It is the contents view of a top-level,
// non-activatable Widget (CreatePopupScrim), so it sits above the shell's tile
// page; a sub-view of the browser window would stay below it. Activation stays
// off: an activatable second window makes taps on the popup's controls read as
// outside taps.
class PopupScrimView : public views::View {
  METADATA_HEADER(PopupScrimView, views::View)

 public:
  explicit PopupScrimView(base::OnceClosure on_tap, SkColor color)
      : on_tap_(std::move(on_tap)) {
    SetFocusBehavior(FocusBehavior::NEVER);
    SetCanProcessEventsWithinSubtree(true);
    SetBackground(views::CreateSolidBackground(color));
  }
  PopupScrimView(const PopupScrimView&) = delete;
  PopupScrimView& operator=(const PopupScrimView&) = delete;

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (on_tap_) {
      std::move(on_tap_).Run();
    }
    return true;
  }
  // OnTouchEvent is final on this View version, so touch taps arrive as gesture
  // events instead. A tap is what closes the popup here.
  void OnGestureEvent(ui::GestureEvent* event) override {
    if (event->type() == ui::EventType::kGestureTap && on_tap_) {
      std::move(on_tap_).Run();  // deletion is deferred; safe to return after
    }
  }

 private:
  base::OnceClosure on_tap_;
};

BEGIN_METADATA(PopupScrimView)
END_METADATA

// Builds the popup's scrim as a full-screen, non-activatable top-level window
// stacked just beneath the popup, on the popup's own layer so it sits above the
// shell's tile page. Activation stays off so the popup keeps focus and its
// controls stay tappable.
//
// dim_home: on the home/tile surface the sheet is an opaque, theme-coloured
// cover that hides the native tiles; on a web page it is fully transparent --
// the page stays visible, but an outside tap still dismisses the popup.
views::Widget* CreatePopupScrim(views::Widget* browser_widget,
                                 views::Widget* popup_widget,
                                 bool dim_home) {
  if (!browser_widget || !popup_widget) {
    return nullptr;
  }
  views::Widget::InitParams params(
      views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.accept_events = true;
  params.z_order = ui::ZOrderLevel::kFloatingWindow;
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.parent = browser_widget->GetNativeWindow();
  params.name = "ExtensionPopupScrim";
  params.bounds = browser_widget->GetRootView()->GetLocalBounds();
  auto* scrim_widget = new views::Widget();
  scrim_widget->Init(std::move(params));
  // Home: opaque, theme-coloured cover that hides the tiles. Web page:
  // transparent, so the page stays visible (an outside tap still dismisses).
  SkColor scrim_color;
  if (dim_home) {
    const bool dark =
        ui::NativeTheme::GetInstanceForNativeUi()->preferred_color_scheme() ==
        ui::NativeTheme::PreferredColorScheme::kDark;
    scrim_color = dark ? SkColorSetARGB(0xFF, 0x14, 0x14, 0x16)
                       : SkColorSetARGB(0xFF, 0xF2, 0xF2, 0xF4);
  } else {
    scrim_color = SkColorSetARGB(0x00, 0, 0, 0);
  }
  // Weak: the sheet can outlive the popup for a frame while its Close() is
  // pending, and a tap in that gap must not reach a freed widget.
  scrim_widget->SetContentsView(std::make_unique<PopupScrimView>(
      base::BindOnce(
          [](base::WeakPtr<views::Widget> pw) {
            if (pw && !pw->IsClosed()) {
              pw->Close();
            }
          },
          popup_widget->GetWeakPtr()),
      scrim_color));
  // Keep the popup above the sheet so its controls stay on top and tappable; the
  // sheet only receives the taps that land outside the popup, which close it.
  popup_widget->StackAboveWidget(scrim_widget);
  scrim_widget->Show();
  return scrim_widget;
}

// Watches an extension popup's widget. The popup is drawn by Chromium on the
// Web layer, below the shell's home surface; opening it makes the shell drop
// the home-surface hold (auraPopupHomeHold) so the popup is not covered. There
// is no ArkTS-side signal when the popup closes (outside tap, Escape, or the
// extension's own window.close()), so we watch the widget here and tell the
// shell the moment it is destroyed -- the shell then restores the home surface
// immediately instead of waiting for the 8-second fallback.
class ExtensionPopupCloseWatcher : public views::WidgetObserver {
 public:
  ExtensionPopupCloseWatcher(views::Widget* widget,
                             views::Widget* scrim,
                             Profile* profile,
                             const std::string& extension_id)
      : scrim_view_(scrim),
        profile_(profile),
        extension_id_(extension_id) {
    observation_.Observe(widget);
  }
  ExtensionPopupCloseWatcher(const ExtensionPopupCloseWatcher&) = delete;
  ExtensionPopupCloseWatcher& operator=(const ExtensionPopupCloseWatcher&) =
      delete;

  void OnWidgetDestroyed(views::Widget* widget) override {
    // Two teardowns are not "the user closed the popup": the previous popup
    // being replaced before a new one opens (g_replacing_extension_popup), and
    // a widget that is no longer the most recent popup. Neither may reach the
    // shell -- it would clear the home-surface hold the new popup needs, and
    // the shell cannot tell the popups apart (the event only carries the
    // extension id). Only a real close is reported.
    if (!g_replacing_extension_popup) {
      ExtensionPopup* latest = ExtensionPopup::last_popup_for_testing();
      if (!latest || !latest->GetWidget() || latest->GetWidget() == widget) {
        NotifyAuraShellExtensionPopupClosed(profile_, extension_id_);
      }
    }
    // Tear the sheet down with the popup. An outside tap already closes it;
    // this covers Escape, window.close() and replacement.
    if (scrim_view_) {
      views::Widget* scrim = scrim_view_;
      scrim_view_ = nullptr;
      if (!scrim->IsClosed()) {
        scrim->Close();
      }
    }
    // Safe: we were already notified (OnWidgetDestroyed is the last call in the
    // widget's observer sweep); ScopedObservation removes us before we free.
    delete this;
  }

 private:
  ~ExtensionPopupCloseWatcher() override = default;

  // Top-level, non-activatable Widget stacked beneath the popup; closes on an
  // outside tap and is torn down with the popup. Null when none was attached.
  raw_ptr<views::Widget> scrim_view_ = nullptr;
  raw_ptr<Profile> profile_;
  std::string extension_id_;
  base::ScopedObservation<views::Widget, views::WidgetObserver> observation_{
      this};
};

}  // namespace

void RunExtensionAction(BrowserWindowInterface* browser,
                        const base::DictValue& command) {
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  const std::string* id = command.FindString("id");
  content::WebContents* active =
      browser ? browser->GetTabStripModel()->GetActiveWebContents() : nullptr;
  // 诊断「点扩展没反应」：这条链路上所有早退都是静默的，先让每一步可见。
  LOG(WARNING) << "OHOS extension popup: entry browser="
               << (browser ? 1 : 0) << " id="
               << (id ? *id : std::string("(null)")) << " active="
               << (active ? 1 : 0);
  if (!profile || !id || id->empty() || !active) {
    LOG(WARNING) << "OHOS extension popup: drop at entry args";
    return;
  }
  extensions::ExtensionRegistry* registry =
      extensions::ExtensionRegistry::Get(profile);
  const extensions::Extension* extension =
      registry ? registry->enabled_extensions().GetByID(*id) : nullptr;
  extensions::ExtensionActionRunner* runner =
      extensions::ExtensionActionRunner::GetForWebContents(active);
  if (!extension || !runner) {
    LOG(WARNING) << "OHOS extension popup: drop extension="
                 << (extension ? 1 : 0) << " runner=" << (runner ? 1 : 0);
    return;
  }

  // RunAction says what the click should do. Dropping that answer is why
  // clicking a pinned button did nothing at all for every extension whose
  // action is a popup rather than an onClicked listener: the listener case
  // works because RunAction has already dispatched the event by the time it
  // returns, and the popup case is left for the caller to open. Upstream
  // does this in ExtensionActionViewModel::ExecuteUserAction().
  const extensions::ExtensionAction::ShowAction show_action =
      runner->RunAction(extension, /*grant_tab_permissions=*/true);
  LOG(WARNING) << "OHOS extension popup: RunAction -> "
               << static_cast<int>(show_action);
  if (show_action != extensions::ExtensionAction::ShowAction::kShowPopup) {
    return;
  }

  extensions::ExtensionActionManager* actions =
      extensions::ExtensionActionManager::Get(profile);
  extensions::ExtensionAction* action =
      actions ? actions->GetExtensionAction(*extension) : nullptr;
  const int tab_id = sessions::SessionTabHelper::IdForTab(active).id();
  if (!action || !action->HasPopup(tab_id)) {
    LOG(WARNING) << "OHOS extension popup: drop HasPopup action="
                 << (action ? 1 : 0) << " tab_id=" << tab_id;
    return;
  }

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  views::Widget* parent = browser_view ? browser_view->GetWidget() : nullptr;
  if (!parent) {
    LOG(WARNING) << "OHOS extension popup: drop no parent widget";
    return;
  }

  std::unique_ptr<extensions::ExtensionViewHost> host =
      extensions::ExtensionViewHostFactory::CreatePopupHost(
          *extension, action->GetPopupUrl(tab_id), browser);
  if (!host) {
    LOG(WARNING) << "OHOS extension popup: drop CreatePopupHost";
    return;
  }

  const ExtensionPopupAnchor anchor =
      ExtensionPopupAnchorFor(browser, parent, *id);
  LOG(WARNING) << "OHOS extension popup: anchor rect=" << anchor.rect.ToString()
               << " arrow=" << static_cast<int>(anchor.arrow);

  // A scrim behind the popup, on the popup's own layer so it covers the shell's
  // tile page (CreatePopupScrim). Only the home surface gets a visible cover;
  // on a web page it is transparent but still dismisses on an outside tap.

  // Only one popup window may exist at a time. Reopening the action without
  // closing the old popup (tap the menu, then the extension again) leaves two
  // bubbles stacked; taps on the new one land on the old window and are read as
  // an outside tap, so the new popup closes on the first touch and none of its
  // controls respond. Measured on the phone: the second popup closed on a tap
  // in its centre, while the first one worked. Close the previous popup first;
  // the flag keeps that teardown from clearing the home-surface hold the new
  // popup is about to take.
  if (ExtensionPopup* previous = ExtensionPopup::last_popup_for_testing()) {
    if (views::Widget* previous_widget = previous->GetWidget()) {
      LOG(WARNING) << "OHOS extension popup: closing the previous popup first";
      g_replacing_extension_popup = true;
      previous_widget->CloseNow();
      g_replacing_extension_popup = false;
    }
  }

  ExtensionPopup::ShowPopupAtShellRect(browser, std::move(host), parent,
                                       anchor.rect, anchor.arrow,
                                       PopupShowAction::kShow,
                                       ShowPopupCallback());

  // Watch the popup's widget so the shell learns the instant it closes and can
  // restore the home surface without waiting for the 8-second timeout fallback.
  // last_popup_for_testing() is the popup we just created (set in its ctor,
  // synchronously, before ShowPopupAtShellRect returns).
  ExtensionPopup* popup = ExtensionPopup::last_popup_for_testing();
  views::Widget* popup_widget = popup ? popup->GetWidget() : nullptr;
  LOG(WARNING) << "OHOS extension popup: shown widget="
               << (popup_widget ? 1 : 0);
  if (popup_widget) {
    // Dim the home surface (chrome://newtab) so the tiles are hidden; on a web
    // page keep the sheet transparent.
    const GURL& page_url =
        active ? active->GetLastCommittedURL() : GURL::EmptyGURL();
    const bool on_home =
        page_url.SchemeIs("chrome") && page_url.host() == "newtab";
    views::Widget* scrim = CreatePopupScrim(parent, popup_widget, on_home);
    new ExtensionPopupCloseWatcher(popup_widget, scrim, profile, *id);
  }
}

// Closes an extension popup opened by runExtensionAction. The popup lives in
// its own views::Widget, above the web layer and below the shell's pages, so
// the ArkTS side can neither close it nor tell it apart; the shell calls this
// when the reader asks for Home (home key / back on the home surface) instead
// of having to tap the blank scrim first. Closing the widget runs the same
// ExtensionPopupCloseWatcher path as an outside tap: the scrim tears down and
// the shell gets extensionPopupClosed (clearing its auraPopupHomeHold).
void CloseExtensionPopupForShell() {
  ExtensionPopup* popup = ExtensionPopup::last_popup_for_testing();
  views::Widget* widget = popup ? popup->GetWidget() : nullptr;
  if (!widget || widget->IsClosed()) {
    VLOG(1) << "OHOS extension popup: close requested, none open";
    return;
  }
  LOG(WARNING) << "OHOS extension popup: close requested widget=1";
  widget->Close();
}

void SetExtensionPinned(BrowserWindowInterface* browser,
                        const base::DictValue& command) {
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  ToolbarActionsModel* model = profile ? ToolbarActionsModel::Get(profile)
                                       : nullptr;
  const std::string* id = command.FindString("id");
  if (model && id && !id->empty()) {
    model->SetActionVisibility(*id,
                               command.FindBool("pinned").value_or(false));
  }
}

// --- Tab thumbnails. ------------------------------------------------------
//
// The tab grid draws a picture of each tab. The current one can be captured on
// demand; a background tab has no live surface to capture, so the last picture
// taken of it -- when it was last on screen -- is kept and handed back.

// Twelve of them. A phone's grid is two columns of about 170vp at 4:3, which
// at three times density is roughly 510x382 and 100-200KB of PNG each, so
// this is a couple of megabytes. Tabs past that draw a placeholder, which is
// what the shell shows for a tab it has never seen either.
constexpr size_t kMaxCachedThumbnails = 12;

// Wide enough to look right on the grid without paying for the whole screen.
constexpr int kMaxThumbnailWidthPx = 720;
// Width over height of the picture, unless the shell asks for another shape
// (getTabThumbnails "aspect"): a portrait card wants more of the page. The
// range keeps a bad value from asking for a sliver or a whole long page.
constexpr double kThumbnailAspect = 4.0 / 3.0;
constexpr double kMinThumbnailAspect = 0.4;
constexpr double kMaxThumbnailAspect = 2.5;

base::LRUCache<std::string, std::string>& ThumbnailCache() {
  static base::NoDestructor<base::LRUCache<std::string, std::string>> cache(
      kMaxCachedThumbnails);
  return *cache;
}

// Incognito pictures live here and nowhere else: this cache is in memory and
// is emptied when the last incognito window goes.
std::set<std::string>& IncognitoThumbnailIds() {
  static base::NoDestructor<std::set<std::string>> ids;
  return *ids;
}

std::string EncodeThumbnail(const SkBitmap& bitmap) {
  if (bitmap.drawsNothing()) {
    return std::string();
  }
  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, /*discard_transparency=*/true);
  return png ? base::Base64Encode(*png) : std::string();
}

gfx::Size ThumbnailSizeFor(content::RenderWidgetHostView* view,
                           double width_vp,
                           float scale,
                           double aspect) {
  const int width = std::clamp(
      static_cast<int>(width_vp * scale), 64, kMaxThumbnailWidthPx);
  return gfx::Size(width, static_cast<int>(width / aspect));
}

// The top of the page, cropped to the card's shape rather than squashed into
// it: a squashed screenshot reads as a broken image.
gfx::Rect ThumbnailSourceRect(const gfx::Size& view_size, double aspect) {
  const int height = std::min(
      view_size.height(), static_cast<int>(view_size.width() / aspect));
  return gfx::Rect(0, 0, view_size.width(), std::max(height, 1));
}

void RememberThumbnail(content::WebContents* contents,
                       const std::string& id,
                       const std::string& png_base64) {
  if (png_base64.empty()) {
    return;
  }
  ThumbnailCache().Put(id, png_base64);
  if (contents && contents->GetBrowserContext() &&
      contents->GetBrowserContext()->IsOffTheRecord()) {
    IncognitoThumbnailIds().insert(id);
  }
}

// When each tab's cached picture was taken, and of what: the same tab, size,
// crop and page asked for again this soon gets the picture just taken. The
// shell asks for the current tab when it settles and again when the grid
// opens, often within a second of each other.
constexpr base::TimeDelta kThumbnailReuseWindow = base::Seconds(1);

struct RecentThumbnail {
  std::string key;
  base::TimeTicks taken;
  // The capture it came from; see NextThumbnailCapture().
  uint64_t capture = 0;
};

// Captures are numbered as they start. Their answers come back in any order
// -- encoding runs on the thread pool -- and a number is how an answer knows
// whether a later capture has overtaken it.
uint64_t NextThumbnailCapture() {
  static uint64_t last = 0;
  return ++last;
}

std::map<std::string, RecentThumbnail>& RecentThumbnails() {
  static base::NoDestructor<std::map<std::string, RecentThumbnail>> recent;
  return *recent;
}

void ForgetIncognitoThumbnails() {
  for (const std::string& id : IncognitoThumbnailIds()) {
    ThumbnailCache().Erase(ThumbnailCache().Peek(id));
    RecentThumbnails().erase(id);
  }
  IncognitoThumbnailIds().clear();
}

// Collects a batch of thumbnails and answers exactly once, the same bargain
// the favicon batch makes: a capture that never comes back must not leave the
// grid empty forever.
class ThumbnailBatch : public base::RefCounted<ThumbnailBatch> {
 public:
  ThumbnailBatch(gfx::AcceleratedWidget widget, int request_id, size_t expected)
      : widget_(widget), request_id_(request_id), remaining_(expected) {}

  ThumbnailBatch(const ThumbnailBatch&) = delete;
  ThumbnailBatch& operator=(const ThumbnailBatch&) = delete;

  void Add(std::string id, std::string png_base64) {
    if (!sent_ && !png_base64.empty()) {
      base::DictValue item;
      item.Set("id", std::move(id));
      item.Set("pngBase64", std::move(png_base64));
      items_.Append(std::move(item));
    }
    if (remaining_ > 0 && --remaining_ == 0) {
      Send();
    }
  }

  void SendWhatArrived() { Send(); }

 private:
  friend class base::RefCounted<ThumbnailBatch>;
  ~ThumbnailBatch() = default;

  void Send() {
    if (std::exchange(sent_, true)) {
      return;
    }
    base::DictValue event;
    event.Set("event", "tabThumbnails");
    event.Set("requestId", request_id_);
    event.Set("items", std::move(items_));
    DispatchRuntimeEvent(widget_, std::move(event));
  }

  const gfx::AcceleratedWidget widget_;
  const int request_id_;
  size_t remaining_;
  bool sent_ = false;
  base::ListValue items_;
};

// Requests waiting on a capture already under way, by capture key. One
// CopyFromSurface and one encode answer all of them.
using ThumbnailWaiter = base::OnceCallback<void(std::string png_base64)>;

struct PendingThumbnail {
  base::TimeTicks started;
  // The capture these waiters are waiting on. A capture given up on and
  // started again gets a new number, and the old one's answer is not theirs.
  uint64_t capture = 0;
  std::vector<ThumbnailWaiter> waiters;
};

// A capture is given up on after this long and asked for again, so one whose
// answer never comes cannot hold every later request for that tab.
constexpr base::TimeDelta kThumbnailCaptureGiveUp = base::Seconds(3);

std::map<std::string, PendingThumbnail>& PendingThumbnails() {
  static base::NoDestructor<std::map<std::string, PendingThumbnail>> pending;
  return *pending;
}

void FinishThumbnailCapture(base::WeakPtr<content::WebContents> contents,
                            std::string id,
                            std::string key,
                            uint64_t capture,
                            std::string png) {
  // Kept only while the tab is there to say whether it is incognito: a
  // picture of an incognito page must not outlive its window in this cache.
  // And only if no later capture of the tab is in it already: a picture of
  // the page before a navigation, finishing late, must not replace one of the
  // page after it.
  std::map<std::string, RecentThumbnail>& recent = RecentThumbnails();
  auto previous = recent.find(id);
  const bool newest =
      previous == recent.end() || previous->second.capture < capture;
  if (!png.empty() && contents && newest) {
    RememberThumbnail(contents.get(), id, png);
    if (recent.size() > 4 * kMaxCachedThumbnails) {
      recent.clear();
    }
    recent[id] = {key, base::TimeTicks::Now(), capture};
  }
  if (png.empty()) {
    // Fall back to whatever was last seen of this tab rather than nothing.
    auto cached = ThumbnailCache().Get(id);
    if (cached != ThumbnailCache().end()) {
      png = cached->second;
    }
  }
  auto waiting = PendingThumbnails().find(key);
  if (waiting == PendingThumbnails().end() ||
      waiting->second.capture != capture) {
    // Given up on and started again: the waiters belong to the new capture.
    return;
  }
  std::vector<ThumbnailWaiter> waiters = std::move(waiting->second.waiters);
  PendingThumbnails().erase(waiting);
  for (ThumbnailWaiter& waiter : waiters) {
    std::move(waiter).Run(png);
  }
}

// PNG and Base64 off the UI thread: at grid size they took long enough to
// hold touch input back, once per tab switch now that the shell keeps its own
// pictures.
void OnThumbnailCaptured(base::WeakPtr<content::WebContents> contents,
                         std::string id,
                         std::string key,
                         uint64_t capture,
                         const content::CopyFromSurfaceResult& result) {
  if (!result.has_value()) {
    FinishThumbnailCapture(std::move(contents), std::move(id), std::move(key),
                           capture, std::string());
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&EncodeThumbnail, result.value().bitmap),
      base::BindOnce(&FinishThumbnailCapture, std::move(contents),
                     std::move(id), std::move(key), capture));
}

void SendTabThumbnails(gfx::AcceleratedWidget widget,
                       TabStripModel* tabs,
                       const base::DictValue& command) {
  const int request_id = command.FindInt("requestId").value_or(0);
  const double width_vp = command.FindDouble("widthVp").value_or(170.0);
  const double aspect =
      std::clamp(command.FindDouble("aspect").value_or(kThumbnailAspect),
                 kMinThumbnailAspect, kMaxThumbnailAspect);
  const base::ListValue* ids = command.FindList("ids");
  std::vector<std::pair<std::string, content::WebContents*>> wanted;
  if (ids) {
    for (const base::Value& value : *ids) {
      const std::string* id = value.GetIfString();
      if (id && !id->empty()) {
        wanted.emplace_back(*id, FindTabById(tabs, id));
      }
    }
  }

  auto batch = base::MakeRefCounted<ThumbnailBatch>(widget, request_id,
                                                    wanted.size());
  if (wanted.empty()) {
    batch->SendWhatArrived();
    return;
  }

  display::Screen* screen = display::Screen::Get();
  const float scale =
      screen ? screen->GetPrimaryDisplay().device_scale_factor() : 1.0f;
  content::WebContents* active = tabs ? tabs->GetActiveWebContents() : nullptr;

  for (auto& [id, contents] : wanted) {
    content::RenderWidgetHostView* view =
        contents ? contents->GetRenderWidgetHostView() : nullptr;
    // Only the tab on screen has a surface to copy. A background tab answers
    // from the picture taken when it was last current, which is what the grid
    // is showing anyway.
    if (contents != active || !view || !view->IsSurfaceAvailableForCopy()) {
      auto cached = ThumbnailCache().Get(id);
      batch->Add(id, cached != ThumbnailCache().end() ? cached->second
                                                      : std::string());
      continue;
    }
    const gfx::Rect source =
        ThumbnailSourceRect(view->GetVisibleViewportSize(), aspect);
    const gfx::Size output = ThumbnailSizeFor(view, width_vp, scale, aspect);
    const content::NavigationEntry* entry =
        contents->GetController().GetLastCommittedEntry();
    const std::string key = base::StrCat(
        {id, "|", source.ToString(), "|", output.ToString(), "|",
         base::NumberToString(entry ? entry->GetUniqueID() : 0)});

    auto recent = RecentThumbnails().find(id);
    if (recent != RecentThumbnails().end() && recent->second.key == key &&
        base::TimeTicks::Now() - recent->second.taken <
            kThumbnailReuseWindow) {
      auto cached = ThumbnailCache().Get(id);
      if (cached != ThumbnailCache().end()) {
        batch->Add(id, cached->second);
        continue;
      }
    }

    PendingThumbnail& pending = PendingThumbnails()[key];
    const base::TimeTicks now = base::TimeTicks::Now();
    const bool in_flight = !pending.waiters.empty() &&
                           now - pending.started < kThumbnailCaptureGiveUp;
    pending.waiters.push_back(base::BindOnce(&ThumbnailBatch::Add, batch, id));
    if (in_flight) {
      continue;
    }
    pending.started = now;
    pending.capture = NextThumbnailCapture();
    view->CopyFromSurface(
        source, output, base::Seconds(2),
        base::BindOnce(&OnThumbnailCaptured, contents->GetWeakPtr(), id, key,
                       pending.capture));
  }
}

// --- Tab groups. ----------------------------------------------------------

// How the shell closes a tab. CLOSE_USER_GESTURE alone closes it and forgets
// it: nothing reaches TabRestoreService, so the tab is missing from recently
// closed and cannot be restored, which is what the group's undo depends on.
constexpr uint32_t kCloseAndRemember =
    TabCloseTypes::CLOSE_USER_GESTURE | TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB;

// Defined further down, beside the rest of the navigation helpers.
void NavigateOnUiThread(gfx::AcceleratedWidget widget,
                        GURL url,
                        ui::PageTransition transition,
                        int attempt);

// Dissolves this window's one-tab groups, if it is still open. Takes a widget
// rather than a TabStripModel because it runs after the snapshot that asked
// for it, by which time the window may have gone.
void DissolveSingleTabGroupsForWidget(gfx::AcceleratedWidget widget) {
  if (BrowserWindowInterface* browser = FindBrowserForWidget(widget)) {
    chrome::ohos::DissolveSingleTabGroups(browser->GetTabStripModel());
  }
}

// The group the shell named, or nullopt when it named none or named one this
// window does not have -- a group the reader closed while the command was in
// flight, or one belonging to another window.
std::optional<tab_groups::TabGroupId> FindGroupById(TabStripModel* tabs,
                                                    const std::string* id) {
  if (!tabs || !id || id->empty() || !tabs->SupportsTabGroups() ||
      !tabs->group_model()) {
    return std::nullopt;
  }
  for (const tab_groups::TabGroupId& group :
       tabs->group_model()->ListTabGroups()) {
    if (group.ToString() == *id) {
      return group;
    }
  }
  return std::nullopt;
}

// Puts tabs the shell names into one group, in the order it names them.
//
// For a shell that keeps its own list of pages and reopens them one by one on
// startup: Chromium's session has the groups, but nothing restored through it,
// so they have to be made again. Tabs already in a group leave it for this
// one. Fewer than two tabs is not a group and does nothing.
void GroupTabsById(TabStripModel* tabs, const base::DictValue& command) {
  const base::ListValue* ids = command.FindList("ids");
  if (!tabs || !ids || !tabs->SupportsTabGroups()) {
    return;
  }
  // Optional, and as long as `ids` when it is there: the tab that opened each
  // one, or an empty string for the pages the reader opened themselves. The
  // engine cannot work these out after a restart -- it tracks openers by
  // session id, and every one of these tabs is new -- so the shell, which
  // wrote down the relation before the shutdown, hands it back.
  const base::ListValue* opener_ids = command.FindList("openerIds");
  if (opener_ids && opener_ids->size() != ids->size()) {
    LOG(WARNING) << "OHOS tab groups: openerIds has " << opener_ids->size()
                 << " entries for " << ids->size() << " tabs, ignoring them";
    opener_ids = nullptr;
  }
  std::vector<int> indices;
  for (size_t at = 0; at < ids->size(); ++at) {
    const base::Value& id = (*ids)[at];
    if (!id.is_string()) {
      continue;
    }
    const std::string value = id.GetString();
    content::WebContents* contents = FindTabById(tabs, &value);
    if (!contents) {
      continue;
    }
    if (const std::optional<int> index =
            tabs->GetIndexOfWebContents(contents)) {
      indices.push_back(*index);
    }
    if (!opener_ids) {
      continue;
    }
    const base::Value& opener_id = (*opener_ids)[at];
    if (!opener_id.is_string() || opener_id.GetString().empty()) {
      continue;
    }
    const std::string opener_value = opener_id.GetString();
    chrome::ohos::RecordPageOpener(contents,
                                   FindTabById(tabs, &opener_value));
  }
  if (indices.size() < 2) {
    return;
  }
  // AddToNewGroup wants them in ascending order and moves them together
  // afterwards, so the group ends up in tab-strip order rather than in the
  // order the shell listed them. That is the same order the shell restored
  // them in, so the two agree.
  std::ranges::sort(indices);
  indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
  tabs->AddToNewGroup(indices);
}

// Close a tab the shell named, and afterwards go where it asked.
void CloseTabById(gfx::AcceleratedWidget widget,
                  TabStripModel* tabs,
                  const base::DictValue& command) {
  content::WebContents* target = FindTabById(tabs, command.FindString("id"));
  if (!target ||
      (command.Find("tabId") && target != tabs->GetActiveWebContents())) {
    return;
  }
  const int index = tabs->GetIndexOfWebContents(target);
  if (index == TabStripModel::kNoTab) {
    return;
  }
  // Read before the close: the tab is gone by the time it returns, and with
  // it the entry saying who opened it.
  content::WebContents* opener =
      command.FindBool("returnToOpener").value_or(false)
          ? chrome::ohos::PageOpenerOf(target)
          : nullptr;
  if (tabs->count() <= 1) {
    // The last tab closing would close the window. The shell expects a
    // browser to still be there, so the tab empties instead, which is what
    // closeTab has always done.
    NavigateOnUiThread(widget, GURL("chrome://newtab/"),
                       ui::PAGE_TRANSITION_TYPED, 0);
    return;
  }
  tabs->CloseWebContentsAt(index, kCloseAndRemember);
  if (!opener) {
    // Whatever Chromium picked. Its rule -- the tab to the right, or the one
    // that opened this one if it knows -- is the same rule every browser
    // uses and there is no reason to have a different one.
    return;
  }
  const int back = tabs->GetIndexOfWebContents(opener);
  if (back != TabStripModel::kNoTab) {
    tabs->ActivateTabAt(back);
  }
}

// --- Reader mode. ---------------------------------------------------------

// Whether this tab is showing a distilled page rather than the original.
bool IsInReaderMode(content::WebContents* contents) {
  return contents && contents->GetLastCommittedURL().SchemeIs(
                         dom_distiller::kDomDistillerScheme);
}

// Whether the distiller thinks this page is an article. Blink reports this
// after each navigation and the driver keeps the last answer, so reading it
// costs nothing -- which matters when the state is rebuilt this often.
bool IsReaderModeAvailable(content::WebContents* contents) {
  if (!contents || IsInReaderMode(contents)) {
    return false;
  }
  // Through the helper rather than DistillabilityDriver::FromWebContents:
  // the helper creates the driver, and nothing else here ever did. Without
  // it BindDistillabilityService returns early, the renderer's service is
  // never bound, Blink never reports anything, and reader mode was offered
  // on no page at all.
  const std::optional<dom_distiller::DistillabilityResult> result =
      dom_distiller::GetLatestResult(contents);

  // Nothing is logged here. This runs at the shell's poll rate, and the
  // deduplication that was supposed to keep it quiet did not: the answer
  // arrives in two stages and flips between them. The renderer says the same
  // thing once per page, with the numbers it decided on, which is the line
  // worth having.
  return result && result->is_distillable;
}

void ToggleReaderMode(content::WebContents* contents) {
  if (!contents) {
    return;
  }
  if (IsInReaderMode(contents)) {
    // Back to the page it was distilled from. The distilled URL carries the
    // original inside it, which is how the back button finds its way home
    // too.
    const GURL original = dom_distiller::url_utils::GetOriginalUrlFromDistillerUrl(
        contents->GetLastCommittedURL());
    if (original.is_valid()) {
      contents->GetController().LoadURL(original, content::Referrer(),
                                        ui::PAGE_TRANSITION_AUTO_BOOKMARK,
                                        std::string());
    }
    return;
  }
  // DistillCurrentPage() alone distils and stops: nothing navigates, so the
  // menu item did nothing visible even when it did not crash. This is the
  // entry point that shows the result, and it says whether there was one --
  // an article that distils to nothing leaves the reader on the page they
  // were on, with no explanation unless the log gives one.
  LOG(WARNING) << "OHOS reader mode: asked to distil "
               << UrlForLog(contents->GetLastCommittedURL());
  DistillCurrentPageAndViewIfSuccessful(
      contents, base::BindOnce([](bool success) {
        LOG(WARNING) << "OHOS reader mode: distilled=" << success;
      }));
}

// --- Recently closed tabs. ------------------------------------------------
//
// Windows are left out on purpose: the shell has one window per browser and
// nothing to restore a window into.

// Keep the live opener under the exact history entry for a same-run undo.
std::map<int, base::WeakPtr<content::WebContents>>& OpenersByClosedEntry() {
  static base::NoDestructor<std::map<int, base::WeakPtr<content::WebContents>>>
      map;
  return *map;
}

void NotifyRestorableTabClosures(gfx::AcceleratedWidget widget,
                                TabStripModel* tabs,
                                const TabStripModelChange& change) {
  if (change.type() != TabStripModelChange::kRemoved ||
      tabs->profile()->IsOffTheRecord()) {
    return;
  }
  // After beforeunload, Chromium pairs each removed WebContents with the
  // entry created for it. Other tabs (including identical URLs in another
  // window) can close while a beforeunload dialog is open.
  for (const auto& removed : change.GetRemove()->contents) {
    if (!removed.session_id || !removed.session_id->is_valid()) {
      continue;
    }
    const std::string tab_id = ShellTabId(removed.contents);
    if (tab_id.empty()) {
      continue;
    }
    const int closed_id = removed.session_id->id();
    if (auto* opener = chrome::ohos::PageOpenerOf(removed.contents)) {
      OpenersByClosedEntry()[closed_id] = opener->GetWeakPtr();
    }
    base::DictValue event;
    event.Set("event", "tabClosed");
    event.Set("incognito", false);
    event.Set("tabId", tab_id);
    event.Set("closedId", base::NumberToString(closed_id));
    DispatchRuntimeEvent(widget, std::move(event));
  }
}

sessions::TabRestoreService* RestoreServiceFor(
    BrowserWindowInterface* browser) {
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  if (!profile || profile->IsOffTheRecord()) {
    // An incognito tab that closes leaves no trace, which is the point.
    return nullptr;
  }
  return TabRestoreServiceFactory::GetForProfile(profile);
}

void SendRecentlyClosed(gfx::AcceleratedWidget widget,
                        BrowserWindowInterface* browser,
                        const base::DictValue& command) {
  base::ListValue items;
  sessions::TabRestoreService* service = RestoreServiceFor(browser);
  if (service) {
    EnsureShellListWatcher(browser->GetProfile());
    // The service reads the last session lazily; without this a restart shows
    // an empty list until something else closes a tab.
    service->LoadTabsFromLastSession();
    const int max = std::clamp(
        static_cast<int>(command.FindDouble("maxCount").value_or(25.0)), 1,
        100);
    for (const auto& entry : service->entries()) {
      if (static_cast<int>(items.size()) >= max) {
        break;
      }
      if (entry->type != sessions::tab_restore::Type::TAB) {
        continue;
      }
      const auto& tab = static_cast<const sessions::tab_restore::Tab&>(*entry);
      if (tab.navigations.empty()) {
        continue;
      }
      const sessions::SerializedNavigationEntry& current =
          tab.navigations[tab.normalized_navigation_index()];
      base::DictValue item;
      item.Set("id", base::NumberToString(entry->id.id()));
      item.Set("title", base::UTF16ToUTF8(current.title()));
      item.Set("url", ShellVisibleUrl(current.virtual_url()));
      item.Set("closedTime", entry->timestamp.is_null()
                                 ? -1.0
                                 : entry->timestamp
                                       .InMillisecondsFSinceUnixEpochIgnoringNull());
      items.Append(std::move(item));
    }
  }
  base::DictValue event;
  event.Set("event", "recentlyClosed");
  event.Set("requestId", command.FindInt("requestId").value_or(0));
  event.Set("items", std::move(items));
  DispatchRuntimeEvent(widget, std::move(event));
}

void RestoreRecentlyClosed(BrowserWindowInterface* browser,
                           const base::DictValue& command) {
  sessions::TabRestoreService* service = RestoreServiceFor(browser);
  if (!service) {
    return;
  }
  service->LoadTabsFromLastSession();
  sessions::LiveTabContext* context =
      BrowserLiveTabContext::FindContextForWebContents(
          browser->GetTabStripModel()->GetActiveWebContents());
  const std::string* id = command.FindString("id");
  SessionID entry = SessionID::InvalidValue();
  if (!id || id->empty()) {
    // The most recent one, which is what a single "reopen" button does.
    //
    // Not RestoreMostRecentEntry(): it restores with disposition UNKNOWN, and
    // UNKNOWN means "put it back where it came from" -- TabRestoreServiceHelper
    // throws away the context it was given and looks the tab's original window
    // up by id instead. That window is this one, but it is not registered under
    // the id the closed tab remembers, so the lookup fails, and a failed lookup
    // means a brand new browser window is created to hold the tab. On a phone
    // that window is nowhere the reader can see, so the reopen looked like it
    // did nothing.
    if (service->entries().empty()) {
      return;
    }
    entry = service->entries().front()->id;
  } else if (const std::optional<int64_t> value = FromShellId(id)) {
    entry = SessionID::FromSerializedValue(*value);
  }
  if (!entry.is_valid()) {
    return;
  }
  auto remembered = OpenersByClosedEntry().find(entry.id());
  base::WeakPtr<content::WebContents> opener;
  if (remembered != OpenersByClosedEntry().end()) {
    opener = remembered->second;
    OpenersByClosedEntry().erase(remembered);
  }
  const auto restored = service->RestoreEntryById(
      context, entry, WindowOpenDisposition::kNewForegroundTab);
  // The restored tab is the active one, and it is a new tab with a new id, so
  // the relation has to be made again rather than found. Skipped when the
  // opener has itself been closed in the meantime.
  if (opener && restored && !restored->empty()) {
    chrome::ohos::RecordPageOpener(
        browser->GetTabStripModel()->GetActiveWebContents(), opener.get());
  }
}

// What the zoom menu shows, and what Ctrl+0 returns to. 100 when the tab has
// no zoom controller, which is the same thing the user would read as "normal".
int ShellZoomPercent(content::WebContents* contents) {
  zoom::ZoomController* controller =
      contents ? zoom::ZoomController::FromWebContents(contents) : nullptr;
  return controller ? controller->GetZoomPercent() : 100;
}

// --- GPU context loss. -----------------------------------------------------
//
// One loss reaches here once per GPU client -- every context that was lost
// with it reports on its own -- and a loss the shell has to act on once was
// arriving fifteen times. The reports are gathered for a short window and
// sent as one event; `recovered` is true only if every report said so.

constexpr base::TimeDelta kGpuContextLostWindow = base::Milliseconds(500);

struct PendingGpuContextLost {
  bool pending = false;
  bool recovered = true;
};

PendingGpuContextLost& GpuContextLostState() {
  static PendingGpuContextLost state;
  return state;
}

void DispatchGpuContextLost() {
  PendingGpuContextLost& state = GpuContextLostState();
  base::DictValue event;
  event.Set("event", "gpuContextLost");
  event.Set("recovered", state.recovered);
  state = PendingGpuContextLost();
  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach([&event](BrowserWindowInterface* browser) {
      DispatchRuntimeEvent(GetBrowserWidget(browser), event.Clone());
      return true;
    });
  }
}

// On the UI thread.
void GatherGpuContextLost(bool recovered) {
  PendingGpuContextLost& state = GpuContextLostState();
  state.recovered = state.recovered && recovered;
  if (state.pending) {
    return;
  }
  state.pending = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(&DispatchGpuContextLost),
      kGpuContextLostWindow);
}

// --- The last session, when it did not end cleanly. -----------------------
//
// A HarmonyOS app that is killed -- by the system for a GPU error, for
// memory, or by the reader swiping it away -- never shuts Chromium down,
// so its tabs were simply gone at the next launch: the start URL is always
// on the command line, and nothing restored the session behind it.
//
// Chromium already keeps that session and knows the run before this one
// did not end cleanly. The crash bubble is what offers it back on desktop;
// here the shell does, because it knows why the app died
// (LaunchParam.lastExitReason) and a page that killed the app once should
// not be reopened without asking. So this says the session is there and
// restores it on request. The lock keeps Chromium from treating the crash
// as acknowledged -- and from letting the session go -- until the shell
// has answered, the same thing the bubble's lock does.

std::unique_ptr<ExitTypeService::CrashedLock>& LastSessionLock() {
  static base::NoDestructor<std::unique_ptr<ExitTypeService::CrashedLock>>
      lock;
  return *lock;
}

void OfferLastSession(gfx::AcceleratedWidget widget,
                      BrowserWindowInterface* browser) {
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  if (!profile || profile->IsOffTheRecord() ||
      ExitTypeService::GetLastSessionExitType(profile) !=
          ExitType::kCrashed) {
    return;
  }
  ExitTypeService* exit_type_service =
      ExitTypeService::GetInstanceForProfile(profile);
  if (!exit_type_service) {
    return;
  }
  LastSessionLock() = exit_type_service->CreateCrashedLock();
  LOG(WARNING) << "OHOS last session did not end cleanly; offering it";
  base::DictValue event;
  event.Set("event", "lastSessionRestorable");
  DispatchRuntimeEvent(widget, std::move(event));
}

// The tabs of the last session's main window, with their back and forward
// history, added to `widget`'s window -- what a phone's shell wants after the
// app was killed. Restoring the whole session (RestoreSessionAfterCrash)
// also reopens every other window the last run had, installed apps' windows
// among them, and on a phone only one window is shown. The main window is the
// first normal one the last run opened. Answers lastSessionRestored { count }.
// Session files also contain the page the last run ended on, and a cold start
// has already opened a tab for the shell's startup page. Restoring that page
// verbatim leaves the window one tab too many until the shell notices and
// closes it again. Two ways to recognise the duplicate: the built-in new-tab
// page (or a blank navigation), and a custom URL homepage, which is simply
// the same URL as the tab that is already active.
namespace {
bool IsHomePlaceholder(const sessions::SessionTab& tab) {
  const int index = tab.normalized_navigation_index();
  if (index < 0 || index >= static_cast<int>(tab.navigations.size())) {
    return true;
  }
  const GURL& url = tab.navigations[index].virtual_url();
  if (url.is_empty() || url.IsAboutBlank()) {
    return true;
  }
  if (url.SchemeIs("chrome") || url.SchemeIs("chrome-native")) {
    // GURL::host() is a std::string_view here; ToLowerASCII returns a
    // std::string, the same idiom used elsewhere in this file.
    const std::string host = base::ToLowerASCII(url.host());
    return host == "newtab" || host == "new-tab-page";
  }
  return false;
}

// The startup page may be a real URL chosen by the reader instead of the
// built-in new-tab page. In that case the tab already active at restore time
// is that very page, so a session entry with the same URL is the duplicate.
bool IsSameAsCurrentTab(const sessions::SessionTab& tab,
                        const GURL& current_url) {
  if (!current_url.is_valid() || current_url.is_empty()) {
    return false;
  }
  const int index = tab.normalized_navigation_index();
  if (index < 0 || index >= static_cast<int>(tab.navigations.size())) {
    return false;
  }
  const GURL& url = tab.navigations[index].virtual_url();
  return url.is_valid() && url.EqualsIgnoringRef(current_url);
}
}  // namespace

// `keep_current_tab` restores every tab in the background: the window keeps
// whatever tab is active now (on a cold start that is the shell's home tab),
// so the restored pages neither flash their blank first frame nor steal the
// view from the home page the shell wants to land on.
void RestoreLastSessionTabs(gfx::AcceleratedWidget widget,
                            BrowserWindowInterface* browser,
                            bool keep_current_tab) {
  SessionService* service =
      browser ? SessionServiceFactory::GetForProfile(browser->GetProfile())
              : nullptr;
  auto answer = [](gfx::AcceleratedWidget widget, int count) {
    base::DictValue event;
    event.Set("event", "lastSessionRestored");
    event.Set("count", count);
    DispatchRuntimeEvent(widget, std::move(event));
  };
  if (!service) {
    answer(widget, 0);
    return;
  }
  service->GetLastSession(base::BindOnce(
      [](decltype(answer) answer, gfx::AcceleratedWidget widget,
         bool keep_current_tab,
         std::vector<std::unique_ptr<sessions::SessionWindow>> windows,
         SessionID active_window_id,
         sessions::CommandStorageReadStatus read_status,
         sessions::SessionReplayResult replay_result) {
        BrowserWindowInterface* browser = FindBrowserForWidget(widget);
        const sessions::SessionWindow* main = nullptr;
        for (const auto& window : windows) {
          if (window->type == sessions::SessionWindow::TYPE_NORMAL &&
              window->app_name.empty() &&
              (!main || window->window_id.id() < main->window_id.id())) {
            main = window.get();
          }
        }
        TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
        if (!main || !tabs) {
          LOG(WARNING) << "OHOS last session has no main window to restore"
                       << " read_status=" << static_cast<int>(read_status)
                       << " replay_result=" << static_cast<int>(replay_result);
          answer(widget, 0);
          return;
        }
        // The tab that is already open (the shell's startup page). One session
        // entry pointing at the same URL is the duplicate of this tab.
        GURL current_url;
        if (content::WebContents* current = tabs->GetActiveWebContents()) {
          current_url = current->GetVisibleURL();
        }
        int count = 0;
        const int selected = main->selected_tab_index;
        // The tabs behind the selected one, handed to the background tab
        // loader as SessionRestore does; it loads as many as the device's
        // cap allows (OhosTabDiscardingPolicy: none on a phone, 3 on a
        // tablet) and leaves the rest to load when opened. With
        // keep_current_tab every restored tab is a background one.
        std::vector<content::WebContents*> background_tabs;
        // Skip only the first duplicate: any further tabs (including extra
        // new-tab pages or the same URL opened twice) were opened deliberately
        // by the reader and should come back.
        bool skipped_startup_tab = false;
        for (size_t i = 0; i < main->tabs.size(); ++i) {
          const sessions::SessionTab& tab = *main->tabs[i];
          if (tab.navigations.empty()) {
            continue;
          }
          if (keep_current_tab && !skipped_startup_tab &&
              (IsHomePlaceholder(tab) ||
               IsSameAsCurrentTab(tab, current_url))) {
            skipped_startup_tab = true;
            continue;
          }
          const bool select_this =
              !keep_current_tab && static_cast<int>(i) == selected;
          content::WebContents* contents = chrome::AddRestoredTab(
              browser, tab.navigations, tabs->count(),
              tab.normalized_navigation_index(), tab.extension_app_id,
              tab.group, select_this, tab.pinned,
              base::TimeTicks::Now(), tab.last_active_time,
              /*storage_namespace=*/nullptr, tab.user_agent_override,
              tab.extra_data, /*from_session_restore=*/true,
              /*is_active_browser=*/std::nullopt);
          if (contents && !select_this) {
            background_tabs.push_back(contents);
          }
          ++count;
        }
        if (!background_tabs.empty() &&
            performance_manager::policies::CanScheduleLoadForRestoredTabs()) {
          performance_manager::policies::ScheduleLoadForRestoredTabs(
              std::move(background_tabs));
        }
        LOG(WARNING) << "OHOS restored " << count
                     << " tabs of the last session's main window";
        answer(widget, count);
      },
      answer, widget, keep_current_tab));
}

// restoreLastSession { restore: boolean, mainWindowOnly?: boolean,
// background?: boolean }. false lets the session go; mainWindowOnly restores
// just the main window's tabs into this window (RestoreLastSessionTabs);
// background keeps the current tab active and restores every tab behind it.
void AnswerLastSession(gfx::AcceleratedWidget widget,
                       BrowserWindowInterface* browser,
                       const base::DictValue& command) {
  // Taken out first and dropped only after the restore has started: the
  // restore has to begin while the lock still holds, or ExitTypeService
  // counts the crash acknowledged and does not wait for it.
  std::unique_ptr<ExitTypeService::CrashedLock> lock =
      std::move(LastSessionLock());
  if (!lock) {
    return;
  }
  if (command.FindBool("restore").value_or(true) && browser) {
    if (command.FindBool("mainWindowOnly").value_or(false)) {
      RestoreLastSessionTabs(widget, browser,
                             command.FindBool("background").value_or(false));
    } else {
      SessionRestore::RestoreSessionAfterCrash(browser);
    }
  }
}

void RequestBrowserStateUpdate();

// IsLoading (and, for a cross-document restore, ShouldShowLoadingUI) can be
// true while BFCache reactivates an existing document. Exposing that as a page
// load makes the shell animate a progress bar and expand its browser controls.
// Track only confirmed cached restores; an eviction/restart is a new ordinary
// navigation and must regain normal loading UI immediately.
class ShellLoadingUiState
    : public content::WebContentsObserver,
      public content::WebContentsUserData<ShellLoadingUiState> {
 public:
  bool ShouldShow() const {
    const bool real =
        web_contents()->ShouldShowLoadingUI() && !cached_navigation_;
    if (!real) {
      loading_since_ = base::TimeTicks();
      return false;
    }
    // 页面只要还有任意子资源请求（凤凰这类广告/图片/统计密集的站点几乎一直
    // 有），ShouldShowLoadingUI() 就会长期为 true，壳的转圈于是永远不停 ——
    // 用户看到的是「内容都出来了还在转」，观感就是打不开。
    // Chrome 自己靠 kLoadingUITimeout 兜底；这里补一条同样的上限：从首次
    // 判定要显示起最多 5 秒，之后不再显示加载 UI（真实加载状态不受影响，
    // 只是不再转圈）。再次进入加载时计时会重置。
    if (loading_since_.is_null()) {
      loading_since_ = base::TimeTicks::Now();
      return true;
    }
    const base::TimeDelta shown = base::TimeTicks::Now() - loading_since_;
    // 诊断：加载超过 2 秒说明有资源迟迟不结束（155/lumie 同页 1~2 秒就完成，
    // 157 却能挂很久）。每 ~500ms 打一次进度与状态，用来判断是「进度卡在
    // 0.9x」（个别子资源不完成）还是「进度已 1.0 但 IsLoading 仍 true」
    // （状态不一致），两者修法完全不同。等首字节豁免期间不再重复刷这条日志。
    if (shown > base::Seconds(2) && shown <= base::Seconds(5)) {
      static base::TimeTicks last_stuck_log;
      const base::TimeTicks now = base::TimeTicks::Now();
      if (last_stuck_log.is_null() ||
          now - last_stuck_log > base::Milliseconds(500)) {
        last_stuck_log = now;
        content::WebContents* wc = web_contents();
        LOG(WARNING) << "OHOS loading stuck: progress="
                     << wc->GetLoadProgress()
                     << " loading=" << (wc->IsLoading() ? 1 : 0)
                     << " waiting_response="
                     << (wc->IsWaitingForResponse() ? 1 : 0)
                     << " url=" << UrlForLog(wc->GetVisibleURL());
      }
    }
    if (shown > base::Seconds(5)) {
      // 仍在等首字节（连不上 / 服务器无响应）时不能截断加载 UI：壳层会把
      // loading=false 当成导航结束，撤掉遮盖并放开主页层，露出引擎还没被
      // 替换掉的原生 NTP 磁贴。只有已经收到响应、只是子资源迟迟不结束的
      // 长连接页面才套用 5 秒上限（原意图：内容都出来了还在转圈）。
      // 真机实测：连不上 google 时 waiting_response=1，错误页提交后立刻变 0。
      if (!web_contents()->IsWaitingForResponse()) {
        static std::atomic<int> capped{0};
        if (capped.fetch_add(1) < 5) {
          LOG(WARNING) << "OHOS loading UI capped after "
                       << shown.InMilliseconds() << "ms";
        }
        return false;
      }
    }
    return true;
  }
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (!handle->IsInPrimaryMainFrame())
      return;
    cached_navigation_ = handle->IsServedFromBackForwardCache()
                             ? std::make_optional(handle->GetNavigationId())
                             : std::nullopt;
    RequestBrowserStateUpdate();
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (cached_navigation_ != handle->GetNavigationId())
      return;
    if (!handle->HasCommitted() || !handle->IsServedFromBackForwardCache())
      cached_navigation_.reset();
    // A successful restore can finish before DidStopLoading. Keep suppressing
    // its final loading/progress update, otherwise the bar flashes at commit.
    RequestBrowserStateUpdate();
  }
  void DidStopLoading() override {
    cached_navigation_.reset();
    RequestBrowserStateUpdate();
  }

 private:
  friend class content::WebContentsUserData<ShellLoadingUiState>;
  explicit ShellLoadingUiState(content::WebContents* contents)
      : WebContentsObserver(contents),
        WebContentsUserData<ShellLoadingUiState>(*contents) {}
  std::optional<int64_t> cached_navigation_;
  // ShouldShow() 是 const，且会在每次状态刷新时被调用，所以计时器用 mutable。
  mutable base::TimeTicks loading_since_;
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};
WEB_CONTENTS_USER_DATA_KEY_IMPL(ShellLoadingUiState);

bool ShouldShowShellLoading(content::WebContents* contents) {
  ShellLoadingUiState::CreateForWebContents(contents);
  return ShellLoadingUiState::FromWebContents(contents)->ShouldShow();
}

std::string BuildBrowserStateJson(std::string_view ui_family,
                                  gfx::AcceleratedWidget widget,
                                  BrowserWindowInterface* browser) {
  base::DictValue state;
  state.Set("version", 1);
  state.Set("mobileUi", IsMobileUiFamily(ui_family));
  state.Set("uiFamily", std::string(ui_family));
  state.Set("ready", false);
  state.Set("tabCount", 0);
  state.Set("tabCloseReceipts", true);
  state.Set("activeTabIndex", -1);
  state.Set("sidePanelVisible", false);
  state.Set("sidePanelEntryId", "");
  state.Set("focusedTarget", "webContents");
  state.Set("activationEpoch", 0);
  state.Set("tabs", base::ListValue());
  state.Set("url", "");
  state.Set("domain", "");
  state.Set("title", "");
  state.Set("loading", false);
  // 0..1, and 1 when nothing is loading, so the shell can draw one progress
  // bar without special-casing the idle state.
  state.Set("loadProgress", 1.0);
  state.Set("requestDesktopSite", false);
  state.Set("zoomPercent", 100);
  state.Set("inReaderMode", false);
  state.Set("readerModeAvailable", false);
  state.Set("canInstallWebApp", false);
  state.Set("canGoBack", false);
  // True when back should close this tab instead of navigating to NTP: the tab
  // was opened by another page, has no history of its own, and is not the last
  // tab.
  state.Set("canCloseOnBack", false);
  state.Set("canGoForward", false);
  AuraShellWindowMetadata app_metadata;
  PopulateWebAppIdentity(browser, app_metadata);
  const bool is_pwa_window = app_metadata.is_pwa;
  state.Set("isPwaWindow", is_pwa_window);
  // Whether newIncognitoWindow will do anything on this device. False on
  // phones, where --single-process rules out a second profile entirely.
  state.Set("incognitoSupported",
            !content::RenderProcessHost::run_renderer_in_process());
  state.Set("isIncognito", browser && browser->GetProfile() &&
                               browser->GetProfile()->IsOffTheRecord());
  state.Set("pwaAppId", app_metadata.app_id);
  state.Set("pwaStartUrl", app_metadata.start_url);
  state.Set("bookmarked", false);

  TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
  if (!tabs) {
    state.Set("ready", false);
    std::string json;
    base::JSONWriter::Write(state, &json);
    return json;
  }

  state.Set("ready", true);
  state.Set("tabCount", tabs->count());
  state.Set("activeTabIndex", tabs->active_index());
  const BrowserTargetState target =
      BuildBrowserTargetState(widget, browser, tabs->active_index());
  state.Set("sidePanelVisible", target.side_panel_visible);
  state.Set("sidePanelEntryId", target.side_panel_entry_id);
  state.Set("focusedTarget", target.focused_target);
  state.Set("activationEpoch", target.activation_epoch);
  // A group with one tab left is not a group. Checked here rather than on
  // every close, because a tab leaves a group in more ways than the shell
  // asking it to -- the page can close itself, a crash can take it, a drag
  // can move it out -- and this runs after all of them. The change is made
  // after this snapshot rather than during it, so the strip is not edited
  // while it is being read; the next snapshot carries the result.
  if (tabs->SupportsTabGroups()) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&DissolveSingleTabGroupsForWidget, widget));
  }

  // Where the reader is in the page, for app continuation. Attached to the
  // tab in front of them, which is the one the system will ask about; doing
  // it here rather than on tab creation covers tabs that existed before this
  // build and costs a map lookup.
  chrome::ohos::WatchPageScroll(tabs->GetActiveWebContents());
  chrome::ohos::StopNavigatingOnDrop(tabs->GetActiveWebContents());
  // The Chrome Web Store needs a desktop token in the User-Agent or it
  // serves the mobile site, which cannot install anything.
  //
  // Every tab, not just the one in front. Attaching only to the active tab
  // meant a tab created and navigated between two snapshots reached the
  // store with no watcher on it -- and the tab a reader opens to go to the
  // store is exactly that tab. Creating the observer twice is a no-op, so
  // this costs a map lookup per tab.
  for (int index = 0; index < tabs->count(); ++index) {
    content::WebContents* const tab = tabs->GetWebContentsAt(index);
    chrome::ohos::WatchChromeWebStoreUserAgent(tab);
    // The desktop-sites list must reach every tab, including one an extension
    // just opened, as early as the store watcher above, so its first
    // navigation already carries the desktop user agent.
    WatchTabState(tab);
  }

  // The GPU losing its context is noticed far from here, in the code that
  // drives the GPU, and cannot be reported from there: the shell is not
  // reachable from gpu/. Registered once, like the drag callbacks.
  static bool watching_gpu_context = false;
  if (!watching_gpu_context) {
    watching_gpu_context = true;
    // The callback runs on whichever thread noticed the loss -- the GPU
    // thread, with the GPU in this process -- so it only hands the report to
    // this one, which is where browser windows may be read.
    ui::SetOhosGpuContextLostCallback(base::BindRepeating(
        [](scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner,
           bool recovered) {
          ui_task_runner->PostTask(
              FROM_HERE, base::BindOnce(&GatherGpuContextLost, recovered));
        },
        base::SingleThreadTaskRunner::GetCurrentDefault()));
  }

  // Images written for a share that never happened do not outlive the run
  // that wrote them. Once, on the first snapshot of the first window.
  static bool cleared_shared_images = false;
  if (!cleared_shared_images) {
    cleared_shared_images = true;
    chrome::ohos::ClearSharedImageDirectory();
    chrome::ohos::ClearDroppedFileDirectory();
    chrome::ohos::WatchPageDragsOut();
    OfferLastSession(widget, browser);
  }
  // Also in every snapshot, so a shell that was not listening yet when the
  // event went out still finds it.
  state.Set("lastSessionRestorable", LastSessionLock() != nullptr);

  base::ListValue tab_values;
  for (int index = 0; index < tabs->count(); ++index) {
    content::WebContents* contents = tabs->GetWebContentsAt(index);
    base::DictValue tab;
    tab.Set("index", index);
    tab.Set("active", index == tabs->active_index());
    tab.Set("url", "");
    tab.Set("title", "");
    tab.Set("loading", false);
    // Stable for the tab's life and never reused. An index shifts whenever a
    // neighbour closes or moves, so anything asynchronous -- a thumbnail
    // arriving, a drag finishing -- has to name the tab by this instead.
    tab.Set("id", ShellTabId(contents));
    // Which group this tab is in, and which tab opened it. Both empty for a
    // tab that stands on its own, which is every tab until a page opens
    // another one. The engine decides membership so that one answer serves
    // every window and survives a restart; the shell decides how to draw it.
    const std::optional<tab_groups::TabGroupId> group =
        tabs->SupportsTabGroups() ? tabs->GetTabGroupForTab(index)
                                  : std::nullopt;
    tab.Set("groupId", group ? group->ToString() : std::string());
    tab.Set("openerId", chrome::ohos::PageOpenerIdOf(contents));
    if (contents) {
      const GURL url = contents->GetVisibleURL();
      tab.Set("url", ShellVisibleUrl(url));
      tab.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
      tab.Set("loading", ShouldShowShellLoading(contents));
      // The tab strip shows a speaker on a tab making noise and a crossed-out
      // one on a tab the user silenced; they are different states and a tab
      // can be muted without ever having made a sound.
      tab.Set("audible", contents->IsCurrentlyAudible());
      tab.Set("muted", contents->IsAudioMuted());
      // Discarded to save memory, or restored and never opened: either way
      // the page is not loaded and loads again when the tab is activated.
      // WasDiscarded() is not the test: it can outlast the reload.
      tab.Set("discarded", contents->GetController().NeedsReload());
    }
    tab_values.Append(std::move(tab));
  }
  state.Set("tabs", std::move(tab_values));

  // The snapshot is built for every window regularly, which makes it the
  // place the shell services' observers get started early enough to see the
  // first download or bookmark change.
  EnsureShellServices(browser->GetProfile());
  content::WebContents* active = tabs->GetActiveWebContents();
  if (active) {
    GURL url = active->GetVisibleURL();
    // Cancelling a load (the shell's "stop" command) can leave GetVisibleURL()
    // reporting the abandoned destination while the frame already shows the
    // last committed page - usually the engine's own new tab page. The shell
    // then treats the tab as a web page and drops its home surface, exposing
    // the engine's tile grid. Only correct the report in this narrow case:
    // idle, committed page is a new tab page, visible URL is not. During a
    // normal load GetVisibleURL() is still used, so the address bar keeps
    // showing the destination as soon as the user navigates.
    const GURL committed = active->GetLastCommittedURL();
    if (!active->IsLoading() && IsAuraShellNewTabUrl(committed) &&
        !IsAuraShellNewTabUrl(url)) {
      LOG(WARNING) << "OHOS state url corrected: visible=" << UrlForLog(url)
                   << " committed=" << UrlForLog(committed);
      url = committed;
    }
    const std::string navigation_id = ShellBackNavigationId(active);
    if (!navigation_id.empty()) {
      state.Set("activeNavigationId", navigation_id);
    }
    state.Set("bookmarked", IsUrlBookmarked(browser->GetProfile(), url));
    const std::string visible_url = ShellVisibleUrl(url);
    state.Set("url", visible_url);
    state.Set("domain", url.host().empty() ? visible_url : url.host());
    state.Set("title", base::UTF16ToUTF8(active->GetTitle()));
    const bool show_loading = ShouldShowShellLoading(active);
    state.Set("loading", show_loading);
    state.Set("loadProgress", show_loading ? active->GetLoadProgress() : 1.0);
    state.Set("requestDesktopSite", IsAuraShellRequestingDesktopSite(active));
    state.Set("zoomPercent", ShellZoomPercent(active));
    state.Set("inReaderMode", IsInReaderMode(active));
    state.Set("readerModeAvailable", IsReaderModeAvailable(active));
    // Whether the shell's menu may offer installApp for this page: an
    // ordinary tab of a profile that allows it, on a page not already open
    // as an installed app.
    state.Set("canInstallWebApp",
              !is_pwa_window && url.SchemeIsHTTPOrHTTPS() &&
                  web_app::CanCreateWebApp(browser));
    state.Set("canGoBack", active->GetController().CanGoBack());
    // A tab opened by a page (window.open / target=_blank) with nothing to go
    // back to should be closed on back, returning to the opener. The opener is
    // a WeakPtr that stays alive for the tab's lifetime and only clears when
    // the opener tab itself closes; require more than one tab so the app never
    // ends up with zero tabs.
    state.Set("canCloseOnBack", !active->GetController().CanGoBack() &&
                                     chrome::ohos::PageOpenerOf(active) &&
                                     tabs->count() > 1);
    state.Set("canGoForward", active->GetController().CanGoForward());
    // 相邻历史条目的 URL：壳层靠它判断这次后退/前进的落点是不是主页，
    // 只有落点是主页才铺同色遮盖（那一次引擎会先画原生 NTP 磁贴，壳层主页层
    // 要等 url 变成 newtab 才挂）；网页↔网页交给 paint-hold 硬切即可。
    {
      // NavigationController 的这几个存取器都不是 const 成员，引用不能加 const。
      content::NavigationController& controller = active->GetController();
      const int here = controller.GetLastCommittedEntryIndex();
      auto entry_url = [&controller](int entry_index) -> std::string {
        if (entry_index < 0 || entry_index >= controller.GetEntryCount()) {
          return std::string();
        }
        const content::NavigationEntry* entry =
            controller.GetEntryAtIndex(entry_index);
        return entry ? ShellVisibleUrl(entry->GetURL()) : std::string();
      };
      state.Set("backUrl", entry_url(here - 1));
      state.Set("forwardUrl", entry_url(here + 1));
    }
    if (is_pwa_window && app_metadata.start_url.empty()) {
      state.Set("pwaStartUrl", url.spec());
    }
  }

  std::string json;
  base::JSONWriter::Write(state, &json);
  return json;
}

void FindResultRelay::OnFindResultAvailable(content::WebContents* web_contents) {
  auto* helper = find_in_page::FindTabHelper::FromWebContents(web_contents);
  BrowserWindowInterface* browser = FindBrowserForWebContents(web_contents);
  if (!helper || !browser) {
    return;
  }
  const find_in_page::FindNotificationDetails& result = helper->find_result();
  base::DictValue event;
  event.Set("event", "findResult");
  event.Set("matches", result.number_of_matches());
  event.Set("activeMatch", result.active_match_ordinal());
  event.Set("finalUpdate", result.final_update());
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

// A shell may float its own bar over the bottom of the page and still let
// the page draw behind it. The inset shrinks the visible viewport by that much,
// the way an on-screen keyboard does, so the end of the page can scroll up
// above the bar instead of staying underneath it. Setting the same insets again
// is a no-op in the view, which is what lets the poll below re-apply them to
// whatever view is current -- a tab switch, a new tab and a cross-site
// navigation each bring a different one.
// Chromium's browser controls height is in physical pixels (see the comment
// on RenderViewHostDelegateView), but the shell hands it over in vp, so this
// converts using the primary display's scale factor.
int DipToPixels(int dip) {
  const float scale =
      display::Screen::Get()->GetPrimaryDisplay().device_scale_factor();
  return static_cast<int>(std::lround(dip * scale));
}

// Defined next to OnAuraShellTopControlsShownRatio.
void ApplyTopControlsOffset(content::WebContents* contents, float ratio);

// What the shell covers at the bottom of the page however it scrolls
// (bottom_dip: a floating bar, or on a phone whose dock hides, only the
// system's gesture bar), as the view's insets. The browser controls are not
// in them: RenderWidgetHostViewAura takes the controls off the size it gives
// the renderer (see ohos-browser-controls.patch), which is what the
// compositor expects, and grows the viewport back as they hide. Adding the
// controls here only shrank the visual viewport and left the layout one the
// size of the window, so with the bars showing the end of the page sat
// behind the dock and a short page scrolled.
void ApplyViewportInsets(content::WebContents* contents, int bottom_dip);


void ApplyViewportInsets(content::WebContents* contents, int bottom_dip) {
  if (!contents) {
    return;
  }
  if (content::RenderWidgetHostView* view =
          contents->GetRenderWidgetHostView()) {
    view->SetInsets(gfx::Insets::TLBR(0, 0, std::max(0, bottom_dip), 0));
    // While the keyboard is up, make sure the page was told. SetInsets() only
    // synchronizes when the value changes, and a change it made while the
    // widget could not synchronize (an update in flight, a page between
    // navigations) was never resent: the view kept the keyboard's inset and
    // the page went on laying out behind the keyboard, until the app
    // restarted. This sends nothing when the page already has it, and runs
    // on the poll, so a lost update is resent within one tick.
    if (bottom_dip > 0 && view->GetRenderWidgetHost() &&
        view->GetRenderWidgetHost()->SynchronizeVisualProperties()) {
      LOG(WARNING) << "OHOS viewport inset: resent bottom=" << bottom_dip
                   << " to view=" << view;
    }
  }
}

// Makes the renderer pick up a new top controls height and starts the tab with
// its controls showing, free to hide them as the page scrolls. Without the
// explicit kShown the renderer would start from a shown ratio of 0 -- controls
// hidden -- and the top of the page would sit under the shell's bar.
void ShowBrowserControls(content::WebContents* contents) {
  if (!contents) {
    return;
  }
  if (content::RenderWidgetHostView* view =
          contents->GetRenderWidgetHostView()) {
    view->GetRenderWidgetHost()->SynchronizeVisualProperties();
  }
  contents->UpdateBrowserControlsState(cc::BrowserControlsState::kBoth,
                                       cc::BrowserControlsState::kShown,
                                       /*animate=*/false, std::nullopt);
}

// The fullscreen controller of `browser`'s window, if it has one.
FullscreenController* GetFullscreenController(
    BrowserWindowInterface* browser) {
  ExclusiveAccessManager* manager =
      browser ? ExclusiveAccessManager::From(browser) : nullptr;
  return manager ? manager->fullscreen_controller() : nullptr;
}

// Whether the page in `browser`'s window has made itself fullscreen --
// requestFullscreen() on a video or anything else. Chromium then makes the
// page area fullscreen, but the page area is only the part of the window the
// shell gives it: the tab strip and toolbar are the shell's own, and stay
// unless the shell is told to hide them.
bool IsPageFullscreen(BrowserWindowInterface* browser) {
  FullscreenController* controller = GetFullscreenController(browser);
  return controller && controller->IsTabFullscreen();
}

// --- When the browser state is rebuilt. --------------------------------------
//
// The snapshot used to be rebuilt every 200 ms whether anything had changed
// or not: on a still page, five wakeups a second to walk every tab and build
// JSON nobody would be sent. It is now rebuilt when something it reports may
// have changed -- the tab strip, the active tab's page, its zoom, its reader
// mode verdict, and every command, navigation and setting the shell sends --
// and the timer stays as a safety net for anything not covered.

enum class StateUpdateReason { kEvent, kPoll };

// Events come in bursts -- a load reports its progress many times a second --
// so a rebuild runs at once when none ran recently, and otherwise once this
// long after the last one.
constexpr base::TimeDelta kMinEventStateUpdateInterval =
    base::Milliseconds(100);

struct StateUpdateScheduler {
  bool pending = false;
  base::TimeTicks last_run;
};

// UI thread only.
StateUpdateScheduler& GetStateUpdateScheduler() {
  static StateUpdateScheduler scheduler;
  return scheduler;
}

void UpdateBrowserStateOnUiThread(uint64_t generation,
                                  StateUpdateReason reason);
// Defined below, with the inset retry and the poll they start.
void EnsureViewportInsetRetry(
    uint64_t generation,
    const std::map<gfx::AcceleratedWidget, int>& bottom_insets);
void EnsureStatePoll(uint64_t generation);

void RunRequestedBrowserStateUpdate(uint64_t generation) {
  GetStateUpdateScheduler().pending = false;
  UpdateBrowserStateOnUiThread(generation, StateUpdateReason::kEvent);
}

// Asks for the browser state to be rebuilt and sent if it changed. Any
// thread; cheap to call often.
void RequestBrowserStateUpdate() {
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  uint64_t generation = 0;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
    generation = state.browser_generation;
  }
  if (!ui_task_runner) {
    return;
  }
  if (!ui_task_runner->BelongsToCurrentThread()) {
    ui_task_runner->PostTask(FROM_HERE,
                             base::BindOnce(&RequestBrowserStateUpdate));
    return;
  }
  StateUpdateScheduler& scheduler = GetStateUpdateScheduler();
  if (scheduler.pending) {
    return;
  }
  scheduler.pending = true;
  const base::TimeDelta wait =
      std::max(base::TimeDelta(), scheduler.last_run +
                                      kMinEventStateUpdateInterval -
                                      base::TimeTicks::Now());
  ui_task_runner->PostDelayedTask(
      FROM_HERE, base::BindOnce(&RunRequestedBrowserStateUpdate, generation),
      wait);
}

// Requests a rebuild when it goes out of scope, so a function with many
// returns asks on every one of them.
class ScopedBrowserStateUpdate {
 public:
  ScopedBrowserStateUpdate() = default;
  ScopedBrowserStateUpdate(const ScopedBrowserStateUpdate&) = delete;
  ScopedBrowserStateUpdate& operator=(const ScopedBrowserStateUpdate&) =
      delete;
  ~ScopedBrowserStateUpdate() { RequestBrowserStateUpdate(); }
};

// Opt-in history diagnostics. No URLs/origins or page content are logged.
// Visual-state and presentation callbacks are milestones after commit, not
// proof that the first frame contained meaningful content or was never white.
class HistoryNavigationDiagnostics : public content::WebContentsObserver {
 public:
  explicit HistoryNavigationDiagnostics(content::WebContents* contents)
      : content::WebContentsObserver(contents) {}
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame())
      weak_factory_.InvalidateWeakPtrs();
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!VLOG_IS_ON(1) || !handle->IsInPrimaryMainFrame())
      return;
    const bool history =
        (handle->GetPageTransition() & ui::PAGE_TRANSITION_FORWARD_BACK) != 0;
    VLOG(1) << "OHOS navigation id=" << handle->GetNavigationId()
            << " history=" << history
            << " reload=" << static_cast<int>(handle->GetReloadType())
            << " same_document=" << handle->IsSameDocument()
            << " committed=" << handle->HasCommitted()
            << " error=" << handle->IsErrorPage()
            << " bfcache=" << handle->IsServedFromBackForwardCache()
            << " elapsed_ms="
            << (base::TimeTicks::Now() - handle->NavigationStart())
                   .InMilliseconds();
    if (!history || !handle->HasCommitted() || handle->IsSameDocument() ||
        web_contents()->GetVisibility() != content::Visibility::VISIBLE)
      return;
    weak_factory_.InvalidateWeakPtrs();
    navigation_id_ = handle->GetNavigationId();
    committed_ = base::TimeTicks::Now();
    document_ = web_contents()->GetPrimaryMainFrame()->GetWeakDocumentPtr();
    // Let the pending entry clear before probing the committed document.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&HistoryNavigationDiagnostics::Probe,
                                 weak_factory_.GetWeakPtr()));
  }
  void OnVisibilityChanged(content::Visibility visibility) override {
    if (visibility != content::Visibility::VISIBLE)
      weak_factory_.InvalidateWeakPtrs();
  }
  void WebContentsDestroyed() override { weak_factory_.InvalidateWeakPtrs(); }

 private:
  bool Matches() const {
    auto* frame = document_.AsRenderFrameHostIfValid();
    return frame && web_contents() &&
           web_contents()->GetPrimaryMainFrame() == frame &&
           web_contents()->GetVisibility() == content::Visibility::VISIBLE &&
           !web_contents()->GetController().GetPendingEntry();
  }
  void Probe() {
    if (!Matches())
      return;
    document_.AsRenderFrameHostIfValid()->InsertVisualStateCallback(
        base::BindOnce(&HistoryNavigationDiagnostics::OnSubmitted,
                       weak_factory_.GetWeakPtr()));
  }
  void OnSubmitted(bool success) {
    if (!success || !Matches())
      return;
    Milestone("visual_state");
    const auto widget =
        GetBrowserWidget(FindBrowserForWebContents(web_contents()));
    auto* host = aura::WindowTreeHost::GetForAcceleratedWidget(widget);
    if (!host || !host->compositor())
      return;
    host->compositor()->RequestSuccessfulPresentationTimeForNextFrame(
        base::BindOnce(&HistoryNavigationDiagnostics::OnPresented,
                       weak_factory_.GetWeakPtr()));
    // Diagnostic-only redraw allows observing otherwise static restored pages.
    host->compositor()->ScheduleFullRedraw();
  }
  void OnPresented(const viz::FrameTimingDetails&) {
    if (Matches())
      Milestone("presentation");
  }
  void Milestone(const char* stage) const {
    VLOG(1) << "OHOS history id=" << navigation_id_ << " stage=" << stage
            << " since_commit_ms="
            << (base::TimeTicks::Now() - committed_).InMilliseconds();
  }
  int64_t navigation_id_ = 0;
  base::TimeTicks committed_;
  content::WeakDocumentPtr document_;
  base::WeakPtrFactory<HistoryNavigationDiagnostics> weak_factory_{this};
};

// Watches one tab, active or not, for what the tab list reports of every tab:
// its title and whether it is making a sound. The tab strip hears of both too,
// but only after Chromium's 200 ms UI coalescing.
class TabStateWatcher
    : public content::WebContentsObserver,
      public content::WebContentsUserData<TabStateWatcher> {
 public:
  ~TabStateWatcher() override = default;

  void TitleWasSet(content::NavigationEntry* entry) override {
    RequestBrowserStateUpdate();
  }
  void OnAudioStateChanged(bool audible) override {
    RequestBrowserStateUpdate();
  }

  // Applies the shell's per-site desktop choice to every tab, active or not.
  // A tab opened by an extension never passes through the shell's navigate
  // command, so this is the only place that can give it a desktop user agent.
  //
  // Order matters: SetIsOverridingUserAgent() rebuilds the User-Agent header
  // from the WebContents override, so setting the override first means the
  // very first request already carries the desktop agent. No reload is
  // needed, which keeps a script's background tab on its original timing.
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (!handle->IsInOutermostMainFrame()) {
      return;
    }
    content::WebContents* contents = web_contents();
    if (!contents) {
      return;
    }
    // Navigation audit, one line per main-frame navigation: which URL, who
    // started it (renderer or browser), how, and which agent was in effect.
    // This is what tells a "the tab went back on its own" report apart from
    // "something never navigated at all".
    LOG(WARNING) << "OHOS nav start: url=" << handle->GetURL().spec()
                 << " renderer=" << handle->IsRendererInitiated()
                 << " same_doc=" << handle->IsSameDocument()
                 << " transition=" << static_cast<int>(handle->GetPageTransition())
                 << " ua=" << (contents->GetUserAgentOverride()
                                       .ua_string_override.empty()
                                   ? "device"
                                   : "override");
    const std::string current =
        contents->GetUserAgentOverride().ua_string_override;
    const std::string desktop =
        AuraShellDesktopSiteUserAgent().ua_string_override;
    if (!IsDesktopSiteHost(handle->GetURL())) {
      // Internal pages (chrome://, chrome-extension://) always get the device
      // agent -- including this very navigation: a desktop override left on
      // the WebContents (a previous desktop page in this tab, or an actor
      // that set it after the navigate command cleared it) rides along on
      // the navigation otherwise, and the new tab page then commits WITH the
      // desktop agent (2026-10-21 logs: "nav start ... ua=override" on
      // chrome://new-tab-page-third-party). Marking the HANDLE, not clearing
      // the WebContents here, matters: clearing mid-navigation makes
      // NavigationController reload the page the tab is still on, which
      // cancels this navigation (ERR_ABORTED) -- the store's own watcher
      // marks the handle the same way for the opposite direction.
      if (current == desktop) {
        handle->SetIsOverridingUserAgent(false);
        LOG(WARNING) << "OHOS nav start: device agent forced for internal page";
      }
      // With the "every site" switch on there is no such thing as leaving a
      // desktop site: every http(s) page is a desktop one, and internal pages
      // (chrome://, chrome-extension://) get the device agent before they are
      // navigated to -- see the navigate and home commands. Clearing the
      // override here would make NavigationController reload the page the tab
      // is still on, cancelling the navigation in flight (ERR_ABORTED): the
      // first cold-start tap on an extension tile opened it and was pulled
      // straight back to the new tab page.
      if (DesktopSiteEverywhere()) {
        return;
      }
      // Leaving a desktop site also leaves its user agent behind, or every
      // later site in this tab would keep asking for desktop pages. Only the
      // agent this watcher installed is taken back: a store navigation in
      // flight may have installed the store's own string in the same tick,
      // and clearing everything would strip it.
      if (current == desktop) {
        contents->SetUserAgentOverride(blink::UserAgentOverride(),
                                       /*override_in_new_tabs=*/false);
        SetAuraShellUserAgentPinned(contents, false);
      }
      return;
    }
    if (current != desktop) {
      contents->SetUserAgentOverride(AuraShellDesktopSiteUserAgent(),
                                     /*override_in_new_tabs=*/false);
    }
    // The browser-state poll rewrites a tab's user agent back to the
    // device's unless the tab is pinned, and it runs on every title change
    // and audio blip. Unpinned, the desktop agent was reverted within a poll
    // of being set, the next redirect went out with the phone one, and the
    // tab oscillated -- loading slowly, many times over, and arriving mobile.
    SetAuraShellUserAgentPinned(contents, true);
    handle->SetIsOverridingUserAgent(true);
  }

  // Second half of the audit: whether a navigation finished, and how it ended.
  // A navigation that starts and never finishes (no line here) is a different
  // bug from one that finishes and gets replaced (two starts, one finish).
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!handle->IsInOutermostMainFrame()) {
      return;
    }
    LOG(WARNING) << "OHOS nav finish: url=" << handle->GetURL().spec()
                 << " committed=" << handle->HasCommitted()
                 << " error=" << static_cast<int>(handle->GetNetErrorCode());
    if (!handle->HasCommitted()) {
      return;
    }
    // A page that has just arrived starts with its bars shown, and the fresh
    // renderer reports its controls at the bottom for a frame or two before
    // the page's own offset lands. Show the bars here promptly and hold the
    // drops off the shell for a moment, so the top bar does not step up and
    // back on every load and every pull-to-refresh reload.
    content::WebContents* contents = web_contents();
    if (!contents) {
      return;
    }
    ShowBrowserControls(contents);
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    state.controls_ratio_hold_until =
        base::TimeTicks::Now() + base::Milliseconds(250);
  }

 private:
  friend class content::WebContentsUserData<TabStateWatcher>;

  explicit TabStateWatcher(content::WebContents* contents)
      : content::WebContentsObserver(contents),
        content::WebContentsUserData<TabStateWatcher>(*contents),
        history_diagnostics_(contents) {
    ShellLoadingUiState::CreateForWebContents(contents);
  }

  HistoryNavigationDiagnostics history_diagnostics_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(TabStateWatcher);

// Attaches a TabStateWatcher to `contents` if none is there yet. Every tab,
// not just the active one: a tab an extension opens in the background reaches
// its first navigation before the shell's navigate command, and even before
// the tab strip change that WatchEveryTab() waits for, so the watcher must be
// on it from the moment the snapshot loop first sees the tab. CreateForWeb-
// Contents is a no-op on a tab that already has one.
void WatchTabState(content::WebContents* contents) {
  if (!contents) {
    return;
  }
  TabStateWatcher::CreateForWebContents(contents);
}

class StartupHandoff {
 public:
  explicit StartupHandoff(TabStripModel* tabs) : tabs_(tabs) {}

  void Invalidate(const char* reason) {
    if (!token_.empty()) {
      Trace(pending_ ? "invalidate_pending" : "invalidate_idle", reason);
    }
    weak_factory_.InvalidateWeakPtrs();
    pending_ = false;
    retry_after_same_document_ = false;
  }

  void SameDocumentNavigationStarted() {
    const bool retry = retry_after_same_document_ ||
                       (pending_ && phase_ == "frame");
    Invalidate("same_document_start");
    retry_after_same_document_ = retry;
  }

  void SameDocumentNavigationFinished() {
    const bool retry = retry_after_same_document_ ||
                       (pending_ && phase_ == "frame");
    Invalidate("same_document_finish");
    if (retry) {
      retry_after_same_document_ = true;
      // Finish the navigation observer stack before checking pending entries.
      // A new request, cross-document navigation, tab switch or cancellation
      // invalidates this task just like a renderer/presentation callback.
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&StartupHandoff::RetryAfterSameDocumentNavigation,
                         weak_factory_.GetWeakPtr()));
    }
  }

  void Request(gfx::AcceleratedWidget widget, const base::DictValue& command) {
    const std::string* token = command.FindString("startupToken");
    const std::string* phase = command.FindString("startupPhase");
    if (!token || token->empty() || token->size() > 128 || !phase ||
        widget == gfx::kNullAcceleratedWidget) {
      return;
    }
    if (*phase == "cancel") {
      if (*token == token_) {
        Invalidate("shell_cancel");
        token_.clear();
        probe_url_ = GURL();
      }
      return;
    }
    if (*phase != "ready" && *phase != "frame") {
      return;
    }
    if (*token != token_) {
      if (*phase != "ready") {
        return;
      }
      Invalidate("token_replaced");
      token_ = *token;
      probe_url_ = GURL();
    }
    widget_ = widget;
    request_id_ = command.FindInt("requestId").value_or(0);
    if (request_id_ <= 0) {
      return;
    }
    if (pending_ && phase_ == *phase &&
        base::TimeTicks::Now() - started_ < base::Seconds(4)) {
      Trace("request", "coalesced_pending");
      return;
    }
    Invalidate(pending_ ? "request_timeout_or_phase_change" : "request_prepare");
    phase_ = *phase;
    content::WebContents* contents = tabs_->GetActiveWebContents();
    if (!contents) {
      Trace("request", "no_active_contents");
      Reply("waiting");
      return;
    }
    if (contents->GetVisibility() != content::Visibility::VISIBLE) {
      Trace("request", "contents_hidden");
      Reply("waiting");
      return;
    }
    if (contents->GetController().GetPendingEntry()) {
      Trace("request", "navigation_pending");
      Reply("waiting");
      return;
    }
    content::RenderFrameHost* frame = contents->GetPrimaryMainFrame();
    if (!frame || !frame->IsRenderFrameLive()) {
      Trace("request", "frame_not_live");
      Reply("waiting");
      return;
    }
    document_ = frame->GetWeakDocumentPtr();
    ++document_id_;
    if (phase_ == "frame") {
      // A successful probe must precede this phase. Never expose the probe
      // document, including a restored copy of it in another tab.
      if (probe_url_.is_empty()) {
        Trace("request", "probe_not_ready");
        Reply("waiting");
        return;
      }
      if (frame->GetLastCommittedURL() == probe_url_) {
        // A one-shot shell navigation can be coalesced/overwritten during
        // startup. Carry its destination with the retried frame request. Only
        // recover from this transaction's authenticated probe document; the
        // pending-entry guard above prevents restarting an in-flight load.
        const std::string* resume_url = command.FindString("url");
        if (resume_url) {
          const GURL destination(*resume_url);
          if (destination.is_valid() && destination != probe_url_) {
            NavigateOnUiThread(widget_, destination,
                               ui::PAGE_TRANSITION_AUTO_TOPLEVEL, 0);
          }
        }
        Trace("request", "probe_document");
        Reply("waiting");
        return;
      }
      pending_ = true;
      started_ = base::TimeTicks::Now();
      ++work_id_;
      Trace("request", "frame_accepted");
      frame->InsertVisualStateCallback(base::BindOnce(
          &StartupHandoff::OnSubmitted, weak_factory_.GetWeakPtr()));
      return;
    }
    pending_ = true;
    started_ = base::TimeTicks::Now();
    ++work_id_;
    Trace("request", "ready_accepted");
    frame->ExecuteJavaScriptInIsolatedWorld(
        u"document.documentElement && "
        u"document.documentElement.getAttribute('data-lumie-startup') || ''",
        base::BindOnce(&StartupHandoff::OnReady, weak_factory_.GetWeakPtr()),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
  }

 private:
  void RetryAfterSameDocumentNavigation() {
    retry_after_same_document_ = false;
    if (phase_ != "frame" || token_.empty() || request_id_ <= 0) {
      return;
    }
    Trace("retry", "same_document_finished");
    base::DictValue command;
    command.Set("startupToken", token_);
    command.Set("startupPhase", phase_);
    command.Set("requestId", request_id_);
    // Rebuild both visual-state and presentation proof for the current page;
    // never reuse the proof invalidated by the same-document navigation.
    Request(widget_, command);
  }

  bool Matches() const {
    auto* browser = FindBrowserForWidget(widget_);
    auto* frame = document_.AsRenderFrameHostIfValid();
    auto* contents = tabs_->GetActiveWebContents();
    return browser && browser->GetTabStripModel() == tabs_ && frame &&
           contents && contents->GetPrimaryMainFrame() == frame &&
           contents->GetVisibility() == content::Visibility::VISIBLE &&
           !contents->GetController().GetPendingEntry();
  }

  void OnReady(base::Value value) {
    pending_ = false;
    const bool matches = Matches();
    const bool authenticated = value.is_string() && value.GetString() == token_;
    Trace("ready_callback",
          matches && authenticated ? "authenticated" : "rejected");
    if (!matches || !authenticated) {
      Reply("waiting");
      return;
    }
    probe_url_ = document_.AsRenderFrameHostIfValid()->GetLastCommittedURL();
    Reply("ready");
  }

  void OnSubmitted(bool success) {
    const bool matches = Matches();
    Trace("visual_state_callback",
          success ? (matches ? "submitted" : "document_changed")
                  : "submission_failed");
    if (!success || !matches) {
      pending_ = false;
      Reply("waiting");
      return;
    }
    auto* host = aura::WindowTreeHost::GetForAcceleratedWidget(widget_);
    if (!host || !host->compositor()) {
      Trace("presentation_request", "no_compositor");
      pending_ = false;
      Reply("waiting");
      return;
    }
    Trace("presentation_request", "registered");
    host->compositor()->RequestSuccessfulPresentationTimeForNextFrame(
        base::BindOnce(&StartupHandoff::OnPresented,
                       weak_factory_.GetWeakPtr()));
    // Static/blank/error pages may have no further damage of their own.
    host->compositor()->ScheduleFullRedraw();
  }

  void OnPresented(const viz::FrameTimingDetails&) {
    pending_ = false;
    const bool matches = Matches();
    Trace("presentation_callback",
          matches ? "document_matched" : "document_changed");
    if (!matches) {
      Reply("waiting");
      return;
    }
    Reply("presented");
  }

  void Reply(const char* status) {
    Trace("reply", status);
    base::DictValue event;
    event.Set("event", "startupAck");
    event.Set("startupToken", token_);
    event.Set("startupPhase", phase_);
    event.Set("startupStatus", status);
    event.Set("requestId", request_id_);
    DispatchRuntimeEvent(widget_, std::move(event));
  }

  void Trace(const char* stage, const char* detail) const {
    // Trace-only diagnostics: correlate retries and callbacks without exposing
    // the restored URL or the shell's authentication token.
    TRACE_EVENT_INSTANT("startup", "OhosStartupHandoff", "stage", stage,
                        "detail", detail, "phase", phase_, "request_id",
                        request_id_, "work_id", work_id_, "document_id",
                        document_id_);
  }

  const raw_ptr<TabStripModel> tabs_;
  gfx::AcceleratedWidget widget_ = gfx::kNullAcceleratedWidget;
  std::string token_;
  std::string phase_;
  GURL probe_url_;
  content::WeakDocumentPtr document_;
  int request_id_ = 0;
  uint64_t work_id_ = 0;
  uint64_t document_id_ = 0;
  bool pending_ = false;
  bool retry_after_same_document_ = false;
  base::TimeTicks started_;
  base::WeakPtrFactory<StartupHandoff> weak_factory_{this};
};

// Watches one window's tab strip, and the active tab in it, for anything the
// browser state reports.
class BrowserStateWatcher : public TabStripModelObserver,
                            public content::WebContentsObserver,
                            public zoom::ZoomObserver,
                            public dom_distiller::DistillabilityObserver {
 public:
  BrowserStateWatcher(TabStripModel* tabs, gfx::AcceleratedWidget widget)
      : tabs_(tabs), widget_(widget), startup_(tabs) {
    tabs_->AddObserver(this);
    Follow(tabs_->GetActiveWebContents());
    WatchEveryTab();
  }
  BrowserStateWatcher(const BrowserStateWatcher&) = delete;
  BrowserStateWatcher& operator=(const BrowserStateWatcher&) = delete;
  ~BrowserStateWatcher() override { Follow(nullptr); }

  void RequestStartup(gfx::AcceleratedWidget widget,
                      const base::DictValue& command) {
    startup_.Request(widget, command);
  }

  // TabStripModelObserver:
  void OnTabStripModelChanged(TabStripModel* tab_strip_model,
                              const TabStripModelChange& change,
                              const TabStripSelectionChange& selection) override {
    NotifyRestorableTabClosures(widget_, tab_strip_model, change);
    Follow(tab_strip_model->GetActiveWebContents());
    WatchEveryTab();
    RequestBrowserStateUpdate();
  }
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override {
    RequestBrowserStateUpdate();
  }
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override {
    RequestBrowserStateUpdate();
  }
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;

  // content::WebContentsObserver, for the active tab:
  void DidStartLoading() override { RequestBrowserStateUpdate(); }
  void DidStopLoading() override {
    content::WebContents* contents = web_contents();
    if (contents &&
        contents->GetVisibleURL() != contents->GetLastCommittedURL()) {
      LOG(WARNING) << "OHOS did stop loading: visible="
                   << UrlForLog(contents->GetVisibleURL())
                   << " committed=" << UrlForLog(contents->GetLastCommittedURL());
    }
    RequestBrowserStateUpdate();
  }
  // 首次「有内容的绘制」= 用户真正看到页面的时刻。此前只有 nav start 与
  // did stop loading，中间那段空白无从判断，导致「打开慢」分不清是白屏久
  // 还是加载久。hilog 自带毫秒时间戳，与 nav start 相减即首屏耗时。
  void DidFirstVisuallyNonEmptyPaint() override {
    content::WebContents* contents = web_contents();
    const std::string url =
        contents ? UrlForLog(contents->GetVisibleURL()) : std::string();
    LOG(WARNING) << "OHOS first contentful paint: url=" << url;
  }
  void LoadProgressChanged(double progress) override {
    RequestBrowserStateUpdate();
  }
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame()) {
      if (handle->IsSameDocument()) {
        startup_.SameDocumentNavigationStarted();
      } else {
        startup_.Invalidate("main_document_start");
      }
    }
  }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame()) {
      if (handle->IsSameDocument()) {
        startup_.SameDocumentNavigationFinished();
      } else {
        startup_.Invalidate(handle->HasCommitted() ? "main_document_committed"
                                                 : "main_document_not_committed");
      }
    }
    RequestBrowserStateUpdate();
  }
  void PrimaryPageChanged(content::Page& page) override {
    startup_.Invalidate("primary_page_changed");
    RequestBrowserStateUpdate();
  }
  void RenderViewHostChanged(content::RenderViewHost* old_host,
                             content::RenderViewHost* new_host) override {
    RequestBrowserStateUpdate();
  }
  void TitleWasSet(content::NavigationEntry* entry) override {
    RequestBrowserStateUpdate();
  }
  void DidChangeVisibleSecurityState() override {
    RequestBrowserStateUpdate();
  }
  void DidToggleFullscreenModeForTab(bool entered_fullscreen,
                                     bool will_cause_resize) override {
    RequestBrowserStateUpdate();
  }
  void OnWebContentsFocused(content::RenderWidgetHost* host) override {
    RequestBrowserStateUpdate();
  }
  void OnWebContentsLostFocus(content::RenderWidgetHost* host) override {
    RequestBrowserStateUpdate();
  }
  void WebContentsDestroyed() override {
    startup_.Invalidate("contents_destroyed");
    // Not through Follow(): the distiller's driver may already be gone, and
    // asking to remove an observer from it would make a new one.
    if (zoom_) {
      zoom_->RemoveObserver(this);
      zoom_ = nullptr;
    }
    Observe(nullptr);
  }

  // zoom::ZoomObserver:
  void OnZoomControllerDestroyed(zoom::ZoomController* controller) override {
    controller->RemoveObserver(this);
    zoom_ = nullptr;
  }
  void OnZoomChanged(
      const zoom::ZoomController::ZoomChangedEventData& data) override {
    RequestBrowserStateUpdate();
  }

  // dom_distiller::DistillabilityObserver:
  void OnResult(const dom_distiller::DistillabilityResult& result) override {
    RequestBrowserStateUpdate();
  }

 private:
  void Follow(content::WebContents* contents) {
    if (contents == web_contents()) {
      return;
    }
    startup_.Invalidate("active_contents_changed");
    if (content::WebContents* previous = web_contents()) {
      if (zoom_) {
        zoom_->RemoveObserver(this);
        zoom_ = nullptr;
      }
      dom_distiller::RemoveObserver(previous, this);
    }
    Observe(contents);
    if (contents) {
      zoom_ = zoom::ZoomController::FromWebContents(contents);
      if (zoom_) {
        zoom_->AddObserver(this);
      }
      dom_distiller::AddObserver(contents, this);
    }
  }

  // One TabStateWatcher per tab in the strip. The watcher lives on the
  // WebContents as user data, so it is created with the tab and destroyed with
  // it; here we only make sure each current tab has one.
  void WatchEveryTab() {
    for (int index = 0; index < tabs_->count(); ++index) {
      WatchTabState(tabs_->GetWebContentsAt(index));
    }
  }

  const raw_ptr<TabStripModel> tabs_;
  const gfx::AcceleratedWidget widget_;
  StartupHandoff startup_;
  raw_ptr<zoom::ZoomController> zoom_ = nullptr;
};

std::map<TabStripModel*, std::unique_ptr<BrowserStateWatcher>>&
GetBrowserStateWatchers() {
  static base::NoDestructor<
      std::map<TabStripModel*, std::unique_ptr<BrowserStateWatcher>>>
      watchers;
  return *watchers;
}

void BrowserStateWatcher::OnTabStripModelDestroyed(
    TabStripModel* tab_strip_model) {
  Follow(nullptr);
  auto& watchers = GetBrowserStateWatchers();
  auto it = watchers.find(tab_strip_model);
  if (it == watchers.end()) {
    return;
  }
  // Not deleted here: the model is still walking its observers.
  std::unique_ptr<BrowserStateWatcher> self = std::move(it->second);
  watchers.erase(it);
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                             std::move(self));
  RequestBrowserStateUpdate();
}

// Starts watching `tabs` if nothing does yet. Every rebuild calls this for
// every window, so a new window is watched from its first one.
void WatchBrowserState(TabStripModel* tabs, gfx::AcceleratedWidget widget) {
  if (!tabs) {
    return;
  }
  auto& watchers = GetBrowserStateWatchers();
  if (!watchers.contains(tabs)) {
    watchers.emplace(tabs, std::make_unique<BrowserStateWatcher>(tabs, widget));
  }
}

// The top-level fields that differ between two snapshots, for the log line
// that says what an event did not report.
std::string ChangedStateFields(const std::string& before,
                               const std::string& after) {
  std::optional<base::Value> old_value =
      base::JSONReader::Read(before, base::JSON_PARSE_RFC);
  std::optional<base::Value> new_value =
      base::JSONReader::Read(after, base::JSON_PARSE_RFC);
  if (!old_value || !new_value || !old_value->is_dict() ||
      !new_value->is_dict()) {
    return "(all)";
  }
  std::vector<std::string> fields;
  for (const auto [key, value] : new_value->GetDict()) {
    const base::Value* old_field = old_value->GetDict().Find(key);
    if (!old_field || *old_field != value) {
      fields.push_back(key);
    }
  }
  return base::JoinString(fields, ",");
}

void UpdateBrowserStateOnUiThread(uint64_t generation,
                                  StateUpdateReason reason) {
  GetStateUpdateScheduler().last_run = base::TimeTicks::Now();
  std::string ui_family;
  std::map<gfx::AcceleratedWidget, int> bottom_insets;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.ui_task_runner || state.browser_generation != generation) {
      return;
    }
    ui_family = state.ui_family;
    bottom_insets = state.viewport_bottom_inset;
  }

  const bool mobile = IsMobileUiFamily(ui_family);
  ApplyUserAgentToAllTabs(mobile, /*reload=*/false);
  EnsureViewportInsetRetry(generation, bottom_insets);
  EnsureStatePoll(generation);

  std::vector<std::pair<gfx::AcceleratedWidget, std::string>> snapshots;
  std::vector<std::pair<gfx::AcceleratedWidget, bool>> page_fullscreen;
  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach(
        [&snapshots, &page_fullscreen, &ui_family, &bottom_insets](
            BrowserWindowInterface* browser) {
          const gfx::AcceleratedWidget widget = GetBrowserWidget(browser);
          if (widget != gfx::kNullAcceleratedWidget) {
            const auto inset = bottom_insets.find(widget);
            TabStripModel* tabs = browser->GetTabStripModel();
            WatchBrowserState(tabs, widget);
            UpdateShellAccessibility(widget,
                                     tabs ? tabs->GetActiveWebContents() : nullptr);
            if (inset != bottom_insets.end() && tabs) {
              ApplyViewportInsets(tabs->GetActiveWebContents(), inset->second);
            }
            if (tabs && IsWebAppBrowser(browser)) {
              // A tab moved into an app can retain its old page transform.
              ApplyTopControlsOffset(tabs->GetActiveWebContents(), 0.0f);
            }
            int widget_top_controls_height = 0;
            {
              RuntimeBridgeState& state = GetState();
              base::AutoLock lock(state.lock);
              widget_top_controls_height =
                  state.GetControlsLocked(widget).top_height;
            }
            if (widget_top_controls_height > 0 && tabs &&
                !IsWebAppBrowser(browser)) {
              content::WebContents* active = tabs->GetActiveWebContents();
              content::RenderWidgetHostView* view =
                  active ? active->GetRenderWidgetHostView() : nullptr;
              bool switched = false;
              {
                RuntimeBridgeState& state = GetState();
                base::AutoLock lock(state.lock);
                uintptr_t& shown = state.controls_shown_for[widget];
                switched = view && shown != reinterpret_cast<uintptr_t>(view);
                if (view) {
                  shown = reinterpret_cast<uintptr_t>(view);
                }
              }
              // A new page in the same view: bring both bars back, as Chrome
              // on Android does when a page starts loading. With them hidden
              // the reader would land on a page with no address to read and
              // no dock, and only scrolling back up would bring them.
              content::NavigationEntry* entry =
                  active ? active->GetController().GetLastCommittedEntry()
                         : nullptr;
              const int entry_id = entry ? entry->GetUniqueID() : 0;
              bool new_page = false;
              {
                RuntimeBridgeState& state = GetState();
                base::AutoLock lock(state.lock);
                int& shown_entry = state.controls_shown_for_entry[widget];
                new_page = !switched && entry_id != 0 && shown_entry != 0 &&
                           shown_entry != entry_id;
                shown_entry = entry_id;
              }
              // A new view must be told once that the bars are shown: this is
              // not just cosmetic state, the call also syncs the renderer's
              // visual properties/controls offset, and without it the new
              // page's first frames carry the previous view's offset and the
              // top bar bobs on every load (measured on 1.0.221, which tried
              // to skip this when the bars looked shown already -- the jump
              // then appeared even with the "desktop site" switch off).
              if (switched) {
                LOG(WARNING) << "OHOS browser controls: showing on new view";
                ShowBrowserControls(active);
              } else if (new_page) {
                active->UpdateBrowserControlsState(
                    cc::BrowserControlsState::kBoth,
                    cc::BrowserControlsState::kShown, /*animate=*/true,
                    std::nullopt);
              }
            }
            snapshots.emplace_back(
                widget, BuildBrowserStateJson(ui_family, widget, browser));
            page_fullscreen.emplace_back(widget, IsPageFullscreen(browser));
          }
          return true;
        });
  }

  // pageFullscreenChanged, once per change. Read with the rest of the state
  // rather than observed, so it cannot miss a change the page made while
  // the shell was not listening, and costs one bool per window per poll.
  std::set<gfx::AcceleratedWidget> live_widgets;
  for (const auto& [widget, _] : snapshots) {
    live_widgets.insert(widget);
  }
  std::vector<std::pair<gfx::AcceleratedWidget, bool>> fullscreen_changed;
  std::optional<bool> camera_foreground_changed;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const bool was_camera_foreground = state.IsCameraForeground();
    for (gfx::AcceleratedWidget widget : live_widgets) {
      state.observed_browser_widgets.insert(widget);
    }
    for (auto it = state.observed_browser_widgets.begin();
         it != state.observed_browser_widgets.end();) {
      if (!live_widgets.contains(*it)) {
        const gfx::AcceleratedWidget closed_widget = *it;
        it = state.observed_browser_widgets.erase(it);
        state.window_visibility.erase(closed_widget);
        state.window_focus.erase(closed_widget);
        state.page_fullscreen.erase(closed_widget);
        state.last_browser_state_json.erase(closed_widget);
        state.viewport_bottom_inset.erase(closed_widget);
        state.controls_shown_for.erase(closed_widget);
        state.controls_shown_for_entry.erase(closed_widget);
      } else {
        ++it;
      }
    }
    const bool is_camera_foreground = state.IsCameraForeground();
    if (was_camera_foreground != is_camera_foreground) {
      if (!is_camera_foreground) {
        ui::SetOhosApplicationVisible(false);
      }
      camera_foreground_changed = is_camera_foreground;
    }
    for (const auto& [widget, fullscreen] : page_fullscreen) {
      auto [previous, inserted] =
          state.page_fullscreen.try_emplace(widget, false);
      if (previous->second != fullscreen) {
        previous->second = fullscreen;
        fullscreen_changed.emplace_back(widget, fullscreen);
      }
    }
  }
  if (camera_foreground_changed.has_value()) {
    content::MediaCaptureDevices::SetApplicationForegroundForOhos(
        *camera_foreground_changed);
  }
  for (const auto& [widget, fullscreen] : fullscreen_changed) {
    LOG(WARNING) << "OHOS page fullscreen: " << fullscreen;
    base::DictValue event;
    event.Set("event", "pageFullscreenChanged");
    event.Set("fullscreen", fullscreen);
    DispatchRuntimeEvent(widget, std::move(event));
  }

  AuraShellBrowserStateCallback callback;
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  std::vector<std::pair<gfx::AcceleratedWidget, std::string>> changed;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.ui_task_runner || state.browser_generation != generation) {
      return;
    }
    for (const auto& [widget, state_json] : snapshots) {
      std::string& previous = state.last_browser_state_json[widget];
      if (state_json != previous) {
        // Found by the timer, not an event: something an event should have
        // reported. Each such line names a source still to be watched. An
        // event already waiting its turn had reported it.
        if (reason == StateUpdateReason::kPoll && !previous.empty() &&
            !GetStateUpdateScheduler().pending) {
          LOG(WARNING) << "OHOS browser state: poll found unreported change: "
                       << ChangedStateFields(previous, state_json);
        }
        previous = state_json;
        changed.emplace_back(widget, state_json);
      }
    }
    callback = state.browser_state_callback;
  }
  if (callback) {
    for (const auto& [widget, state_json] : changed) {
      callback.Run(widget, state_json);
    }
  }
}

// --- Resending the keyboard's inset. ---------------------------------------
//
// ApplyViewportInsets() resends an inset the page lost, and used to rely on
// the 200 ms poll to be called again. That is its own timer now, running only
// while some window has an inset -- the keyboard is up -- and doing nothing
// but that, so the state poll can slow down without a lost inset waiting for
// it.

constexpr base::TimeDelta kViewportInsetRetryInterval =
    base::Milliseconds(200);

// UI thread only.
bool& ViewportInsetRetryRunning() {
  static bool running = false;
  return running;
}

void RetryViewportInsetsOnUiThread(uint64_t generation) {
  std::map<gfx::AcceleratedWidget, int> bottom_insets;
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.ui_task_runner || state.browser_generation != generation) {
      ViewportInsetRetryRunning() = false;
      return;
    }
    bottom_insets = state.viewport_bottom_inset;
    task_runner = state.ui_task_runner;
  }
  std::erase_if(bottom_insets,
                [](const auto& entry) { return entry.second <= 0; });
  if (bottom_insets.empty()) {
    ViewportInsetRetryRunning() = false;
    return;
  }
  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach([&bottom_insets](BrowserWindowInterface* browser) {
      const auto inset = bottom_insets.find(GetBrowserWidget(browser));
      TabStripModel* tabs = browser->GetTabStripModel();
      if (inset != bottom_insets.end() && tabs) {
        ApplyViewportInsets(tabs->GetActiveWebContents(), inset->second);
      }
      return true;
    });
  }
  task_runner->PostDelayedTask(
      FROM_HERE, base::BindOnce(&RetryViewportInsetsOnUiThread, generation),
      kViewportInsetRetryInterval);
}

// Starts the retry if a window has an inset and it is not running.
void EnsureViewportInsetRetry(
    uint64_t generation,
    const std::map<gfx::AcceleratedWidget, int>& bottom_insets) {
  if (ViewportInsetRetryRunning() ||
      std::ranges::none_of(bottom_insets,
                           [](const auto& entry) { return entry.second > 0; })) {
    return;
  }
  ViewportInsetRetryRunning() = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(&RetryViewportInsetsOnUiThread, generation),
      kViewportInsetRetryInterval);
}

// The generation whose poll is running, or 0 when none is: it stops in the
// background and is started again by the next rebuild. UI thread only.
uint64_t& StatePollGeneration() {
  static uint64_t generation = 0;
  return generation;
}

void PollBrowserStateOnUiThread(uint64_t generation) {
  if (StatePollGeneration() != generation) {
    return;  // A later generation's poll took over.
  }
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.ui_task_runner || state.browser_generation != generation ||
        !state.IsCameraForeground()) {
      StatePollGeneration() = 0;
      return;
    }
    task_runner = state.ui_task_runner;
  }
  // A rebuild an event asked for within the last interval did this tick's
  // work already: the poll only covers time nothing else did.
  if (base::TimeTicks::Now() - GetStateUpdateScheduler().last_run >=
      kBrowserStatePollInterval) {
    UpdateBrowserStateOnUiThread(generation, StateUpdateReason::kPoll);
  }
  task_runner->PostDelayedTask(
      FROM_HERE, base::BindOnce(&PollBrowserStateOnUiThread, generation),
      kBrowserStatePollInterval);
}

// Starts the poll for `generation` unless it runs already or the app is in
// the background. Every rebuild calls this, so coming back to the
// foreground -- a visibility change, which rebuilds -- starts it again.
void EnsureStatePoll(uint64_t generation) {
  if (StatePollGeneration() == generation) {
    return;
  }
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (!state.IsCameraForeground()) {
      return;
    }
  }
  StatePollGeneration() = generation;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(&PollBrowserStateOnUiThread, generation),
      kBrowserStatePollInterval);
}

void NavigateOnUiThread(gfx::AcceleratedWidget widget,
                        GURL url,
                        ui::PageTransition transition,
                        int attempt) {
  ScopedBrowserStateUpdate update_state;
  // Every navigation the shell asks for passes here; paired with the
  // nav start/finish audit in TabStateWatcher, this says whether a "go home"
  // ever reached the browser at all.
  LOG(WARNING) << "OHOS nav request: url=" << url.spec()
               << " transition=" << transition << " attempt=" << attempt;
  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  if (!browser) {
    if (attempt >= kMaxBrowserLookupAttempts) {
      LOG(ERROR) << "OHOS Aura shell could not find a Chromium browser window";
      return;
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&NavigateOnUiThread, widget, std::move(url),
                       transition, attempt + 1),
        kBrowserLookupDelay);
    return;
  }

  content::OpenURLParams params(
      url, content::Referrer(), WindowOpenDisposition::kCurrentTab,
      transition, /*is_renderer_initiated=*/false);
  browser->OpenURL(params, {});
}

void ShutdownOnUiThread() {
  WindowlessKeepAlive().reset();
  chrome::ExitIgnoreUnloadHandlers();
}

// Whether a widget belonging to the browser window -- a permission prompt, the
// Bluetooth device chooser -- holds activation right now. Owned and child
// widgets are both checked: bubbles are parented to the browser's native view,
// and which of the two relations aura records for them depends on how they
// were created.
bool BrowserOwnedWidgetIsActive(BrowserWindowInterface* browser) {
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  views::Widget* browser_widget =
      browser_view ? browser_view->GetWidget() : nullptr;
  if (!browser_widget) {
    return false;
  }
  const gfx::NativeView native_view = browser_widget->GetNativeView();
  for (const views::Widget::Widgets& widgets :
       {views::Widget::GetAllOwnedWidgets(native_view),
        views::Widget::GetAllChildWidgets(native_view)}) {
    for (views::Widget* candidate : widgets) {
      if (candidate != browser_widget && candidate->IsActive()) {
        return true;
      }
    }
  }
  return false;
}

// Closes the last shown of the browser's own bubbles and dialogs -- an
// extension's "added" bubble, a permission prompt, a chooser -- and says
// whether there was one. Popups and menus are left alone, and so are windows
// the shell hosts itself: only widgets whose delegate is a dialog.
//
// On a desktop these close when the window loses activation or with Escape.
// A phone has one window and no Escape key, so the back gesture is the only
// way out -- and without this it went to the page, and a bubble with no
// close button stayed until the app was killed.
bool CloseTopBrowserDialog(BrowserWindowInterface* browser) {
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  views::Widget* browser_widget =
      browser_view ? browser_view->GetWidget() : nullptr;
  if (!browser_widget) {
    return false;
  }
  const gfx::NativeView native_view = browser_widget->GetNativeView();
  views::Widget* top = nullptr;
  for (const views::Widget::Widgets& widgets :
       {views::Widget::GetAllOwnedWidgets(native_view),
        views::Widget::GetAllChildWidgets(native_view)}) {
    for (views::Widget* candidate : widgets) {
      if (candidate == browser_widget || !candidate->IsVisible() ||
          candidate->IsClosed() || !candidate->widget_delegate() ||
          !candidate->widget_delegate()->AsDialogDelegate()) {
        continue;
      }
      // The active one if there is one, which is what Escape would close.
      if (!top || candidate->IsActive()) {
        top = candidate;
      }
    }
  }
  if (!top) {
    return false;
  }
  top->CloseWithReason(views::Widget::ClosedReason::kEscKeyPressed);
  return true;
}

// Experimental: postpone showing the browser window after it becomes visible
// again. The screen-off resume path is the reason: for a few hundred
// milliseconds after the screen comes back, the unlock animation still owns the
// GPU, and the first swipe lands in that window. Measured there on a phone:
// Chromium kept a steady 120 Hz while the system compositor stalled 100-400 ms
// per resume (three runs: 290/359/197 ms), i.e. frames were submitted but not
// presented. Postponing the show lets the browser's first composite happen
// after the animation instead of competing with it.
//
// Off by default. --ohos-delayed-resume-ms=300 turns it on for A/B testing;
// values are clamped to 2000 ms and a missing/zero value keeps upstream timing.
base::TimeDelta DelayedResumeDelay() {
  const std::string value = base::CommandLine::ForCurrentProcess()
                                ->GetSwitchValueASCII("ohos-delayed-resume-ms");
  int ms = 0;
  if (value.empty() || !base::StringToInt(value, &ms) || ms <= 0) {
    return base::TimeDelta();
  }
  return base::Milliseconds(std::min(ms, 2000));
}

// Shows the browser window, restores focus and asks for one layout/paint pass.
// Split out of ApplyWindowStateOnUiThread so the delayed-resume path can run it
// later and both paths share one implementation. Re-reads the visibility state
// because a delayed run may arrive after the window was hidden again.
void ShowWindowOnUiThread(gfx::AcceleratedWidget widget) {
  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  if (!browser || !browser->GetWindow()) {
    return;
  }

  bool visible = true;
  bool focused = true;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const auto visibility = state.window_visibility.find(widget);
    const auto focus = state.window_focus.find(widget);
    visible = visibility == state.window_visibility.end() ? state.app_visible
                                                          : visibility->second;
    focused =
        focus == state.window_focus.end() ? state.app_focused : focus->second;
  }
  if (!visible) {
    // Hidden again while the delay ran; that path already hid the window.
    return;
  }

  ui::BaseWindow* window = browser->GetWindow();
  window->ShowInactive();
  if (focused) {
    // Regaining focus must not take activation from the browser's own bubble.
    // A desktop window manager hands activation back to whichever of the
    // app's windows had it; this port does not, so activating the browser
    // window here deactivated the bubble instead. That is how the first
    // requestDevice() of the app's life failed: the OS Bluetooth dialog
    // closes, the chooser opens, the app's focus report arrives a moment
    // later, and the chooser -- which closes on deactivation -- was gone with
    // "NotFoundError: User cancelled".
    if (!BrowserOwnedWidgetIsActive(browser)) {
      window->Activate();
      if (TabStripModel* tabs = browser->GetTabStripModel()) {
        if (content::WebContents* active = tabs->GetActiveWebContents()) {
          active->Focus();
        }
      }
    }
  } else {
    window->Deactivate();
  }

  if (BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
          browser)) {
    browser_view->InvalidateLayout();
    browser_view->SchedulePaint();
  }
}

void ApplyWindowStateOnUiThread(gfx::AcceleratedWidget widget, int attempt) {
  ScopedBrowserStateUpdate update_state;
  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  if (!browser || !browser->GetWindow()) {
    if (attempt >= kMaxBrowserLookupAttempts) {
      LOG(ERROR) << "OHOS Aura shell could not apply browser window state";
      return;
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ApplyWindowStateOnUiThread, widget, attempt + 1),
        kBrowserLookupDelay);
    return;
  }

  bool visible = true;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const auto visibility = state.window_visibility.find(widget);
    visible = visibility == state.window_visibility.end() ? state.app_visible
                                                          : visibility->second;
  }

  ui::BaseWindow* window = browser->GetWindow();
  if (!visible) {
    window->Deactivate();
    window->Hide();
    return;
  }

  const base::TimeDelta delay = DelayedResumeDelay();
  if (delay.is_positive()) {
    LOG(WARNING) << "OHOS delayed resume: show postponed by "
                 << delay.InMilliseconds() << "ms";
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, base::BindOnce(&ShowWindowOnUiThread, widget), delay);
    return;
  }

  ShowWindowOnUiThread(widget);
}

// Pull-to-refresh, reported to the shell as pullToRefresh { state, ... },
// which draws the indicator. Chromium decides everything else, as it does
// for Chrome on Android: only once the page is at the top, not when a
// scroller inside it takes the pull, not with overscroll-behavior-y set, and
// it reloads the page itself when a release is far enough.
void OnPullToRefresh(content::WebContents* contents,
                     std::string_view state,
                     float value,
                     bool refresh) {
  BrowserWindowInterface* browser = FindBrowserForWebContents(contents);
  if (!browser) {
    return;
  }
  base::DictValue event;
  event.Set("event", "pullToRefresh");
  event.Set("state", state);
  if (state == "start") {
    event.Set("threshold", static_cast<double>(value));
  } else if (state == "pull") {
    event.Set("distance", static_cast<double>(value));
  } else if (state == "release") {
    event.Set("refresh", refresh);
    // Diagnostic (1.0.220): Chromium reloads the page itself when the release
    // is far enough -- this line is the only trace of that reload, which
    // otherwise looks like a page "going back on its own" in the nav audit.
    if (refresh) {
      LOG(WARNING) << "OHOS pull-to-refresh: release triggers reload";
    }
  }
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

// Phones only: a tablet or a PC has no pull-to-refresh, as in Chrome.
void ApplyPullToRefresh(bool enabled) {
  content::OverscrollConfig::SetOhosPullToRefresh(
      enabled, enabled ? base::BindRepeating(&OnPullToRefresh)
                       : content::OverscrollConfig::OhosPullToRefreshCallback());
  LOG(WARNING) << "OHOS pull-to-refresh: " << (enabled ? "on" : "off");
}

void ApplyUiFamilyOnUiThread(std::string ui_family) {
  // Idempotent per family: the browser-init path (FindBrowser... below) and
  // the shell's ui_family command can both land here with the same value --
  // 2026-10-21 logs show TWO applications per process start, and each one
  // re-notifies touch UI and re-runs the theme/font reload over every tab,
  // which is the reload that killed extension navigations mid-flight and
  // the layout shift that bounced the top bar on every tap.
  static base::NoDestructor<std::string> last_applied;
  if (ui_family == *last_applied) {
    return;
  }
  *last_applied = ui_family;
  LOG(WARNING) << "OHOS ui family applying: " << ui_family;
  ScopedBrowserStateUpdate update_state;
  const bool mobile = IsMobileUiFamily(ui_family);
  ApplyPullToRefresh(ui_family == "mobile_phone");
  const bool use_touch_ui = ui_family != "aura_pc";
  ui::TouchUiController* controller = ui::TouchUiController::Get();
  // Only notify on an actual change. The old force-flip-then-flip-back ran
  // the touch-UI observers twice on every application even when nothing
  // changed, and one of those observers ends in a reload of every tab.
  if (controller->touch_ui() != use_touch_ui) {
    controller->OnTabletModeToggled(use_touch_ui);
  }

  ApplyUserAgentToAllTabs(mobile, /*reload=*/true);

  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach([](BrowserWindowInterface* browser) {
      if (BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
              browser)) {
        browser_view->OnOhosUiFamilyChanged();
      }
      return true;
    });
  }

  LOG(INFO) << "OHOS Aura shell applied UI family " << ui_family
            << " touch_ui=" << use_touch_ui;
}

void ApplyColorSchemeOnUiThread(std::string color_scheme) {
  ScopedBrowserStateUpdate update_state;
  const ui::NativeTheme::PreferredColorScheme preferred_scheme =
      color_scheme == "dark" ? ui::NativeTheme::PreferredColorScheme::kDark
                             : ui::NativeTheme::PreferredColorScheme::kLight;

  ui::NativeTheme* native_theme = ui::NativeTheme::GetInstanceForNativeUi();
  if (native_theme &&
      native_theme->preferred_color_scheme() != preferred_scheme) {
    native_theme->set_preferred_color_scheme(preferred_scheme);
    native_theme->NotifyOnNativeThemeUpdated();
  }

  ui::NativeTheme* web_theme = ui::NativeTheme::GetInstanceForWeb();
  if (web_theme && web_theme != native_theme &&
      web_theme->preferred_color_scheme() != preferred_scheme) {
    web_theme->set_preferred_color_scheme(preferred_scheme);
    web_theme->NotifyOnNativeThemeUpdated();
  }

  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    int window_count = 0;
    browsers->ForEach([&preferred_scheme,
                       &window_count](BrowserWindowInterface* browser) {
      if (BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
              browser)) {
        // A page's preferred color scheme is computed from the browser
        // window's ColorProvider color mode (GetPreferredColorScheme reads
        // web_contents->GetColorMode(), not web prefs), so a NativeTheme push
        // alone never reaches web content. Pin the window's color mode to the
        // scheme; the provider key carries it and every live page re-themes
        // without a reload.
        std::optional<ui::ColorProviderKey::ColorMode> color_mode =
            preferred_scheme == ui::NativeTheme::PreferredColorScheme::kDark
                ? std::optional(ui::ColorProviderKey::ColorMode::kDark)
                : std::optional(ui::ColorProviderKey::ColorMode::kLight);
        if (views::Widget* widget = browser_view->GetWidget()) {
          widget->SetColorModeOverride(color_mode);
          ++window_count;
        }
        browser_view->InvalidateLayout();
        browser_view->SchedulePaint();
      }
      // Order matters: NotifyPreferencesChanged() re-runs
      // OverrideWebkitPrefs -> GetPreferredColorScheme, which reads the
      // window's color mode. Doing it before SetColorModeOverride made every
      // page recompute with the OLD mode, so the first load stayed light and
      // only a manual reload picked up dark (or vice versa).
      TabStripModel* tabs = browser->GetTabStripModel();
      if (tabs) {
        for (int index = 0; index < tabs->count(); ++index) {
          if (content::WebContents* contents = tabs->GetWebContentsAt(index)) {
            contents->NotifyPreferencesChanged();
          }
        }
      }
      return true;
    });
    // LOG(INFO) is dropped by the hilog Chromium filter; this must be visible
    // whenever a theme switch is being diagnosed on a device.
    LOG(WARNING) << "OHOS color scheme apply " << color_scheme
                 << " windows=" << window_count;
  }
}

void ExecuteBrowserCommandOnUiThread(gfx::AcceleratedWidget widget,
                                     base::DictValue command) {
  ScopedBrowserStateUpdate update_state;
  const std::string* name = command.FindString("command");
  if (name && *name == "requestState") {
    // Sent again even if nothing changed: the shell asking has lost it.
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    state.last_browser_state_json.erase(widget);
    return;
  }
  if (!name) {
    return;
  }

  if (*name == "setColorScheme") {
    // Runtime color-scheme push from the shell (system dark-mode switch or an
    // in-app appearance change). UpdateAuraShellColorScheme is the only writer
    // of state.color_scheme and the only thing that re-themes live web
    // contents via ApplyColorSchemeOnUiThread. The startup entry point calls it
    // once, but the runtime UpdateConfiguration -> Initialize re-call does not,
    // so without this command a system theme switch never reaches web pages.
    if (const std::string* scheme = command.FindString("scheme")) {
      LOG(WARNING) << "OHOS runtime color scheme push " << *scheme;
      UpdateAuraShellColorScheme(*scheme);
    }
    return;
  }

  if (*name == "dateTimePickerResult") {
    CompleteShellDateTimePicker(command);
    return;
  }
  if (*name == "selectPopupResult") {
    CompleteShellSelectPopup(command);
    return;
  }
  if (*name == "contactsPickerResult") {
    CompleteShellContactsPicker(command);
    return;
  }
  if (*name == "nfcTagRead" || *name == "nfcWriteResult" ||
      *name == "nfcError" || *name == "nfcScanStarted") {
    ForwardShellNfcCommand(*name, command);
    return;
  }
  if (*name == "speechRecognitionEvent") {
    ForwardShellSpeechEvent(command);
    return;
  }
  if (*name == "installWebApp") {
    // Chromium's own install dialog, then pwaInstalled when it is done.
    BrowserWindowInterface* browser = FindBrowserForWidget(widget);
    if (!browser) {
      browser = GetActiveBrowser();
    }
    if (browser && web_app::CanCreateWebApp(browser)) {
      web_app::CreateWebAppFromCurrentWebContents(
          browser, web_app::WebAppInstallFlow::kInstallSite);
    }
    return;
  }
  if (*name == "getWebApps") {
    ListShellWebApps(widget, command);
    return;
  }
  if (*name == "uninstallWebApp") {
    UninstallShellWebApp(widget, command);
    return;
  }
  if (*name == "launchWebApp") {
    LaunchShellWebApp(command);
    return;
  }
  if (*name == "exportWebAppIcon") {
    ExportShellWebAppIcon(widget, command);
    return;
  }

  if (*name == "filePickerResult") {
    const std::optional<int> request_id = command.FindInt("requestId");
    const base::ListValue* path_values = command.FindList("paths");
    std::vector<std::string> paths;
    if (path_values) {
      for (const base::Value& path : *path_values) {
        if (path.is_string()) {
          paths.push_back(path.GetString());
        }
      }
    }
    if (request_id) {
      ui::CompleteOhosSelectFileDialog(
          *request_id, paths, command.FindInt("fileTypeIndex").value_or(0),
          command.FindBool("canceled").value_or(paths.empty()));
    }
    return;
  }

  if (*name == "systemPermissionState") {
    auto parse_permission_state = [](const std::string& value) {
      if (value == "allowed") {
        return ::system_permission_settings::SystemPermission::kAllowed;
      }
      if (value == "denied") {
        return ::system_permission_settings::SystemPermission::kDenied;
      }
      return ::system_permission_settings::SystemPermission::kNotDetermined;
    };
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
    if (const std::string* location = command.FindString("location")) {
      ::system_permission_settings::SetOhosSystemPermission(
          ContentSettingsType::GEOLOCATION, parse_permission_state(*location));
      SystemGeolocationSourceOhos::NotifyPermissionChanged();
    }
#endif
    if (const std::string* camera = command.FindString("camera")) {
      ::system_permission_settings::SetOhosSystemPermission(
          ContentSettingsType::MEDIASTREAM_CAMERA,
          parse_permission_state(*camera));
    }
    if (const std::string* microphone = command.FindString("microphone")) {
      ::system_permission_settings::SetOhosSystemPermission(
          ContentSettingsType::MEDIASTREAM_MIC,
          parse_permission_state(*microphone));
    }
    return;
  }

  if (*name == "permissionResult") {
    const base::ListValue* granted_values = command.FindList("granted");
    const base::ListValue* denied_values = command.FindList("denied");
    const size_t granted = granted_values ? granted_values->size() : 0u;
    const size_t denied = denied_values ? denied_values->size() : 0u;
    // Record the outcome before running the continuation: the thing waiting
    // on it is about to ask whether the permission is allowed.
    for (const auto& [answered, outcome] :
         {std::make_pair(granted_values,
                         ::system_permission_settings::SystemPermission::
                             kAllowed),
          std::make_pair(denied_values,
                         ::system_permission_settings::SystemPermission::
                             kDenied)}) {
      if (!answered) {
        continue;
      }
      for (const base::Value& entry : *answered) {
        const std::string* permission = entry.GetIfString();
        std::optional<ContentSettingsType> type =
            permission ? ContentTypeForOhosPermission(*permission)
                       : std::nullopt;
        if (type) {
          ::system_permission_settings::SetOhosSystemPermission(*type,
                                                                outcome);
        }
      }
    }
    if (const std::optional<int> request_id = command.FindInt("requestId")) {
      for (const auto& [perm_name, in_flight_id] :
           InFlightPermissionRequests()) {
        if (in_flight_id != *request_id) {
          continue;
        }
        if (std::optional<ContentSettingsType> type =
                ContentTypeForOhosPermission(perm_name);
            type &&
            ::system_permission_settings::GetOhosSystemPermission(*type) ==
                ::system_permission_settings::SystemPermission::
                    kNotDetermined) {
          ::system_permission_settings::SetOhosSystemPermission(
              *type, ::system_permission_settings::SystemPermission::kDenied);
        }
      }
      std::erase_if(InFlightPermissionRequests(), [id = *request_id](const auto& item) {
        return item.second == id;
      });
      auto pending = PendingPermissionRequests().find(*request_id);
      if (pending != PendingPermissionRequests().end()) {
        std::vector<base::OnceClosure> callbacks = std::move(pending->second);
        PendingPermissionRequests().erase(pending);
        for (auto& done : callbacks) {
          if (done) {
            std::move(done).Run();
          }
        }
      }
    }
    // Nothing to retry on a denial: the permission stays on the asked-once
    // list, and the web API it backs will fail the way an absent one does.
    LOG_IF(WARNING, denied > 0)
        << "OHOS shell denied " << denied << " of " << (granted + denied)
        << " requested permissions";
    return;
  }

  if (*name == "pwaMenuAction") {
    const std::optional<int> session_id = command.FindInt("menuSessionId");
    const std::optional<int> command_id = command.FindInt("commandId");
    if (session_id && command_id) {
      ActivatePwaMenuSession(*session_id, *command_id,
                             command.FindInt("eventFlags").value_or(0));
    }
    return;
  }

  if (*name == "pwaMenuDismiss") {
    if (const std::optional<int> session_id =
            command.FindInt("menuSessionId")) {
      FinishPwaMenuSession(*session_id, false);
    }
    return;
  }

  if (*name == "contextMenuAction") {
    const std::optional<int> request_id = command.FindInt("requestId");
    const std::string* action = command.FindString("action");
    if (request_id && action) {
      RunShellContextMenuAction(*request_id, *action);
    }
    return;
  }

  if (*name == "contextMenuDismissed") {
    if (const std::optional<int> request_id = command.FindInt("requestId")) {
      DismissShellContextMenu(*request_id);
    }
    return;
  }

  if (*name == "passwordAuthReset") {
    // The shell saw something that should end the reuse window early: it went
    // to the background, or moved between an ordinary and an incognito
    // window. Screen lock the engine watches for itself.
    const std::string* why = command.FindString("reason");
    ForgetRecentAuthentication(why ? why->c_str() : "the shell asked");
    return;
  }

  if (*name == "setBrowserChrome") {
    if (const std::string* mode = command.FindString("mode")) {
      SetAuraShellBrowserChrome(*mode);
    }
    return;
  }

  if (*name == "setDevToolsVisible" || *name == "closeDevTools") {
    const std::optional<int> tool_widget = command.FindInt("devToolsWidget");
    BrowserWindowInterface* tools = tool_widget
        ? FindBrowserForWidget(static_cast<gfx::AcceleratedWidget>(*tool_widget))
        : nullptr;
    DevToolsWindow* devtools = DevToolsForBrowser(tools);
    content::WebContents* inspected = devtools ? devtools->GetInspectedWebContents() : nullptr;
    BrowserWindowInterface* owner = FindBrowserForWebContents(inspected);
    if (!owner || GetBrowserWidget(owner) != widget) {
      return;
    }
    BrowserView* view = BrowserView::GetBrowserViewForBrowser(tools);
    views::Widget* native = view ? view->GetWidget() : nullptr;
    if (!native) {
      return;
    }
    if (*name == "closeDevTools") {
      native->Close();
    } else if (command.FindBool("visible").value_or(false)) {
      native->Show();
      native->Activate();
      if (content::WebContents* frontend = devtools->GetDevToolsWebContents()) {
        frontend->Focus();
      }
    } else {
      // Hide the window, not the WebContents/agent. Console and Network keep
      // their session; the inspected page receives pointer and keyboard input.
      native->Hide();
      if (BrowserView* owner_view = BrowserView::GetBrowserViewForBrowser(owner)) {
        owner_view->GetWidget()->Activate();
      }
      inspected->Focus();
    }
    return;
  }

  if (*name == "setAnchorRects") {
    SetAuraShellAnchorRects(widget, command);
    return;
  }

  if (*name == "setSurfaceOffset") {
    SetAuraShellSurfaceOffset(widget, command);
    return;
  }

  if (*name == "sitePermissionDecision") {
    // The user answered the sheet the shell drew for
    // sitePermissionRequested. Handled before the browser lookup below: a
    // question can outlive the window that asked it.
    const std::optional<int> id = command.FindInt("requestId");
    const std::string* decision = command.FindString("decision");
    if (id && decision) {
      ResolveShellPermissionRequest(*id, *decision);
    }
    return;
  }

  if (*name == "defaultBrowserState") {
    std::optional<bool> is_default;
    if (command.FindBool("known").value_or(true)) {
      is_default = command.FindBool("isDefault");
    }
    AuraShellDefaultBrowserStateCallback callback;
    {
      RuntimeBridgeState& state = GetState();
      base::AutoLock lock(state.lock);
      state.is_default_browser = is_default;
      callback = state.default_browser_state_callback;
    }
    if (callback) {
      callback.Run(is_default);
    }
    return;
  }

  if (*name == "systemCapabilities") {
    std::optional<bool> is_default;
    if (command.FindBool("known").value_or(true)) {
      is_default = command.FindBool("isDefault");
    }
    AuraShellDefaultBrowserStateCallback callback;
    RuntimeBridgeState& state = GetState();
    {
      base::AutoLock lock(state.lock);
      state.huawei_wallet_available =
          command.FindBool("huaweiWalletAvailable").value_or(false);
      state.is_default_browser = is_default;
      callback = state.default_browser_state_callback;
    }
    if (callback) {
      callback.Run(is_default);
    }
    return;
  }

  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
  if (*name == "fallbackWebPopupToTab") {
    const double popup_widget = command.FindDouble("popupWidget").value_or(0);
    if (popup_widget > 0 && std::isfinite(popup_widget) &&
        std::floor(popup_widget) == popup_widget &&
        popup_widget < static_cast<double>(
                           std::numeric_limits<gfx::AcceleratedWidget>::max())) {
      browser = FindBrowserForWidget(
          static_cast<gfx::AcceleratedWidget>(popup_widget));
    }
    MoveWebPopupToTab(browser);
    return;
  }
  if (*name == "startupProbe") {
    if (tabs && widget != gfx::kNullAcceleratedWidget) {
      WatchBrowserState(tabs, widget);
      GetBrowserStateWatchers().at(tabs)->RequestStartup(widget, command);
    }
    return;
  }
  if (*name == "pictureInPictureAction") {
    const double target = command.FindDouble("pipWidget").value_or(0);
    const std::string* action = command.FindString("pipAction");
    if (!action || !std::isfinite(target) || target <= 0 ||
        target >= static_cast<double>(
                      std::numeric_limits<gfx::AcceleratedWidget>::max()) ||
        std::floor(target) != target ||
        !IsAuraShellPictureInPictureWindow(
             static_cast<gfx::AcceleratedWidget>(target)).value_or(false)) {
      return;
    }
    auto* manager = PictureInPictureWindowManager::GetInstance();
    content::WebContents* contents = manager->GetWebContents();
    if (!contents || !contents->HasPictureInPictureVideo() ||
        manager->GetChildWebContents()) {
      return;
    }
    auto* host = aura::WindowTreeHost::GetForAcceleratedWidget(
        static_cast<gfx::AcceleratedWidget>(target));
    if (!host || !host->window()) {
      return;
    }
    content::PictureInPictureWindowController* window_controller = nullptr;
    for (views::Widget* candidate :
         views::Widget::GetAllChildWidgets(host->window())) {
      if (candidate->GetName() == "PictureInPictureWindow" &&
          candidate == candidate->GetTopLevelWidget()) {
        window_controller =
            static_cast<VideoOverlayWindowViews*>(candidate)->GetController();
        break;
      }
    }
    if (!window_controller || window_controller->GetWebContents() != contents) {
      return;
    }
    if (*action == "close" || *action == "restore") {
      using UiBehavior = PictureInPictureWindowManager::UiBehavior;
      manager->ExitPictureInPictureViaWindowUi(
          *action == "close" ? UiBehavior::kCloseWindowAndPauseVideo
                             : UiBehavior::kCloseWindowAndFocusOpener);
    } else if (*action == "play" || *action == "pause" || *action == "state") {
      auto* controller = content::PictureInPictureWindowController::
          GetOrCreateVideoPictureInPictureController(contents);
      if (*action == "play") {
        controller->Play();
      } else if (*action == "pause") {
        controller->Pause();
      }
      base::DictValue event;
      event.Set("event", "pictureInPictureState");
      event.Set("pipWidget", target);
      event.Set("pipPlaying", controller->IsPlayerActive());
      DispatchRuntimeEvent(widget, std::move(event));
    }
    return;
  }
  if (*name == "setDownloadDirectory" && !browser) {
    // Sent as the shell's page appears, often before the browser exists; the
    // directory is kept and applied once a profile is there.
    if (const std::string* uri = command.FindString("uri")) {
      SetShellDownloadDirectory(nullptr, *uri);
    }
    return;
  }
  if (HandleShellExtensionUpdateCommand(*name, widget, browser, command)) {
    return;
  }
  content::WebContents* active = tabs ? tabs->GetActiveWebContents() : nullptr;
  if ((*name == "handleBack" || *name == "back" || *name == "home" ||
       *name == "closeTabById") &&
      !MatchesShellBackTarget(active, command)) {
    if (*name == "handleBack") {
      base::DictValue event;
      event.Set("event", "backHandled");
      event.Set("handled", true);
      event.Set("requestId", command.FindInt("requestId").value_or(0));
      DispatchRuntimeEvent(widget, std::move(event));
    }
    return;
  }
  if (!browser || !tabs) {
    LOG(ERROR) << "OHOS Aura shell command has no active browser: " << *name;
    return;
  }

  if (IsShellServiceCommand(*name)) {
    HandleShellServiceCommand({widget, browser, browser->GetProfile()}, *name,
                              command);
    return;
  }

  if (*name == "findInPage" && active) {
    const std::string* text = command.FindString("text");
    auto* helper = find_in_page::FindTabHelper::FromWebContents(active);
    if (text && helper) {
      FindResultRelay::Get().Watch(helper);
      helper->StartFinding(base::UTF8ToUTF16(*text),
                           command.FindBool("forward").value_or(true),
                           /*case_sensitive=*/false, /*find_match=*/true);
    }
    return;
  }
  if (*name == "stopFind" && active) {
    if (auto* helper = find_in_page::FindTabHelper::FromWebContents(active)) {
      helper->StopFinding(find_in_page::SelectionAction::kClear);
    }
    return;
  }
  if (*name == "getPageDisplayDiagnostics") {
    base::DictValue event;
    event.Set("event", "pageDisplayDiagnostics");
    event.Set("requestId", command.FindInt("requestId").value_or(0));
    auto* target = FindTabById(tabs, command.FindString("tabId"));
    auto* frame = target ? target->GetPrimaryMainFrame() : nullptr;
    if (!target || target != active || !frame || !frame->IsRenderFrameLive()) {
      event.Set("diagnosticStatus", "unavailable");
      DispatchRuntimeEvent(widget, std::move(event));
      return;
    }
    base::DictValue metrics;
    metrics.Set("capturedAtMs", static_cast<double>(
        base::Time::Now().InMillisecondsSinceUnixEpoch()));
    metrics.Set("zoomPercent", ShellZoomPercent(target));
    metrics.Set("pageFullscreen", IsPageFullscreen(browser));
    if (auto* view = target->GetRenderWidgetHostView()) {
      const gfx::Rect bounds = view->GetViewBounds();
      metrics.Set("viewXDip", bounds.x());
      metrics.Set("viewYDip", bounds.y());
      metrics.Set("viewWidthDip", bounds.width());
      metrics.Set("viewHeightDip", bounds.height());
    }
    // Fixed read-only geometry probe: no URL, text, attributes, arbitrary
    // selectors, or caller-provided script. The isolated world prevents page
    // scripts from replacing the JavaScript globals used by the probe.
    constexpr char16_t kDisplayProbe[] = uR"JS((() => {
      const root = document.documentElement;
      const viewport = window.visualViewport;
      const full = document.fullscreenElement;
      const rect = full ? full.getBoundingClientRect() : null;
      const video = full && full.tagName === 'VIDEO' ? full :
          (full || document).querySelector('video');
      const videoRect = video ? video.getBoundingClientRect() : null;
      return {
        innerWidthCss: window.innerWidth, innerHeightCss: window.innerHeight,
        outerWidthCss: window.outerWidth, outerHeightCss: window.outerHeight,
        devicePixelRatio: window.devicePixelRatio,
        screenWidthCss: screen.width, screenHeightCss: screen.height,
        rootClientWidthCss: root ? root.clientWidth : 0,
        rootClientHeightCss: root ? root.clientHeight : 0,
        rootScrollWidthCss: root ? root.scrollWidth : 0,
        rootScrollHeightCss: root ? root.scrollHeight : 0,
        visualViewportAvailable: !!viewport,
        visualWidthCss: viewport ? viewport.width : 0,
        visualHeightCss: viewport ? viewport.height : 0,
        visualScale: viewport ? viewport.scale : 0,
        visualOffsetLeftCss: viewport ? viewport.offsetLeft : 0,
        visualOffsetTopCss: viewport ? viewport.offsetTop : 0,
        videoPresent: !!video,
        videoXCss: videoRect ? videoRect.x : 0, videoYCss: videoRect ? videoRect.y : 0,
        videoWidthCss: videoRect ? videoRect.width : 0,
        videoHeightCss: videoRect ? videoRect.height : 0,
        videoIntrinsicWidth: video ? video.videoWidth : 0,
        videoIntrinsicHeight: video ? video.videoHeight : 0,
        domFullscreen: !!full,
        fullscreenXCss: rect ? rect.x : 0, fullscreenYCss: rect ? rect.y : 0,
        fullscreenWidthCss: rect ? rect.width : 0,
        fullscreenHeightCss: rect ? rect.height : 0,
        viewportMetaPresent: !!document.querySelector('meta[name="viewport" i]')
      };
    })())JS";
    frame->ExecuteJavaScriptInIsolatedWorld(
        kDisplayProbe,
        base::BindOnce(
            [](gfx::AcceleratedWidget widget,
               content::WeakDocumentPtr document,
               base::DictValue event, base::DictValue metrics,
               base::Value result) {
              auto* browser = FindBrowserForWidget(widget);
              auto* frame = document.AsRenderFrameHostIfValid();
              auto* active = browser ? browser->GetTabStripModel()
                                           ->GetActiveWebContents() : nullptr;
              if (!frame || !active || active->GetPrimaryMainFrame() != frame) {
                event.Set("diagnosticStatus", "stale-document");
              } else if (!result.is_dict()) {
                event.Set("diagnosticStatus", "renderer-unavailable");
              } else {
                // Renderer output is untrusted. Only finite numeric geometry
                // and the named flags may cross the export boundary.
                constexpr const char* kNumbers[] = {
                    "innerWidthCss", "innerHeightCss", "outerWidthCss", "outerHeightCss",
                    "devicePixelRatio", "screenWidthCss", "screenHeightCss",
                    "rootClientWidthCss", "rootClientHeightCss", "rootScrollWidthCss",
                    "rootScrollHeightCss", "visualWidthCss", "visualHeightCss",
                    "visualScale", "visualOffsetLeftCss", "visualOffsetTopCss",
                    "fullscreenXCss", "fullscreenYCss", "fullscreenWidthCss", "fullscreenHeightCss",
                    "videoXCss", "videoYCss", "videoWidthCss", "videoHeightCss",
                    "videoIntrinsicWidth", "videoIntrinsicHeight"};
                for (const char* key : kNumbers) {
                  auto value = result.GetDict().FindDouble(key);
                  if (value && std::isfinite(*value)) {
                    metrics.Set(key, *value);
                  }
                }
                for (const char* key : {"visualViewportAvailable", "domFullscreen",
                                        "viewportMetaPresent", "videoPresent"}) {
                  if (auto value = result.GetDict().FindBool(key)) {
                    metrics.Set(key, *value);
                  }
                }
                event.Set("diagnosticStatus", "ok");
                event.Set("displayMetrics", std::move(metrics));
              }
              DispatchRuntimeEvent(widget, std::move(event));
            },
            widget, frame->GetWeakDocumentPtr(), std::move(event), std::move(metrics)),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
    return;
  }
  if (*name == "getPageText" && active) {
    // The shell's summarizer reads the page's text. An isolated world keeps
    // the page's own scripts from seeing, or tampering with, the read.
    const int request_id = command.FindInt("requestId").value_or(0);
    active->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
        u"(document.body && document.body.innerText || '').slice(0, 20000)",
        base::BindOnce(
            [](gfx::AcceleratedWidget widget, int request_id,
               base::Value result) {
              base::DictValue event;
              event.Set("event", "pageText");
              event.Set("requestId", request_id);
              event.Set("text", result.is_string() ? result.GetString()
                                                   : std::string());
              DispatchRuntimeEvent(widget, std::move(event));
            },
            widget, request_id),
        ISOLATED_WORLD_ID_CHROME_INTERNAL);
    return;
  }
  if (*name == "setBrowserControls") {
    const int top = std::max(0, command.FindInt("top").value_or(0));
    const int min_top =
        std::clamp(command.FindInt("minTop").value_or(0), 0, top);
    const int bottom = std::max(0, command.FindInt("bottom").value_or(0));
    int bottom_inset = 0;
    {
      RuntimeBridgeState& state = GetState();
      base::AutoLock lock(state.lock);
      auto& controls = state.browser_controls[widget];
      controls.top_height = top;
      controls.top_min_height = min_top;
      controls.bottom_height = bottom;
      controls.last_shown_ratio = -1.0f;
      state.controls_shown_for[widget] = reinterpret_cast<uintptr_t>(
          active ? active->GetRenderWidgetHostView() : nullptr);
      bottom_inset = state.viewport_bottom_inset[widget];
    }
    LOG(WARNING) << "OHOS browser controls: top=" << top << " min=" << min_top
                 << " bottom=" << bottom;
    ApplyViewportInsets(active, bottom_inset);
    if (top == 0) {
      // No controls any more: put the page back at the top of the window.
      ApplyTopControlsOffset(active, 0.0f);
    }
    ShowBrowserControls(active);
    return;
  }
  if (*name == "setBrowserControlsState" && active) {
    const std::string* value = command.FindString("state");
    cc::BrowserControlsState current = cc::BrowserControlsState::kBoth;
    if (value && *value == "shown") {
      current = cc::BrowserControlsState::kShown;
    } else if (value && *value == "hidden") {
      current = cc::BrowserControlsState::kHidden;
    }
    active->UpdateBrowserControlsState(
        cc::BrowserControlsState::kBoth, current,
        command.FindBool("animate").value_or(true), std::nullopt);
    return;
  }
  if (*name == "setViewportInsets") {
    const int bottom = std::max(0, command.FindInt("bottom").value_or(0));
    {
      RuntimeBridgeState& state = GetState();
      base::AutoLock lock(state.lock);
      state.viewport_bottom_inset[widget] = bottom;
    }
    ApplyViewportInsets(active, bottom);
    // Diagnostic, once per keyboard show or hide: whether the inset reached
    // the page's view, and what the page was left to lay out in.
    content::RenderWidgetHostView* inset_view =
        active ? active->GetRenderWidgetHostView() : nullptr;
    LOG(WARNING) << "OHOS viewport inset: bottom=" << bottom
                 << " view=" << inset_view << " visible="
                 << (inset_view ? inset_view->GetVisibleViewportSize().ToString()
                                : std::string("-"));
    return;
  }
  if (*name == "recoverInput") {
    ui::OhosEventSource::ResetPointerCaptures(widget);
    if (browser->GetWindow()) {
      browser->GetWindow()->ShowInactive();
      browser->GetWindow()->Activate();
    }
    const std::string* requested_target_value =
        command.FindString("focusedTarget");
    const std::string requested_target =
        requested_target_value ? *requested_target_value : "webContents";
    BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
        browser);
    SidePanelUI* side_panel_ui = SidePanelUI::From(browser);
    const bool focus_side_panel = requested_target == "sidePanel" &&
                                  browser_view && browser_view->side_panel() &&
                                  side_panel_ui &&
                                  side_panel_ui->IsSidePanelShowing();
    // recoverInput is the app side getting its component's focus back, not
    // someone asking for the page. Ctrl+T puts the cursor in the address bar
    // and the new tab's activation brings this here some 80ms later; taking
    // the focus into the page then left a new tab nobody could type into.
    // A focus already on Chromium's own UI stays where it is.
    const bool keep_browser_ui_focus =
        !focus_side_panel && FocusIsOnBrowserUi(browser_view);
    if (focus_side_panel) {
      browser_view->side_panel()->RequestFocus();
    } else if (active && !keep_browser_ui_focus) {
      active->Focus();
    }
    if (browser_view) {
      browser_view->InvalidateLayout();
      browser_view->SchedulePaint();
    }
    base::DictValue event;
    event.Set("event", "inputRecovered");
    event.Set("activationEpoch",
              command.FindInt("activationEpoch").value_or(0));
    event.Set("focusedTarget", focus_side_panel ? "sidePanel" : "webContents");
    const std::string* side_panel_entry_id =
        command.FindString("sidePanelEntryId");
    event.Set("sidePanelEntryId",
              side_panel_entry_id ? *side_panel_entry_id : "");
    DispatchRuntimeEvent(widget, std::move(event));
  } else if (*name == "back" && active && active->GetController().CanGoBack()) {
    active->GetController().GoBack();
  } else if (*name == "forward" && active &&
             active->GetController().CanGoForward()) {
    active->GetController().GoForward();
  } else if (*name == "openDevTools") {
    // Never fall back to the active tab: the confirmation names one target.
    content::WebContents* target = FindTabById(tabs, command.FindString("id"));
    const std::string* url = command.FindString("url");
    if (target && target == active && url &&
        target->GetVisibleURL().spec() == *url) {
      // One phone session at a time. A previous target must not leave an
      // unreachable frontend and agent running behind the new floating button.
      if (IsAuraShellMobilePhoneUi()) {
        std::vector<views::Widget*> previous;
        GlobalBrowserCollection::GetInstance()->ForEach(
            [&](BrowserWindowInterface* candidate) {
              DevToolsWindow* tools = DevToolsForBrowser(candidate);
              if (tools && tools->GetInspectedWebContents() != target &&
                  FindBrowserForWebContents(tools->GetInspectedWebContents()) == browser) {
                BrowserView* view = BrowserView::GetBrowserViewForBrowser(candidate);
                if (view && view->GetWidget()) { previous.push_back(view->GetWidget()); }
              }
              return true;
            });
        for (views::Widget* previous_widget : previous) { previous_widget->Close(); }
      }
      DevToolsWindow::OpenDevToolsWindow(
          target, DevToolsOpenedByAction::kMainMenuOrMainShortcut);
    }
  } else if (*name == "reload" && active) {
    // Diagnostic (1.0.219): shell-driven reloads must be tellable from
    // engine-initiated ones when a page "goes back on its own".
    LOG(WARNING) << "OHOS cmd: reload url="
                 << active->GetVisibleURL().spec();
    // A reload that arrives while the tab is already navigating somewhere new
    // cancels that navigation: the shell's state-driven reload is a beat late
    // (~40 ms after the tap on our logs), and the reader watches an extension
    // page bounce straight back to the new tab -- the "needs two taps" report.
    // Reload means reload what is on screen; a tab with a different
    // destination pending is not that.
    content::NavigationEntry* pending = active->GetController().GetPendingEntry();
    if (pending && pending->GetURL() != active->GetLastCommittedURL()) {
      LOG(WARNING) << "OHOS cmd: reload ignored, navigation in flight to "
                   << pending->GetURL().spec();
    } else {
      active->GetController().Reload(content::ReloadType::NORMAL,
                                     /*check_for_repost=*/false);
    }
  } else if (*name == "stop" && active) {
    active->Stop();
  } else if (*name == "home") {
    // An internal page must not start out with a site's desktop agent. The
    // request carries whatever override is in effect when it is created, and
    // TabStateWatcher only gets to clear it in DidStartNavigation -- by then
    // the User-Agent header is already decided, so the new tab page loaded as
    // a desktop page and handed off to the default search engine instead of
    // drawing. Clear it here, before the navigation exists.
    if (active) {
      SetAuraShellUserAgentPinned(active, false);
      active->SetUserAgentOverride(blink::UserAgentOverride(),
                                   /*override_in_new_tabs=*/false);
      if (content::NavigationEntry* entry =
              active->GetController().GetLastCommittedEntry()) {
        entry->SetIsOverridingUserAgent(false);
      }
    }
    LOG(WARNING) << "OHOS home: cleared override before newtab";
    NavigateOnUiThread(widget, GURL("chrome://newtab/"),
                       ui::PAGE_TRANSITION_TYPED, 0);
  } else if (*name == "pwaHome") {
    const std::string* url = command.FindString("url");
    if (url && GURL(*url).is_valid()) {
      NavigateOnUiThread(widget, GURL(*url), ui::PAGE_TRANSITION_TYPED, 0);
    }
  } else if (*name == "navigate") {
    const std::string* url = command.FindString("url");
    if (url && GURL(*url).is_valid()) {
      const GURL target(*url);
      // Internal pages (chrome://, chrome-extension://, file://) are laid out
      // and scripted for the device, never for a site's desktop agent. Clear
      // it here, before the navigation exists: clearing it once the
      // navigation is running makes NavigationController reload the page the
      // tab is still on, which cancels the navigation in flight
      // (ERR_ABORTED). That is why the first tap on an extension tile did
      // nothing and the second one worked -- by then the override was
      // already gone.
      if (!target.SchemeIsHTTPOrHTTPS() && active) {
        SetAuraShellUserAgentPinned(active, false);
        active->SetUserAgentOverride(blink::UserAgentOverride(),
                                     /*override_in_new_tabs=*/false);
        if (content::NavigationEntry* entry =
                active->GetController().GetLastCommittedEntry()) {
          entry->SetIsOverridingUserAgent(false);
        }
        LOG(WARNING) << "OHOS navigate: cleared override for internal page";
      }
      // Before the navigation, not after a later snapshot: this is the one
      // place that knows a navigation is about to start, and a watcher
      // attached afterwards has already missed the only event it wanted.
      chrome::ohos::WatchChromeWebStoreUserAgent(active);
      WatchTabState(active);
      // The shell sends this only when its address bar is submitted, so it
      // says so. Debug URLs such as chrome://gpu-lose-context/ act only on a
      // navigation from the address bar (HandleDebugURL), and so does the
      // rest of Chromium that asks how a URL was entered.
      NavigateOnUiThread(
          widget, target,
          ui::PageTransitionFromInt(ui::PAGE_TRANSITION_TYPED |
                                    ui::PAGE_TRANSITION_FROM_ADDRESS_BAR),
          0);
    }
  } else if (*name == "newIncognitoWindow") {
    // A Browser is bound to one Profile, so incognito tabs cannot join this
    // window's tab strip -- desktop Chrome opens a second window for them and
    // so does this. The off-the-record profile is derived from the one already
    // open, and Chromium clears it when the last window using it closes.
    //
    // Not everywhere, though. A second profile needs a second renderer
    // process, and a device that denies native child processes leaves Chromium
    // in --single-process, where RenderProcessHostImpl asserts outright that
    // "Single-process mode does not support multiple browser contexts." Asking
    // anyway is a guaranteed crash, so refuse here and say so in the state the
    // shell already reads (incognitoSupported), which lets it disable the menu
    // item rather than offer a button that kills the browser.
    if (content::RenderProcessHost::run_renderer_in_process()) {
      LOG(WARNING) << "OHOS Aura shell refused newIncognitoWindow: this device "
                      "runs single-process, which cannot hold a second profile";
      return;
    }
    Profile* profile = browser->GetProfile();
    if (profile) {
      Profile* otr = profile->GetOffTheRecordProfile(
          Profile::OTRProfileID::PrimaryID(), /*create_if_needed=*/true);
      if (otr) {
        BrowserWindowCreateParams create_params(otr, /*from_user_gesture=*/true);
        if (BrowserWindowInterface* incognito =
                CreateBrowserWindow(std::move(create_params))) {
          incognito->OpenGURL(GURL("chrome://newtab/"),
                              WindowOpenDisposition::kNewForegroundTab);

        }
      }
    }
  } else if (*name == "newTab") {
    const std::string* url_string = command.FindString("url");
    GURL url = url_string && !url_string->empty() ? GURL(*url_string)
                                                  : GURL("chrome://newtab/");
    if (!url.is_valid()) {
      url = GURL("chrome://newtab/");
    }
    const bool background = command.FindBool("background").value_or(false);
    const std::optional<tab_groups::TabGroupId> group =
        FindGroupById(tabs, command.FindString("groupId"));
    const WindowOpenDisposition disposition =
        background ? WindowOpenDisposition::kNewBackgroundTab
                   : WindowOpenDisposition::kNewForegroundTab;
    if (group) {
      // Into the named group, at its end. PAGE_TRANSITION_LINK rather than
      // TYPED: this came from a link in a page, and the transition is what
      // history and the back button read afterwards.
      NavigateParams params(browser, url, ui::PAGE_TRANSITION_LINK);
      params.disposition = disposition;
      params.group = group;
      params.source_contents = active;
      // The end of the group, not beside the tab that asked. Left to itself
      // TabStripModel puts a new tab next to its opener, which is right for a
      // strip and wrong for a row of favicons the reader reads left to right:
      // pages should arrive at the end in the order they were opened.
      if (TabGroup* model = tabs->group_model()->GetTabGroup(*group)) {
        const gfx::Range range = model->ListTabs();
        if (!range.is_empty()) {
          params.tabstrip_index = static_cast<int>(range.end());
        }
      }
      Navigate(&params);
      content::WebContents* opened = params.navigated_or_inserted_contents;
      chrome::ohos::RecordPageOpener(opened, active);
      chrome::ohos::AnnouncePageOpenedInGroup(opened);
    } else {
      content::OpenURLParams params(url, content::Referrer(), disposition,
                                    ui::PAGE_TRANSITION_TYPED,
                                    /*is_renderer_initiated=*/false);
      content::WebContents* opened = browser->OpenURL(params, {});
      if (command.Find("scrollRatio")) {
        chrome::ohos::RestorePagePosition(opened, url, command);
      }
    }
  } else if (*name == "pageDragFinished") {
    // The drag the page started has ended. Whatever it landed on -- another
    // app, another window of ours, nothing -- the answer comes back the same
    // way, and StartDrag stops waiting.
    chrome::ohos::FinishPageDragOut(widget, command.FindString("operation"));
  } else if (*name == "dragEvent") {
    // The system is dragging something over the page, or has just dropped it.
    const std::string operation =
        chrome::ohos::HandleShellDragEvent(widget, command);
    const std::string* stage = command.FindString("stage");
    if (stage && *stage == "drop" && operation == "none") {
      // The page would not take it -- no drop target under the finger, or a
      // page that never called preventDefault. Hand it back so the shell can
      // do whatever dropping on a browser means for it: open the link, search
      // the text, show the file in a tab.
      base::DictValue event;
      event.Set("event", "dropNotHandled");
      if (const base::ListValue* urls = command.FindList("urls")) {
        event.Set("urls", urls->Clone());
      }
      if (const std::string* text = command.FindString("text")) {
        event.Set("text", *text);
      }
      if (const base::ListValue* files = command.FindList("files")) {
        event.Set("files", files->Clone());
      }
      DispatchRuntimeEvent(widget, std::move(event));
    }
  } else if (*name == "handleBack") {
    // The system's back gesture, offered to the page before the tab acts on
    // it. A page with a <dialog> open, in fullscreen, or with a CloseWatcher
    // of its own expects back to close that first -- which is what it does
    // in every other browser -- and the shell cannot know that from outside.
    //
    // Before the page: a bubble or dialog of the browser's own, which on a
    // phone nothing else can close.
    //
    // Before either: the page's fullscreen. With the shell's bars hidden and
    // no Escape key, back is the way out of it, as it is on Android.
    base::DictValue event;
    event.Set("event", "backHandled");
    event.Set("requestId", command.FindInt("requestId").value_or(0));
    FullscreenController* fullscreen = GetFullscreenController(browser);
    const bool left_fullscreen =
        active && fullscreen && fullscreen->IsTabFullscreen();
    if (left_fullscreen) {
      fullscreen->ExitFullscreenModeForTab(active);
    }
    const bool fullscreen_only =
        command.FindBool("fullscreenOnly").value_or(false);
    const bool consumed = left_fullscreen || fullscreen_only;
    const bool closed_dialog = !consumed && CloseTopBrowserDialog(browser);
    const bool page_handled =
        !consumed && !closed_dialog && active &&
        active->SignalCloseWatcherIfActive();
    event.Set("handled", consumed || closed_dialog || page_handled);
    if (left_fullscreen) {
      event.Set("by", "fullscreen");
    } else if (closed_dialog || page_handled) {
      event.Set("by", closed_dialog ? "browserDialog" : "page");
    }
    DispatchRuntimeEvent(widget, std::move(event));
  } else if (*name == "insertText" && active) {
    if (command.Find("requestId")) {
      const auto request_id = command.FindInt("requestId");
      if (!request_id || !PrepareShellContextMenuPaste(*request_id, active)) {
        return;
      }
    }
    // The shell read the system pasteboard for us. Chromium cannot: reading
    // it needs READ_PASTEBOARD, a restricted permission this app does not
    // declare, so ui::Clipboard only ever serves back what the browser itself
    // copied. A paste control in the shell is the way the platform intends an
    // app to get at it without that permission, and this puts what it read
    // into whatever the reader has focused.
    const std::string* text = command.FindString("text");
    if (text && !text->empty()) {
      // Put it in the browser's own clipboard and then paste, rather than
      // inject it: paste is the editing path, so the page sees the input
      // events it expects, undo works, and a contenteditable behaves the
      // same as an <input>. Writing the clipboard on the way through is not
      // a side effect to apologise for -- the reader just pasted, and the
      // browser's idea of the clipboard should agree with the system's.
      {
        ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
        writer.WriteText(base::UTF8ToUTF16(*text));
      }
      active->Paste();
    }
  } else if (*name == "groupTabs") {
    GroupTabsById(tabs, command);
  } else if (*name == "getPageContinuation") {
    chrome::ohos::ReadPageContinuation(
        active, command.FindInt("requestId").value_or(0));
  } else if (*name == "activateTabById") {
    if (content::WebContents* target =
            FindTabById(tabs, command.FindString("id"))) {
      if (const std::optional<int> index =
              tabs->GetIndexOfWebContents(target)) {
        tabs->ActivateTabAt(*index);
      }
    }
  } else if (*name == "closeTabById") {
    CloseTabById(widget, tabs, command);
  } else if (*name == "activateTab") {
    if (const std::optional<int> index = ReadTabIndex(tabs, command)) {
      tabs->ActivateTabAt(*index);
    }
  } else if (*name == "closeTab") {
    // A delayed tap can name a tab that another action already closed.
    if (const std::string* id = command.FindString("id"); id && !id->empty()) {
      CloseTabById(widget, tabs, command);
      return;
    }
    const int index =
        ReadTabIndex(tabs, command).value_or(tabs->active_index());
    if (tabs->ContainsIndex(index) && tabs->count() > 1) {
      tabs->CloseWebContentsAt(index, kCloseAndRemember);
    } else if (active) {
      NavigateOnUiThread(widget, GURL("chrome://newtab/"),
                       ui::PAGE_TRANSITION_TYPED, 0);
    }
  } else if (*name == "moveTabToNewWindow") {
    // A tab dragged off the strip. Chromium's own command does the work --
    // detaching the tab, opening a window for it, keeping the session id --
    // and the shell hears about the window the same way it hears about an
    // incognito one: an auxiliary window event with windowRole "browser" and
    // an aura_win_<widget> surface to draw it in.
    //
    // Same profile as the window it left, so this works on a phone too: the
    // assertion single-process trips over is about holding two profiles, not
    // two windows.
    const std::optional<int> index = ReadTabIndex(tabs, command);
    if (index && tabs->count() > 1 &&
        chrome::CanMoveTabsToNewWindow(browser, {*index})) {
      chrome::MoveTabsToNewWindow(browser, {*index});
    }
  } else if (*name == "moveTab") {
    // to_position is where the tab ends up, which is what a finished drag
    // knows; TabStripModel takes the same meaning.
    const std::optional<int> from = ReadTabIndex(tabs, command);
    const std::optional<int> to = command.FindInt("toIndex");
    if (from && to) {
      tabs->MoveWebContentsAt(*from, std::clamp(*to, 0, tabs->count() - 1),
                              /*select_after_move=*/false);
    }
  } else if (*name == "setRequestDesktopSite" && active) {
    SetRequestDesktopSite(active, command.FindBool("enabled").value_or(false));
  } else if (*name == "setDesktopSites") {
    SetDesktopSites(command.FindString("sites"),
                    command.FindBool("allSites").value_or(false),
                    command.FindString("mobileSites"));
  } else if (*name == "setTabMuted") {
    content::WebContents* target = FindTabById(tabs, command.FindString("id"));
    if (!target) {
      target = active;
    }
    if (target) {
      target->SetAudioMuted(command.FindBool("muted").value_or(false));
    }
  } else if (*name == "setZoom" && active) {
    if (zoom::ZoomController* controller =
            zoom::ZoomController::FromWebContents(active)) {
      const std::optional<double> percent = command.FindDouble("percent");
      if (percent) {
        // Clamped rather than refused: the shell's + and - walk a list of
        // steps and the ends of that list are not this code's business.
        controller->SetZoomLevel(blink::ZoomFactorToZoomLevel(
            std::clamp(*percent, 25.0, 500.0) / 100.0));
      } else {
        // No percent means "back to normal", which is what Ctrl+0 does.
        controller->SetZoomLevel(blink::ZoomFactorToZoomLevel(1.0));
      }
    }
  } else if (*name == "closeExtensionPopup") {
    CloseExtensionPopupForShell();
  } else if (*name == "getExtensionActions") {
    SendExtensionActions(widget, browser, command);
  } else if (*name == "runExtensionAction") {
    RunExtensionAction(browser, command);
  } else if (*name == "installExtensionFromFile") {
    InstallExtensionFromFile(widget, browser, command);
  } else if (chrome::ohos::HandleShellExtensionCommand(*name, widget, browser,
                                                       command)) {
    // setExtensionEnabled, uninstallExtension, getExtensionDetails,
    // setExtensionSiteAccess, openExtensionOptions.
  } else if (*name == "setExtensionPinned") {
    SetExtensionPinned(browser, command);
  } else if (*name == "getTabThumbnails") {
    SendTabThumbnails(widget, tabs, command);
  } else if (*name == "toggleReaderMode" && active) {
    ToggleReaderMode(active);
  } else if (*name == "getRecentlyClosed") {
    SendRecentlyClosed(widget, browser, command);
  } else if (*name == "restoreRecentlyClosed") {
    RestoreRecentlyClosed(browser, command);
  } else if (*name == "restoreLastSession") {
    AnswerLastSession(widget, browser, command);
  } else if (*name == "print" && active) {
    RequestAuraShellSystemPrint(active);
  } else if (*name == "share" && active) {
    RequestAuraShellSystemShare(active);
  } else if (*name == "pwaMenu") {
    BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
        browser);
    const bool is_pwa_window =
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP_POPUP;
    if (!is_pwa_window || !browser_view) {
      LOG(ERROR) << "OHOS Aura shell rejected PWA menu outside app window";
      return;
    }
    const std::string* presentation = command.FindString("presentation");
    if (presentation && *presentation == "sheet") {
      ShowPwaMenuSheet(widget, browser, browser_view);
    } else {
      ShowPwaMenuPopup(widget, browser, browser_view, command);
    }
  } else if (*name == "pwaClose" &&
             (browser->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
              browser->GetType() ==
                  BrowserWindowInterface::Type::TYPE_APP_POPUP)) {
    ClosePwaMenuSessionsForWidget(widget);
    browser->GetWindow()->Close();
  }
}

void ReloadAllTabsAfterThemeFontChange() {
  // Diagnostic (1.0.219): if the new tab page ever reloads on its own, this
  // line tells whether the font-change path was the hand on the trigger.
  LOG(WARNING) << "OHOS font change: reload all tabs";
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  if (!browsers) {
    return;
  }
  browsers->ForEach([](BrowserWindowInterface* browser) {
    TabStripModel* tabs = browser->GetTabStripModel();
    if (tabs) {
      for (int index = 0; index < tabs->count(); ++index) {
        content::WebContents* contents = tabs->GetWebContentsAt(index);
        // A tab with no page in it gets the new font when it loads; see
        // ApplyUserAgentToWebContents().
        if (contents && !contents->GetController().NeedsReload()) {
          // Same rule as the reload command: never cancel a navigation that
          // is already on its way somewhere else. The page reloads with the
          // new font on its own next load.
          content::NavigationEntry* pending =
              contents->GetController().GetPendingEntry();
          if (pending && pending->GetURL() != contents->GetLastCommittedURL()) {
            LOG(WARNING) << "OHOS font change: skipped reload, navigation in "
                            "flight to "
                         << pending->GetURL().spec();
          } else {
            contents->GetController().Reload(content::ReloadType::NORMAL,
                                             /*check_for_repost=*/false);
          }
        }
      }
    }
    if (BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(
            browser)) {
      browser_view->InvalidateLayout();
      browser_view->SchedulePaint();
    }
    return true;
  });
}

void ReloadThemeFontsOnUiThread(std::string font_id) {
  ScopedBrowserStateUpdate update_state;
  const bool font_manager_reloaded = skia::ReloadOhosFontManager(font_id);
  ui::ResourceBundle::GetSharedInstance().ReloadFonts();

  const bool single_process = base::CommandLine::ForCurrentProcess()->HasSwitch(
      switches::kSingleProcess);
  bool renderer_cache_refresh_posted = false;
  if (single_process) {
    renderer_cache_refresh_posted =
        content::ReloadOhosThemeFontsForInProcessRenderer();
  } else {
    std::set<content::RenderProcessHost*> renderer_processes;
    if (GlobalBrowserCollection* browsers =
            GlobalBrowserCollection::GetInstance()) {
      browsers->ForEach([&renderer_processes](BrowserWindowInterface* browser) {
        TabStripModel* tabs = browser->GetTabStripModel();
        if (!tabs) {
          return true;
        }
        for (int index = 0; index < tabs->count(); ++index) {
          content::WebContents* contents = tabs->GetWebContentsAt(index);
          if (contents && contents->GetPrimaryMainFrame()) {
            renderer_processes.insert(
                contents->GetPrimaryMainFrame()->GetProcess());
          }
        }
        return true;
      });
    }
    for (content::RenderProcessHost* process : renderer_processes) {
      if (process && !process->ShutdownRequested()) {
        process->Shutdown(/*exit_code=*/0);
      }
    }
  }

  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(&ReloadAllTabsAfterThemeFontChange),
      kThemeFontRendererRestartDelay);
  LOG(INFO) << "OHOS theme font refreshed fontId=" << font_id
            << " managerReloaded=" << font_manager_reloaded
            << " singleProcess=" << single_process
            << " rendererRefreshPosted=" << renderer_cache_refresh_posted;
}

}  // namespace

// Called from the page-position watcher after every document load: the CSS
// lives in the document, so a new document needs it injected again. Reading
// the value from the shared state keeps this independent of the shell's
// command timing (a navigation can happen before the next inset resend).
content::WebContents* GetAuraShellAccessibilityContents(
    gfx::AcceleratedWidget widget) {
  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
  return tabs ? tabs->GetActiveWebContents() : nullptr;
}

// The top bar and, on a phone, the dock, as one set of top controls.
//
// Blink gives the page the room top controls leave as they hide -- the
// visual viewport grows by it -- but by design not the room bottom controls
// leave: that only reaches the scroll bounds (VisualViewport::VisibleRect
// and MaximumScrollOffsetAtScale). Android gets around it by resizing the
// renderer once the controls settle, which Aura has no step for. With the
// dock as bottom controls, a phone's page grew by the top bar's 56vp and
// not the dock's 40vp, and scrolled to the end stopped a dock's height above
// the gesture bar. Counted into the top controls, the renderer grows the
// page by both; the page offset and the ratio the shell sees are worked out
// for the top bar alone, below.
int GetAuraShellTopControlsHeight(gfx::NativeWindow window) {
  const gfx::AcceleratedWidget widget =
      window && window->GetHost() ? window->GetHost()->GetAcceleratedWidget()
                                  : gfx::kNullAcceleratedWidget;
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  const auto controls = state.GetControlsLocked(widget);
  return DipToPixels(controls.top_height +
                     (controls.top_height > 0 ? controls.bottom_height : 0));
}

int GetAuraShellTopControlsMinHeight(gfx::NativeWindow window) {
  const gfx::AcceleratedWidget widget =
      window && window->GetHost() ? window->GetHost()->GetAcceleratedWidget()
                                  : gfx::kNullAcceleratedWidget;
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return DipToPixels(state.GetControlsLocked(widget).top_min_height);
}

namespace {

// Chrome on Android moves the page itself: the browser draws the tab's content
// layer lower by the part of the controls that is showing (the content offset
// its scene layers apply). Aura has no such step, so the renderer shrinks the
// viewport for the controls while the page still starts at the top of the
// window, under the shell's bar. Translate the view's window by the same
// amount so the page begins right below the visible part of the bar and
// follows it as it slides. Chromium is given the height in physical pixels
// while a window's transform is in its DIPs, so divide by the window's scale.
//
// `ratio` is the shell's: how much of its top bar alone is showing.
void ApplyTopControlsOffset(content::WebContents* contents, float ratio) {
  content::RenderWidgetHostView* view =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  aura::Window* window = view ? view->GetNativeView() : nullptr;
  if (!window) {
    return;
  }
  BrowserWindowInterface* browser = FindBrowserForWebContents(contents);
  const gfx::AcceleratedWidget widget =
      browser ? GetBrowserWidget(browser)
              : (window->GetHost() ? window->GetHost()->GetAcceleratedWidget()
                                   : gfx::kNullAcceleratedWidget);
  int top_dip = 0;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    top_dip = state.GetControlsLocked(widget).top_height;
  }
  if (IsWebAppBrowser(browser)) {
    top_dip = 0;
  }
  const int height = DipToPixels(top_dip);
  const float scale = window->layer()->device_scale_factor();
  const float offset = height > 0 && scale > 0.0f
                           ? height / scale * std::clamp(ratio, 0.0f, 1.0f)
                           : 0.0f;
  gfx::Transform transform;
  transform.Translate(0, offset);
  if (window->transform() != transform) {
    window->SetTransform(transform);
    VLOG(1) << "OHOS browser controls: page offset " << offset;
  }
}

}  // namespace

void SetAuraShellUserAgentPinned(content::WebContents* contents,
                                 bool pinned) {
  if (!contents) {
    return;
  }
  if (pinned) {
    PinnedUserAgent::CreateForWebContents(contents);
  } else {
    contents->RemoveUserData(PinnedUserAgent::UserDataKey());
  }
}

bool IsAuraShellUserAgentPinned(content::WebContents* contents) {
  return contents && PinnedUserAgent::FromWebContents(contents);
}

bool IsAuraShellRequestingDesktopSite(content::WebContents* contents) {
  if (!contents) {
    return false;
  }
  const content::NavigationEntry* entry =
      contents->GetController().GetVisibleEntry();
  if (!entry || !entry->GetIsOverridingUserAgent()) {
    return false;
  }
  // The device's mobile UA is also a WebContents override. window.open and
  // target=_blank inherit it and mark their navigation as overriding the UA;
  // that flag alone must not select desktop layout or check the shell menu.
  const blink::UserAgentOverride& ua = contents->GetUserAgentOverride();
  if (ua.ua_metadata_override) {
    return !ua.ua_metadata_override->mobile;
  }
  return !ua.ua_string_override.empty() &&
         ua.ua_string_override ==
             AuraShellDesktopSiteUserAgent().ua_string_override;
}

void InheritAuraShellUserAgent(content::WebContents* source,
                              content::WebContents* target) {
  if (!source || !target || source == target) {
    return;
  }
  const bool desktop = IsAuraShellRequestingDesktopSite(source);
  // Copy the page's mode before its child's first navigation. Normalize the
  // store's temporary compatibility UA to ordinary desktop mode, so its
  // site-specific platform spoof does not escape to unrelated sites.
  target->SetUserAgentOverride(
      desktop ? AuraShellDesktopSiteUserAgent()
              : BuildOhosUserAgentOverride(IsAuraShellMobilePhoneUi()),
      /*override_in_new_tabs=*/true);
  // State polling applies the device default to unpinned tabs. The inherited
  // desktop choice belongs to the child even if the parent changes or closes.
  SetAuraShellUserAgentPinned(target, desktop);
}

// The CPU this build runs on, as a Linux User-Agent and UA-CH name it.
#if defined(ARCH_CPU_ARM64)
constexpr char kDesktopSiteCpu[] = "aarch64";
constexpr char kDesktopSiteArchitecture[] = "arm";
#else
constexpr char kDesktopSiteCpu[] = "x86_64";
constexpr char kDesktopSiteArchitecture[] = "x86";
#endif

blink::UserAgentOverride AuraShellDesktopSiteUserAgent() {
  blink::UserAgentOverride desktop;
  desktop.ua_string_override =
      embedder_support::GetUserAgentForOhos(/*mobile=*/false);
  desktop.ua_metadata_override =
      embedder_support::GetUserAgentMetadataForOhos(/*mobile=*/false);
  // "Mozilla/5.0 (Tablet; OpenHarmony 7.0) ... Chrome/154.0.0.0 ..." is what
  // a tablet sends anyway, so asking for the desktop site there changed
  // nothing: sites kept serving their tablet pages.
  //
  // A phone sent that string too, but its client hints and navigator.platform
  // say Android for the whole process (--use-mobile-user-agent): a UA naming
  // OpenHarmony with hints naming Android reads as a spoofed browser, and
  // Cloudflare's check failed on every desktop site. It asks the way Chrome
  // on Android does instead (chrome/browser/android/content/content_utils.cc),
  // which Cloudflare knows: Linux in the string and in the hints.
  const std::string& ohos = desktop.ua_string_override;
  const size_t chrome = ohos.find("Chrome/");
  if (chrome == std::string::npos) {
    return desktop;  // --user-agent replaced the string; leave it be
  }
  const size_t chrome_end = ohos.find(' ', chrome);
  //
  // Both name the CPU the device has, as Chrome on an ARM Linux machine does:
  // "Linux aarch64" with a UA-CH architecture of arm. Claiming x86 beside an
  // ARM GPU that WebGL reports was one more contradiction, and the desktop
  // site still failed Turnstile on a phone with it.
  desktop.ua_string_override = base::StrCat(
      {"Mozilla/5.0 (X11; Linux ", kDesktopSiteCpu,
       ") AppleWebKit/537.36 (KHTML, like Gecko) ",
       std::string_view(ohos).substr(chrome, chrome_end == std::string::npos
                                                 ? std::string::npos
                                                 : chrome_end - chrome),
       " Safari/537.36"});
  blink::UserAgentMetadata& metadata = *desktop.ua_metadata_override;
  metadata.platform = "Linux";
  if (IsAuraShellMobilePhoneUi()) {
    // As Chrome on Android: no platform version and no model.
    metadata.platform_version = std::string();
    metadata.model = std::string();
  } else {
    int32_t major = 0;
    int32_t minor = 0;
    int32_t bugfix = 0;
    base::SysInfo::OperatingSystemVersionNumbers(&major, &minor, &bugfix);
    metadata.platform_version =
        base::StringPrintf("%d.%d.%d", major, minor, bugfix);
  }
  metadata.wow64 = false;
  metadata.architecture = kDesktopSiteArchitecture;
  metadata.bitness = "64";
  metadata.mobile = false;
  return desktop;
}

namespace {

void ReleaseStaleDesktopSiteOverrides(const std::set<std::string>& before,
                                      bool was_everywhere) {
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  if (!browsers) {
    return;
  }
  const std::string desktop_ua =
      AuraShellDesktopSiteUserAgent().ua_string_override;
  browsers->ForEach([&desktop_ua, &before,
                     was_everywhere](BrowserWindowInterface* browser) {
    TabStripModel* tabs = browser->GetTabStripModel();
    // Not an installed web app's window, for the same reason as
    // ApplyUserAgentToAllTabs: its session service rejects these overrides.
    if (!tabs ||
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP ||
        browser->GetType() == BrowserWindowInterface::Type::TYPE_APP_POPUP) {
      return true;
    }
    for (int index = 0; index < tabs->count(); ++index) {
      content::WebContents* contents = tabs->GetWebContentsAt(index);
      if (!contents) {
        continue;
      }
      // Pinned: only a tab whose agent was set on purpose is a candidate.
      const bool pinned = IsAuraShellUserAgentPinned(contents);
      const GURL& url = contents->GetLastCommittedURL();
      const std::string host = base::ToLowerASCII(url.host());
      // The store's own string, while the tab is on the store. Not this
      // list's to undo, and the store put it there. On the way out the store
      // puts the desktop agent back, so from then on the strings agree and
      // |was_listed| below is what decides.
      const bool ua_match =
          contents->GetUserAgentOverride().ua_string_override == desktop_ua;
      // Still covered by the list as it now stands.
      const bool hit = IsDesktopSiteHost(url);
      // This tab is a desktop site for some other reason unless the list used
      // to cover it: either the reader picked it from the menu -- a choice
      // this list was never told about, so it has no business taking it back
      // -- or the web store installed its own agent and put the desktop one
      // back on the way out.
      const bool was_listed = was_everywhere || before.count(host) > 0;
      LOG(WARNING) << "OHOS desktop sweep: host=" << host
                   << " pinned=" << pinned << " ua_match=" << ua_match
                   << " hit=" << hit << " was_listed=" << was_listed;
      // Internal pages never carry the list's agent: hit is false for them
      // by design, yet was_everywhere makes was_listed true, so a pinned
      // internal page reads as "the list used to cover it" and the release
      // fires -- unpinning, clearing, and reloading the new tab page on
      // every state sync. 2026-10-21 logs: that release reload is one leg
      // of the extension-tile bounce. The list never granted an internal
      // page, so it never gets to take one back either.
      if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
        continue;
      }
      if (!pinned || !ua_match || hit || !was_listed) {
        continue;
      }
      // Unpinned first, then the same steps the menu's own "desktop site"
      // toggle takes -- that path takes effect immediately, while a plain
      // reload did not: the page stayed as the desktop agent had rendered it.
      // No override at all rather than one naming the device, so nothing has
      // to be inferred about which UI this is.
      SetAuraShellUserAgentPinned(contents, false);
      contents->SetUserAgentOverride(blink::UserAgentOverride(),
                                     /*override_in_new_tabs=*/false);
      // LoadOriginalRequestURL, not Reload: a server that redirected us to
      // its mobile host gets another say, instead of replaying the redirect
      // the desktop agent produced.
      if (content::NavigationEntry* entry =
              contents->GetController().GetLastCommittedEntry()) {
        entry->SetIsOverridingUserAgent(false);
        // Diagnostic (1.0.219): names the release that turns into a reload.
        LOG(WARNING) << "OHOS desktop sweep: releasing host=" << host;
        contents->GetController().LoadOriginalRequestURL();
      }
    }
    return true;
  });
}

// Tabs whose controls are all the way hidden. A WebContents drops its mark
// when it goes away.
class BrowserControlsHidden
    : public content::WebContentsUserData<BrowserControlsHidden> {
 public:
  ~BrowserControlsHidden() override = default;

 private:
  friend class content::WebContentsUserData<BrowserControlsHidden>;
  explicit BrowserControlsHidden(content::WebContents* contents)
      : content::WebContentsUserData<BrowserControlsHidden>(*contents) {}
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(BrowserControlsHidden);

// The renderer was sized with the controls shown, and the compositor only
// shows more of the page as they hide: the layout viewport keeps their
// height off. A fixed element pinned to the bottom is moved down with them,
// but one sized to the viewport is not -- YouTube's comment sheet stopped
// the controls' height above the screen's bottom, with its autoplay bar
// pinned below and the page showing through between them. Android resizes
// the renderer once the controls have gone and again as soon as they come
// back; do the same, asking the view for new visual properties after this
// frame's metadata has been handled.
void FollowBrowserControlsHidden(content::WebContents* contents,
                                 bool hidden) {
  if (!contents ||
      (BrowserControlsHidden::FromWebContents(contents) != nullptr) ==
          hidden) {
    return;
  }
  if (hidden) {
    BrowserControlsHidden::CreateForWebContents(contents);
  } else {
    contents->RemoveUserData(BrowserControlsHidden::UserDataKey());
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<content::WebContents> contents) {
                       content::RenderWidgetHostView* view =
                           contents ? contents->GetRenderWidgetHostView()
                                    : nullptr;
                       if (view) {
                         view->GetRenderWidgetHost()
                             ->SynchronizeVisualProperties();
                       }
                     },
                     contents->GetWeakPtr()));
}

}  // namespace

bool AreAuraShellBrowserControlsHidden(content::WebContents* contents) {
  return contents && BrowserControlsHidden::FromWebContents(contents);
}

namespace {

gfx::Insets ModalDialogInsetsForWidget(gfx::AcceleratedWidget widget) {
  const bool web_app = IsWebAppBrowser(FindBrowserForWidget(widget));
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  int bottom = 0;
  if (auto inset = state.viewport_bottom_inset.find(widget);
      inset != state.viewport_bottom_inset.end()) {
    bottom = inset->second;
  }
  // The dock is not in the inset: it hides with the page, and is held
  // showing while a dialog is up (OnAuraShellWebContentsBlocked).
  const auto controls = state.GetControlsLocked(widget);
  if (!web_app) {
    bottom += controls.bottom_height;
  }
  return gfx::Insets::TLBR(web_app ? 0 : std::max(0, controls.top_height),
                           0, std::max(0, bottom), 0);
}

}  // namespace

gfx::Insets GetAuraShellModalDialogInsets(BrowserWindowInterface* browser) {
  return ModalDialogInsetsForWidget(GetBrowserWidget(browser));
}

gfx::Insets GetAuraShellModalDialogInsetsForWindow(gfx::NativeWindow window) {
  return ModalDialogInsetsForWidget(
      window && window->GetHost() ? window->GetHost()->GetAcceleratedWidget()
                                  : gfx::kNullAcceleratedWidget);
}

void OnAuraShellWebContentsBlocked(content::WebContents* contents,
                                   bool blocked) {
  BrowserWindowInterface* browser = FindBrowserForWebContents(contents);
  if (!contents || IsWebAppBrowser(browser)) {
    return;
  }
  const gfx::AcceleratedWidget widget = GetBrowserWidget(browser);
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (state.GetControlsLocked(widget).top_height <= 0) {
      return;
    }
  }
  // Shown and held while blocked; afterwards free to follow the page again,
  // starting from shown.
  contents->UpdateBrowserControlsState(
      blocked ? cc::BrowserControlsState::kShown
              : cc::BrowserControlsState::kBoth,
      cc::BrowserControlsState::kShown, /*animate=*/true, std::nullopt);
}

void OnAuraShellTopControlsShownRatio(content::WebContents* contents,
                                      float renderer_ratio) {
  BrowserWindowInterface* browser = FindBrowserForWebContents(contents);
  if (IsWebAppBrowser(browser)) {
    ApplyTopControlsOffset(contents, 0.0f);
    return;
  }
  const gfx::AcceleratedWidget widget = GetBrowserWidget(browser);
  // The renderer's ratio is of the top bar and the dock together (see
  // GetAuraShellTopControlsHeight()), from minTop over their sum up to 1.
  // The shell's is of its top bar alone, from minTop over the top bar up to
  // 1 -- what it was before the dock joined, so the shell's arithmetic, and
  // the dock following the same normalised position, are unchanged.
  float ratio = renderer_ratio;
  bool hidden = false;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const auto controls = state.GetControlsLocked(widget);
    const float top = controls.top_height;
    const float total = top + controls.bottom_height;
    // All the way down to the minimum, in the renderer's terms.
    hidden = top > 0 &&
             renderer_ratio <= controls.top_min_height / total + 0.001f;
    if (controls.bottom_height > 0 && top > 0) {
      const float min = controls.top_min_height;
      const float renderer_min = min / total;
      const float normalised =
          renderer_min < 1.0f
              ? (renderer_ratio - renderer_min) / (1.0f - renderer_min)
              : 1.0f;
      const float shell_min = min / top;
      ratio = shell_min + normalised * (1.0f - shell_min);
    }
  }
  // Right after a load the renderer reports its controls at the bottom for a
  // frame or two before the page's own offset lands. Following that drop
  // pulled the shell's top bar up and back on every load and refresh -- the
  // "address bar jumps" report. Drops only: a showing ratio still passes, so
  // a page that legitimately wants the bars back is not held off.
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const float last = state.GetControlsLocked(widget).last_shown_ratio;
    if (ratio < last &&
        base::TimeTicks::Now() < state.controls_ratio_hold_until) {
      LOG(WARNING) << "OHOS browser controls: dropped settling ratio " << ratio
                   << " (last " << last << ")";
      return;
    }
  }
  // Before the early return below: a new view after a navigation reports the
  // same ratio as the old one, and still has to be moved.
  ApplyTopControlsOffset(contents, ratio);
  FollowBrowserControlsHidden(contents, hidden);
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    auto it = state.browser_controls.find(widget);
    if (it == state.browser_controls.end() || it->second.top_height <= 0 ||
        ratio == it->second.last_shown_ratio) {
      return;
    }
    if (it->second.last_shown_ratio < 0.0f) {
      LOG(WARNING) << "OHOS browser controls: first shown ratio " << ratio;
    }
    it->second.last_shown_ratio = ratio;
  }
  if (!browser || browser->GetTabStripModel()->GetActiveWebContents() !=
                      contents) {
    return;
  }
  base::DictValue event;
  event.Set("event", "browserControlsRatio");
  event.Set("ratio", static_cast<double>(ratio));
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

void NotifyAuraShellBrowserStarted() {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kNoStartupWindow) &&
      !WindowlessKeepAlive()) {
    WindowlessKeepAlive() = std::make_unique<ScopedKeepAlive>(
        KeepAliveOrigin::BROWSER_PROCESS_OHOS,
        KeepAliveRestartOption::DISABLED);
  }
  ui::SetOhosSelectFileDialogRequestCallback(
      base::BindRepeating(&DispatchFilePickerRequest));
  content::SetOhosPopupMenuHandler(base::BindRepeating(&ShowShellSelectPopup));
  content::SetOhosContactsPickerHandler(
      base::BindRepeating(&ShowShellContactsPicker));
  {
    content::OhosSpeechRecognitionHandler speech;
    speech.start = base::BindRepeating(&StartShellSpeechRecognition);
    speech.stop = base::BindRepeating([](int session_id) {
      base::DictValue event;
      event.Set("event", "speechRecognitionStop");
      event.Set("requestId", session_id);
      DispatchRuntimeEvent(std::move(event));
    });
    speech.abort = base::BindRepeating([](int session_id) {
      base::DictValue event;
      event.Set("event", "speechRecognitionAbort");
      event.Set("requestId", session_id);
      DispatchRuntimeEvent(std::move(event));
    });
    content::SetOhosSpeechRecognitionHandler(std::move(speech));
  }
  ApplyPullToRefresh(IsAuraShellMobilePhoneUi());
  OhosWebPermissionWatcher::GetInstance().Start();
  OhosSystemFontScaleWatcher::GetInstance().Start();
  // Only Android installs one upstream; without it screen.orientation.lock()
  // rejects with NotSupportedError.
  static base::NoDestructor<ScreenOrientationDelegateOhos>
      orientation_delegate;
  content::WebContents::SetScreenOrientationDelegate(
      orientation_delegate.get());

  // PlatformHandle is built below this target, so it cannot call into the
  // bridge; the bridge hands it these instead. Without them its OpenSystemSettings
  // and Request would be the default NOTREACHED(), which this build traps on.
  ::system_permission_settings::SetOhosPermissionRequester(
      base::BindRepeating([](ContentSettingsType type, base::OnceClosure done) {
        RequestOhosPermissionsFor(type, std::move(done));
      }));
  RegisterOhosManagedPermissions();
  ::system_permission_settings::SetOhosSettingsOpener(
      base::BindRepeating([]() {
        base::DictValue event;
        event.Set("event", "systemActionRequested");
        event.Set("action", "appSettings");
        DispatchRuntimeEvent(std::move(event));
      }));


  RuntimeBridgeState& state = GetState();
  std::optional<GURL> pending_url;
  std::optional<std::string> pending_theme_font_id;
  bool pending_shutdown = false;
  bool camera_foreground = true;
  std::string ui_family;
  std::string color_scheme;
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  std::vector<std::pair<gfx::AcceleratedWidget, base::DictValue>>
      pending_commands;
  {
    base::AutoLock lock(state.lock);
    state.ui_task_runner = base::SingleThreadTaskRunner::GetCurrentDefault();
    ++state.browser_generation;
    state.last_browser_state_json.clear();
    ui_task_runner = state.ui_task_runner;
    pending_commands = std::move(state.pending_commands);
    state.pending_commands.clear();
    pending_url = std::move(state.pending_url);
    pending_theme_font_id = std::move(state.pending_theme_font_id);
    ui_family = state.ui_family;
    color_scheme = state.color_scheme;
    pending_shutdown = state.pending_shutdown;
    state.pending_shutdown = false;
    camera_foreground = state.IsCameraForeground();
  }

  content::MediaCaptureDevices::SetApplicationForegroundForOhos(
      camera_foreground);
  ApplyUiFamilyOnUiThread(std::move(ui_family));
  ApplyColorSchemeOnUiThread(std::move(color_scheme));
  ui_task_runner->PostTask(FROM_HERE,
                           base::BindOnce(&RequestBrowserStateUpdate));
  for (auto& [widget, command] : pending_commands) {
    ui_task_runner->PostTask(
        FROM_HERE, base::BindOnce(&ExecuteBrowserCommandOnUiThread, widget,
                                  std::move(command)));
  }
  ui_task_runner->PostTask(FROM_HERE,
                           base::BindOnce(&ApplyWindowStateOnUiThread,
                                          gfx::kNullAcceleratedWidget, 0));
  if (pending_url) {
    ui_task_runner->PostTask(
        FROM_HERE,
        base::BindOnce(&NavigateOnUiThread, gfx::kNullAcceleratedWidget,
                       std::move(*pending_url), ui::PAGE_TRANSITION_TYPED, 0));
  }
  if (pending_theme_font_id) {
    ui_task_runner->PostTask(FROM_HERE,
                             base::BindOnce(&ReloadThemeFontsOnUiThread,
                                            std::move(*pending_theme_font_id)));
  }
  if (pending_shutdown) {
    ui_task_runner->PostTask(FROM_HERE, base::BindOnce(&ShutdownOnUiThread));
  }
}

void EnsureAuraShellSystemPermissions() {
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
  // Before the first profile, not at PostBrowserStart. Building a profile
  // builds its PermissionManager, and GeolocationPermissionContextSystem's
  // constructor dereferences GeolocationSystemPermissionManager::GetInstance()
  // behind nothing but a DCHECK. Registering afterwards left that a null
  // dereference on CrBrowserMain, and the browser died during startup.
  if (!device::GeolocationSystemPermissionManager::GetInstance()) {
    device::GeolocationSystemPermissionManager::SetInstance(
        SystemGeolocationSourceOhos::CreateGeolocationSystemPermissionManager());
  }
#endif
}

void NotifyAuraShellBrowserStopped() {
  content::WebContents::SetScreenOrientationDelegate(nullptr);
  ui::SetOhosSelectFileDialogRequestCallback({});
  content::SetOhosPopupMenuHandler({});
  content::SetOhosContactsPickerHandler({});
  content::SetOhosSpeechRecognitionHandler({});
  ui::CancelAllOhosSelectFileDialogs();
  GetPwaMenuSessions().clear();
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  state.ui_task_runner.reset();
  ++state.browser_generation;
  state.last_browser_state_json.clear();
  state.activation_target_signature.clear();
  state.activation_epoch.clear();
  state.window_visibility.clear();
  state.window_focus.clear();
  state.observed_browser_widgets.clear();
  state.app_focus_applied = false;
  state.default_browser_state_callback.Reset();
  state.is_default_browser.reset();
  state.huawei_wallet_available = false;
}

bool NavigateAuraShellBrowser(const std::string& url) {
  return NavigateAuraShellBrowser(gfx::kNullAcceleratedWidget, url);
}

bool NavigateAuraShellBrowser(gfx::AcceleratedWidget widget,
                              const std::string& url) {
  GURL target(url);
  if (!target.is_valid()) {
    LOG(ERROR) << "OHOS Aura shell rejected an invalid URL (" << url.size()
               << " chars)";
    return false;
  }

  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
    if (!ui_task_runner) {
      state.pending_url = std::move(target);
      return true;
    }
  }

  ui_task_runner->PostTask(
      FROM_HERE,
      base::BindOnce(&NavigateOnUiThread, widget, std::move(target),
                     ui::PAGE_TRANSITION_TYPED, 0));
  return true;
}

bool ExecuteAuraShellBrowserCommand(const std::string& command_json) {
  return ExecuteAuraShellBrowserCommand(gfx::kNullAcceleratedWidget,
                                        command_json);
}

namespace {

// Posts one command, once its name is one this bridge knows. Split out
// because the shell may send several at once; see the batch below.
bool PostBrowserCommand(gfx::AcceleratedWidget widget,
                        base::DictValue command) {
  const std::string* name = command.FindString("command");
  static constexpr std::string_view kSupportedCommands[] = {
      "back",
      "forward",
      "reload",
      "openDevTools",
      "setDevToolsVisible",
      "closeDevTools",
      "stop",
      "home",
      "pwaHome",
      "navigate",
      "newTab",
      "newIncognitoWindow",
      "activateTab",
      "activateTabById",
      "getPageContinuation",
      "groupTabs",
      "insertText",
      "handleBack",
      "pictureInPictureAction",
      "dragEvent",
      "pageDragFinished",
      "closeTab",
      "closeTabById",
      "moveTab",
      "moveTabToNewWindow",
      "fallbackWebPopupToTab",
      "setRequestDesktopSite",
      "setTabMuted",
      "setZoom",
      "getExtensionActions",
      "closeExtensionPopup",
      "runExtensionAction",
      "installExtensionFromFile",
      "extensionSyncSession",
      "applyExtensionForSync",
      "getExtensionsForSync",
      "getExtensionSettingsForSync",
      "applyExtensionSettingForSync",
      "setExtensionEnabled",
      "uninstallExtension",
      "getExtensionDetails",
      "setExtensionSiteAccess",
      "setExtensionUserScriptsAllowed",
      "openExtensionOptions",
      "setExtensionPinned",
      "getDeveloperMode",
      "setDeveloperMode",
      "loadUnpackedExtension",
      "getTabThumbnails",
      "toggleReaderMode",
      "getRecentlyClosed",
      "restoreRecentlyClosed",
      "restoreLastSession",
      "print",
      "share",
      "pwaMenu",
      "pwaMenuAction",
      "pwaMenuDismiss",
      "pwaClose",
      "recoverInput",
      "defaultBrowserState",
      "systemCapabilities",
      "sitePermissionDecision",
      "setAnchorRects",
      "setSurfaceOffset",
      "setBrowserChrome",
      "passwordAuthReset",
      "requestState",
      "filePickerResult",
      "dateTimePickerResult",
      "selectPopupResult",
      "contactsPickerResult",
      "speechRecognitionEvent",
      "nfcTagRead",
      "nfcWriteResult",
      "nfcError",
      "nfcScanStarted",
      "launchWebApp",
      "getWebApps",
      "uninstallWebApp",
      "installWebApp",
      "exportWebAppIcon",
      "permissionResult",
      "systemPermissionState",
      "setViewportInsets",
      "setBrowserControls",
      "setBrowserControlsState",
      "setDesktopSites",
      "findInPage",
      "stopFind",
      "getPageText",
      "getPageDisplayDiagnostics",
      "startupProbe",
      "contextMenuAction",
      "contextMenuDismissed",
  };
  if (!name || (!IsShellServiceCommand(*name) &&
                std::ranges::find(kSupportedCommands, *name) ==
                    std::ranges::end(kSupportedCommands))) {
    LOG(ERROR) << "OHOS Aura shell rejected browser command JSON";
    return false;
  }

  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
    if (!ui_task_runner) {
      if (state.pending_commands.size() >= kMaxPendingCommands) {
        LOG(ERROR) << "OHOS Aura shell dropped a command sent before startup";
        return false;
      }
      state.pending_commands.emplace_back(widget, std::move(command));
      return true;
    }
  }
  ui_task_runner->PostTask(
      FROM_HERE, base::BindOnce(&ExecuteBrowserCommandOnUiThread, widget,
                                std::move(command)));
  return true;
}

}  // namespace

bool ExecuteAuraShellBrowserCommand(gfx::AcceleratedWidget widget,
                                    const std::string& command_json) {
  // Diagnostic (1.0.221): every shell command passes through here; a 'reload'
  // that the shell's own send sites never logged (2026-10-21) shows up with
  // its exact payload, batch or single. Filtered so scroll/state traffic does
  // not flood the log.
  if (command_json.find("reload") != std::string::npos) {
    LOG(WARNING) << "OHOS cmd json: " << command_json.substr(0, 240);
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(command_json, base::JSON_PARSE_RFC);
  if (!parsed) {
    LOG(ERROR) << "OHOS Aura shell rejected browser command JSON";
    return false;
  }

  // A batch. The shell hands commands to this bridge through a pair of ArkUI
  // state fields, and ArkUI collapses everything written to them in one
  // synchronous block into a single notification: of two commands sent back to
  // back, only the later one was ever seen. Sending them as a list keeps both,
  // and keeps them in order -- which matters, because a shell that reports the
  // system permission and then answers the request that changed it is telling
  // Chromium two things that only make sense that way round.
  if (parsed->is_list()) {
    bool posted_all = true;
    for (base::Value& entry : parsed->GetList()) {
      if (!entry.is_dict()) {
        LOG(ERROR) << "OHOS Aura shell rejected browser command JSON";
        posted_all = false;
        continue;
      }
      posted_all &= PostBrowserCommand(widget, std::move(entry).TakeDict());
    }
    return posted_all;
  }

  if (!parsed->is_dict()) {
    LOG(ERROR) << "OHOS Aura shell rejected browser command JSON";
    return false;
  }
  return PostBrowserCommand(widget, std::move(*parsed).TakeDict());
}

void SetAuraShellBrowserStateCallback(AuraShellBrowserStateCallback callback) {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  state.browser_state_callback = std::move(callback);
  state.last_browser_state_json.clear();
}

std::optional<bool> GetAuraShellDefaultBrowserState() {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.is_default_browser;
}

void SetAuraShellDefaultBrowserStateCallback(
    AuraShellDefaultBrowserStateCallback callback) {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  state.default_browser_state_callback = std::move(callback);
}

bool IsAuraShellHuaweiWalletAvailable() {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.huawei_wallet_available;
}

std::optional<bool> IsAuraShellWindowModal(gfx::AcceleratedWidget widget) {
  // Reports can arrive on the ArkTS thread too -- the surface-binding path in
  // the window registry fires them -- and Views may only be read on the UI
  // thread. The shell keeps its last answer when this one is missing.
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
  }
  if (!ui_task_runner || !ui_task_runner->BelongsToCurrentThread()) {
    return std::nullopt;
  }

  aura::WindowTreeHost* host =
      aura::WindowTreeHost::GetForAcceleratedWidget(widget);
  if (!host || !host->window()) {
    return std::nullopt;
  }
  for (views::Widget* candidate :
       views::Widget::GetAllChildWidgets(host->window())) {
    if (candidate != candidate->GetTopLevelWidget()) {
      continue;
    }
    const views::WidgetDelegate* delegate = candidate->widget_delegate();
    if (!delegate) {
      return std::nullopt;
    }
    return delegate->GetModalType() != ui::mojom::ModalType::kNone;
  }
  return std::nullopt;
}

std::optional<bool> IsAuraShellPictureInPictureWindow(
    gfx::AcceleratedWidget widget) {
  // Same thread rule as IsAuraShellWindowModal(): Views is the UI thread's.
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
  }
  if (!ui_task_runner || !ui_task_runner->BelongsToCurrentThread()) {
    return std::nullopt;
  }
  aura::WindowTreeHost* host =
      aura::WindowTreeHost::GetForAcceleratedWidget(widget);
  if (!host || !host->window()) {
    return std::nullopt;
  }
  for (views::Widget* candidate :
       views::Widget::GetAllChildWidgets(host->window())) {
    if (candidate != candidate->GetTopLevelWidget()) {
      continue;
    }
    // The name VideoOverlayWindowViews gives its widget. Asking the window
    // what it is beats asking PictureInPictureWindowManager which window it
    // owns: the manager answers for the tab, and this runs for a widget.
    const bool is_overlay = candidate->GetName() == "PictureInPictureWindow";
    if (is_overlay) {
      // Said once per report for the one window that is one, which is rare.
      // A shell that leaves picture-in-picture in the middle of the screen,
      // or closes it with back, can be told apart from an engine that never
      // marked it.
      LOG(WARNING) << "OHOS auxiliary window " << widget
                   << " is picture-in-picture";
    }
    return is_overlay;
  }
  return std::nullopt;
}

void RestoreAuraShellPopupWindow(gfx::AcceleratedWidget widget) {
  if (!SupportsAuraShellFloatingWebPopups()) {
    return;
  }
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
  }
  if (!ui_task_runner) {
    return;
  }
  ui_task_runner->PostTask(
      FROM_HERE, base::BindOnce(
                     [](gfx::AcceleratedWidget widget) {
                       BrowserWindowInterface* browser =
                           FindBrowserForWidget(widget);
                       if (!browser ||
                           browser->GetType() !=
                               BrowserWindowInterface::Type::TYPE_POPUP) {
                         return;
                       }
                       // Window.recover() requests floating mode through the
                       // popup's own shell, after its system window is ready.
                       const bool requested = ui::RequestOhosWindowAction(
                           widget, ui::OhosWindowAction::kRestore);
                       LOG(WARNING)
                           << "OHOS web popup " << widget
                           << ": floating-window restore requested="
                           << requested;
                     },
                     widget));
}

std::optional<AuraShellWindowMetadata> GetAuraShellWindowMetadata(
    gfx::AcceleratedWidget widget) {
  // An ArkUI listener registration can synchronously replay visible windows
  // from the N-API thread. BrowserWindowInterface and Views belong to UI.
  if (!content::BrowserThread::CurrentlyOn(content::BrowserThread::UI)) {
    return std::nullopt;
  }
  BrowserWindowInterface* browser = FindBrowserForWidget(widget);
  if (!browser) {
    return std::nullopt;
  }

  AuraShellWindowMetadata metadata;
  if (DevToolsWindow* tools = DevToolsForBrowser(browser);
      tools && IsAuraShellMobilePhoneUi()) {
    content::WebContents* inspected = tools->GetInspectedWebContents();
    BrowserWindowInterface* owner = FindBrowserForWebContents(inspected);
    metadata.is_devtools = true;
    metadata.devtools_owner = GetBrowserWidget(owner);
    if (inspected) {
      metadata.title = base::UTF16ToUTF8(inspected->GetTitle());
      metadata.url = inspected->GetVisibleURL().spec();
    }
    return metadata;
  }
  PopulateWebAppIdentity(browser, metadata);
  metadata.is_web_popup =
      browser->GetType() == BrowserWindowInterface::Type::TYPE_POPUP;
  bool desktop_popup = false;
  if (browser->GetType() == BrowserWindowInterface::Type::TYPE_POPUP) {
    // A mode change affects the next popup. Do not reparent one whose shell
    // has already attached its own system window and action callback.
    desktop_popup = SupportsAuraShellFloatingWebPopups() ||
                    ui::HasOhosWindowActionCallback(widget);
  }
  // A desktop window.open() popup owns a browser and its WebContents, just
  // like a normal browser window. Give it a system-window surface and input
  // target; auxiliary surfaces are height-clamped notification bars and
  // anchored menus, and cannot provide this window's move/resize actions.
  // Devices without floating support open ordinary web popups as tabs.
  metadata.is_browser =
      browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL ||
      desktop_popup;
  metadata.is_incognito =
      browser->GetProfile() && browser->GetProfile()->IsOffTheRecord();
  TabStripModel* tabs = browser->GetTabStripModel();
  content::WebContents* active = tabs ? tabs->GetActiveWebContents() : nullptr;
  if (!active) {
    return metadata;
  }
  metadata.url = active->GetVisibleURL().spec();
  if (metadata.start_url.empty()) {
    metadata.start_url = metadata.url;
  }
  metadata.title = base::UTF16ToUTF8(active->GetTitle());
  return metadata;
}

// "shell", "native", or empty for the old rule. Read far more often than it
// is written.
base::Lock& ChromeSettingsLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

std::string& BrowserChromeModeStorage() {
  static base::NoDestructor<std::string> mode;
  return *mode;
}

std::string GetBrowserChromeMode() {
  base::AutoLock lock(ChromeSettingsLock());
  return BrowserChromeModeStorage();
}

void SetBrowserChromeMode(const std::string& mode) {
  base::AutoLock lock(ChromeSettingsLock());
  BrowserChromeModeStorage() = mode;
}

// Keyboard shortcuts whose UI the shell owns. Chromium still resolves the key
// to a command -- its accelerator table stays the single source of which keys
// do what -- and this only decides who carries the command out.
//
// Only the command id travels. What the keys are called for a menu is the
// shell's business and lives in the HAR, so neither side writes the other's
// list down.
struct ShellAcceleratorAction {
  int command_id;
  std::string_view action;
};

constexpr ShellAcceleratorAction kShellAccelerators[] = {
    {IDC_FOCUS_LOCATION, "focusLocation"},
    {IDC_FIND, "find"},
    {IDC_BOOKMARK_THIS_TAB, "bookmarkPage"},
    {IDC_SHOW_BOOKMARK_MANAGER, "showBookmarks"},
    {IDC_SHOW_BOOKMARK_BAR, "toggleBookmarkBar"},
    {IDC_SHOW_HISTORY, "showHistory"},
    {IDC_SHOW_DOWNLOADS, "showDownloads"},
    {IDC_SHOW_APP_MENU, "showMenu"},
};

bool DispatchAuraShellAccelerator(BrowserWindowInterface* browser,
                                  int command_id) {
  if (!browser || !IsAuraShellChromeHiddenByShell()) {
    return false;
  }
  std::string_view action;
  for (const ShellAcceleratorAction& entry : kShellAccelerators) {
    if (entry.command_id == command_id) {
      action = entry.action;
      break;
    }
  }
  // Escape is not in the table because it has a second meaning Chromium must
  // keep: it stops a load. The shell hears it so it can close whatever it has
  // open, and Chromium stops the page as well, which is what a browser does.
  const bool escape = command_id == IDC_STOP;
  if (action.empty() && !escape) {
    return false;
  }

  base::DictValue event;
  event.Set("event", "shellAccelerator");
  event.Set("action", escape ? std::string_view("escape") : action);
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
  return !escape;
}

gfx::Rect GetAuraShellAnchorRect(gfx::AcceleratedWidget widget,
                                 std::string_view anchor_id) {
  auto window = AnchorStore().find(widget);
  if (window == AnchorStore().end()) {
    return gfx::Rect();
  }
  auto anchor = window->second.find(std::string(anchor_id));
  if (anchor == window->second.end()) {
    return gfx::Rect();
  }
  // In the component's coordinates, which is what Chromium's window is.
  // The main window's component can report its offset before Chromium has
  // bound a widget to it, when it arrives with none; that one stands in
  // until the window reports under its own widget.
  gfx::Rect rect = anchor->second;
  auto offset = SurfaceOffsetStore().find(widget);
  if (offset == SurfaceOffsetStore().end()) {
    offset = SurfaceOffsetStore().find(gfx::kNullAcceleratedWidget);
  }
  if (offset != SurfaceOffsetStore().end()) {
    rect.Offset(-offset->second);
  }
  return rect;
}

bool DispatchAuraShellLinkHovered(content::WebContents* contents,
                                  const GURL& url) {
  if (!contents || !IsAuraShellChromeHiddenByShell()) {
    return false;
  }
  base::DictValue event;
  event.Set("event", "linkHovered");
  // Empty when the pointer left the link, which is the shell's cue to hide
  // the label.
  event.Set("url", url.is_valid() ? ShellVisibleUrl(url) : std::string());
  return DispatchAuraShellRuntimeEvent(contents, std::move(event));
}

void UpdateAuraShellBrowserChrome(const std::string& browser_chrome) {
  SetBrowserChromeMode(browser_chrome);
}

// The settings switch, which is a different thing from the screen changing
// shape. ui_family moving must never put Chromium's frame back on screen --
// unfolding a phone is not a request to change browsers -- but the user asking
// for the classic UI is exactly that request, and it should not need a
// restart.
void SetAuraShellBrowserChrome(const std::string& mode) {
  if (mode != "shell" && mode != "native") {
    return;
  }
  {
    base::AutoLock lock(ChromeSettingsLock());
    if (BrowserChromeModeStorage() == mode) {
      return;
    }
    BrowserChromeModeStorage() = mode;
  }
  // Reuses the path that already hides and restores the frame when the screen
  // changes: BrowserView and ToolbarView remember what they hid, so coming
  // back is not lossy and the tabs are untouched.
  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach([](BrowserWindowInterface* browser) {
      if (BrowserView* browser_view =
              BrowserView::GetBrowserViewForBrowser(browser)) {
        browser_view->OnOhosUiFamilyChanged();
      }
      return true;
    });
  }
}

// The surfaces a phone's shell has always drawn. Hiding the frame on a tablet
// does not imply these, because that shell may not have them yet.
constexpr std::string_view kPhoneDefaultSurfaces[] = {
    "contextMenu", "downloadUi", "permissionPrompt"};

bool ShellDrawsSurface(std::string_view name) {
  static const base::NoDestructor<std::set<std::string>> listed([] {
    std::set<std::string> names;
    const std::string value =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "ohos-shell-surfaces");
    for (std::string_view piece : base::SplitStringPiece(
             value, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
      names.emplace(piece);
    }
    return names;
  }());
  if (listed->contains(std::string(name))) {
    return true;
  }
  // A phone drew these before there was a list, and still does when the list
  // says nothing about them.
  return std::ranges::find(kPhoneDefaultSurfaces, name) !=
             std::ranges::end(kPhoneDefaultSurfaces) &&
         IsAuraShellMobilePhoneUi();
}

bool IsAuraShellChromeHiddenByShell() {
  const std::string mode = GetBrowserChromeMode();
  if (mode == "shell") {
    return true;
  }
  if (mode == "native") {
    return false;
  }
  // Unset: what this meant before there was a setting.
  return IsAuraShellMobilePhoneUi();
}

void UpdateAuraShellUiFamily(const std::string& ui_family) {
  const std::string resolved_family =
      ui_family.empty() ? "mobile_phone" : ui_family;
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (state.ui_family == resolved_family) {
      return;
    }
    state.ui_family = resolved_family;
    ui_task_runner = state.ui_task_runner;
  }

  if (ui_task_runner) {
    ui_task_runner->PostTask(
        FROM_HERE, base::BindOnce(&ApplyUiFamilyOnUiThread, resolved_family));
  }
}

void UpdateAuraShellColorScheme(const std::string& color_scheme) {
  const std::string resolved_scheme = color_scheme == "dark" ? "dark" : "light";
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (state.color_scheme == resolved_scheme) {
      return;
    }
    state.color_scheme = resolved_scheme;
    ui_task_runner = state.ui_task_runner;
  }

  if (ui_task_runner) {
    ui_task_runner->PostTask(
        FROM_HERE,
        base::BindOnce(&ApplyColorSchemeOnUiThread, resolved_scheme));
  }
}

void UpdateAuraShellPrintOutputDirectory(const std::string& output_directory) {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  state.print_output_directory = output_directory;
}

bool RequestAuraShellSystemPrint(content::WebContents* contents) {
  if (!contents) {
    BrowserWindowInterface* browser = GetActiveBrowser();
    TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
    contents = tabs ? tabs->GetActiveWebContents() : nullptr;
  }
  const gfx::AcceleratedWidget widget =
      GetBrowserWidget(FindBrowserForWebContents(contents));
  if (!contents || !contents->GetPrimaryMainFrame()) {
    DispatchPrintFailure(widget, "noActiveDocument");
    return true;
  }

  std::string output_directory;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    output_directory = state.print_output_directory;
  }
  if (output_directory.empty()) {
    DispatchPrintFailure(widget, "printOutputDirectoryUnavailable");
    return true;
  }

  auto params_or_error = print_to_pdf::GetPrintPagesParams(
      contents->GetLastCommittedURL(), std::nullopt, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
      std::nullopt, std::nullopt);
  if (std::holds_alternative<std::string>(params_or_error)) {
    DispatchPrintFailure(widget,
                         std::get<std::string>(std::move(params_or_error)));
    return true;
  }

  printing::PrintViewManager* manager =
      printing::PrintViewManager::FromWebContents(contents);
  if (!manager) {
    printing::PrintViewManager::CreateForWebContents(contents);
    manager = printing::PrintViewManager::FromWebContents(contents);
  }
  if (!manager) {
    DispatchPrintFailure(widget, "printManagerUnavailable");
    return true;
  }

  const base::FilePath path =
      base::FilePath(output_directory)
          .AppendASCII("chromium-print-" +
                       base::NumberToString(
                           base::Time::Now().InMillisecondsSinceUnixEpoch()) +
                       ".pdf");
  manager->PrintToPdf(contents->GetPrimaryMainFrame(), "",
                      std::get<printing::mojom::PrintPagesParamsPtr>(
                          std::move(params_or_error)),
                      base::BindOnce(&OnPdfGenerated, widget, path,
                                     base::UTF16ToUTF8(contents->GetTitle()),
                                     contents->GetLastCommittedURL().spec()));
  return true;
}

void DispatchAuraShellRuntimeEventToWidget(gfx::AcceleratedWidget widget,
                                           base::DictValue event) {
  DispatchRuntimeEvent(widget, std::move(event));
}

void DispatchAuraShellRuntimeEventToProfile(Profile* profile,
                                            const base::DictValue& event) {
  GlobalBrowserCollection* browsers = GlobalBrowserCollection::GetInstance();
  if (!browsers || !profile) {
    return;
  }
  browsers->ForEach([profile, &event](BrowserWindowInterface* browser) {
    if (browser->GetProfile() == profile) {
      DispatchRuntimeEvent(GetBrowserWidget(browser), event.Clone());
    }
    return true;
  });
}

bool DispatchAuraShellRuntimeEvent(content::WebContents* contents,
                                   base::DictValue event) {
  BrowserWindowInterface* browser =
      contents ? FindBrowserForWebContents(contents) : nullptr;
  if (!browser) {
    return false;
  }
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
  return true;
}

bool RequestAuraShellSystemShare(content::WebContents* contents) {
  if (!contents) {
    BrowserWindowInterface* browser = GetActiveBrowser();
    TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
    contents = tabs ? tabs->GetActiveWebContents() : nullptr;
  }
  if (!contents || !contents->GetLastCommittedURL().is_valid()) {
    return false;
  }
  base::DictValue event;
  event.Set("event", "shareRequested");
  event.Set("url", contents->GetLastCommittedURL().spec());
  event.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
  DispatchRuntimeEvent(GetBrowserWidget(FindBrowserForWebContents(contents)),
                       std::move(event));
  return true;
}

bool RequestAuraShellSystemCast(content::WebContents* contents) {
  if (!contents) {
    BrowserWindowInterface* browser = GetActiveBrowser();
    TabStripModel* tabs = browser ? browser->GetTabStripModel() : nullptr;
    contents = tabs ? tabs->GetActiveWebContents() : nullptr;
  }
  if (!contents) {
    return false;
  }
  base::DictValue event;
  event.Set("event", "castRequested");
  event.Set("url", contents->GetLastCommittedURL().spec());
  event.Set("title", base::UTF16ToUTF8(contents->GetTitle()));
  DispatchRuntimeEvent(GetBrowserWidget(FindBrowserForWebContents(contents)),
                       std::move(event));
  return true;
}

void RequestAuraShellExternalUrl(content::WebContents* contents,
                                 const GURL& url,
                                 const std::string& initiator) {
  // An Android intent URL names the app by scheme and package, and a web page
  // to fall back on: "intent://video/BV1x#Intent;scheme=bilibili;
  // package=tv.danmaku.bili;S.browser_fallback_url=https%3A...;end". No
  // HarmonyOS app takes intent:, so it becomes bilibili://video/BV1x, with the
  // fallback page for the shell to open if nothing takes that either.
  std::string app_url = url.spec();
  std::string fallback_url;
  if (url.SchemeIs("intent")) {
    const std::string spec = url.spec();
    const size_t hash = spec.find("#Intent;");
    const std::string target =
        spec.substr(std::string_view("intent:").size(),
                    hash == std::string::npos
                        ? std::string::npos
                        : hash - std::string_view("intent:").size());
    std::string scheme;
    if (hash != std::string::npos) {
      for (const std::string& part :
           base::SplitString(spec.substr(hash + std::string_view("#Intent;").size()),
                             ";", base::KEEP_WHITESPACE,
                             base::SPLIT_WANT_NONEMPTY)) {
        if (part.starts_with("scheme=")) {
          scheme = part.substr(std::string_view("scheme=").size());
        } else if (part.starts_with("S.browser_fallback_url=")) {
          fallback_url = base::UnescapeURLComponent(
              part.substr(std::string_view("S.browser_fallback_url=").size()),
              base::UnescapeRule::NORMAL |
                  base::UnescapeRule::URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS |
                  base::UnescapeRule::PATH_SEPARATORS);
        }
      }
    }
    app_url = scheme.empty() ? std::string() : scheme + ":" + target;
    if (!GURL(fallback_url).SchemeIsHTTPOrHTTPS()) {
      fallback_url.clear();
    }
  }
  if (app_url.empty() && fallback_url.empty()) {
    LOG(WARNING) << "OHOS external URL with nothing to open: "
                 << UrlForLog(url);
    return;
  }
  // A tab the reader is not looking at may not send them to another app, as
  // on Android. A restored background tab whose page redirects to its app's
  // scheme asked on every launch, over whatever tab was in front.
  if (contents &&
      contents->GetVisibility() != content::Visibility::VISIBLE) {
    LOG(WARNING) << "OHOS external URL from a background tab ignored: "
                 << UrlForLog(GURL(app_url));
    return;
  }
  LOG(WARNING) << "OHOS external URL: " << UrlForLog(GURL(app_url))
               << (fallback_url.empty()
                       ? std::string()
                       : " fallback " + UrlForLog(GURL(fallback_url)))
               << " from " << UrlForLog(GURL(initiator));
  base::DictValue event;
  event.Set("event", "externalUrlRequested");
  event.Set("url", app_url);
  event.Set("fallbackUrl", fallback_url);
  event.Set("initiator", initiator);
  DispatchRuntimeEvent(
      contents ? GetBrowserWidget(FindBrowserForWebContents(contents))
               : gfx::kNullAcceleratedWidget,
      std::move(event));
}

void NotifyAuraShellPopupBlocked(content::WebContents* contents,
                                 const GURL& popup_url,
                                 int blocked_on_page) {
  if (!contents) {
    return;
  }
  base::DictValue event;
  event.Set("event", "popupBlocked");
  event.Set("pageUrl", contents->GetLastCommittedURL().spec());
  event.Set("origin", url::Origin::Create(contents->GetLastCommittedURL())
                          .Serialize());
  event.Set("popupUrl", popup_url.possibly_invalid_spec());
  event.Set("count", blocked_on_page);
  // Only the tab's own window: a background tab's popups are still listed
  // when the user switches to it, through showBlockedPopups.
  DispatchAuraShellRuntimeEvent(contents, std::move(event));
}

void NotifyAuraShellExtensionPopupClosed(Profile* profile,
                                         const std::string& extension_id) {
  if (!profile) {
    return;
  }
  base::DictValue event;
  event.Set("event", "extensionPopupClosed");
  event.Set("id", extension_id);
  DispatchAuraShellRuntimeEventToProfile(profile, std::move(event));
}

bool RequestAuraShellSystemAction(const std::string& action) {
  static constexpr std::string_view kSupportedActions[] = {
      "huaweiAccount", "huaweiWallet", "defaultBrowser", "checkForUpdates"};
  if (std::ranges::find(kSupportedActions, action) ==
      std::ranges::end(kSupportedActions)) {
    LOG(ERROR) << "OHOS Aura shell rejected system action: " << action;
    return false;
  }

  base::DictValue event;
  event.Set("event", "systemActionRequested");
  event.Set("action", action);
  DispatchRuntimeEvent(std::move(event));
  return true;
}

void NotifyAuraShellWebAppInstalled(const std::string& app_id,
                                    const std::string& title,
                                    const std::string& start_url) {
  base::DictValue event;
  event.Set("event", "pwaInstalled");
  event.Set("appId", app_id);
  event.Set("title", title);
  event.Set("url", start_url);
  event.Set("pwaStartUrl", start_url);
  DispatchRuntimeEvent(std::move(event));
}

float GetAuraShellSystemFontScale() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  return OhosSystemFontScaleWatcher::GetInstance().scale();
}

bool IsAuraShellMobilePhoneUi() {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.ui_family == "mobile_phone";
}

bool IsAuraShellDesktopUi() {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.ui_family == "aura_pc";
}

bool SupportsAuraShellFloatingWebPopups() {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  return state.ui_family == "aura_pc" ||
         (state.ui_family == "aura_tablet" && state.free_window_mode);
}

void UpdateAuraShellFreeWindowMode(bool enabled) {
  RuntimeBridgeState& state = GetState();
  base::AutoLock lock(state.lock);
  if (state.free_window_mode != enabled) {
    LOG(WARNING) << "OHOS system free-window mode=" << enabled;
    state.free_window_mode = enabled;
  }
}

// File-local: the header exposes the two accessors, not the storage.
static std::u16string& UiMenuLabelStorage() {
  static base::NoDestructor<std::u16string> label;
  return *label;
}

static std::u16string& ProductNameStorage() {
  static base::NoDestructor<std::u16string> name;
  return *name;
}

void SetAuraShellProductName(const std::string& name) {
  base::AutoLock lock(ChromeSettingsLock());
  ProductNameStorage() = base::UTF8ToUTF16(name);
}

std::u16string WithAuraShellProductName(std::u16string text) {
  std::u16string product;
  {
    base::AutoLock lock(ChromeSettingsLock());
    product = ProductNameStorage();
  }
  if (!product.empty()) {
    base::ReplaceSubstringsAfterOffset(&text, 0, u"Chromium", product);
  }
  return text;
}

void SetAuraShellUiMenuLabel(const std::string& label) {
  base::AutoLock lock(ChromeSettingsLock());
  UiMenuLabelStorage() = base::UTF8ToUTF16(label);
}

std::u16string AuraShellUiMenuLabel() {
  base::AutoLock lock(ChromeSettingsLock());
  return UiMenuLabelStorage();
}

bool IsAuraShellNativeChromeChosen() {
  // Only the explicit setting counts. Unset means a phone, where the native
  // UI is simply what there is and the shell has no setting to come back
  // to, so offering the way back would lead nowhere.
  return GetBrowserChromeMode() == "native";
}

void RequestAuraShellBrowserChrome(const std::string& mode) {
  base::DictValue event;
  event.Set("event", "browserChromeRequested");
  event.Set("mode", mode);
  // To every window: the setting is the whole browser's, and the window the
  // menu was opened in is not necessarily the one the shell is watching.
  if (GlobalBrowserCollection* browsers =
          GlobalBrowserCollection::GetInstance()) {
    browsers->ForEach([&event](BrowserWindowInterface* browser) {
      DispatchRuntimeEvent(GetBrowserWidget(browser), event.Clone());
      return true;
    });
  }
}

void SetAuraShellBrowserVisible(bool visible) {
  SetAuraShellBrowserVisible(gfx::kNullAcceleratedWidget, visible);
}

void SetAuraShellBrowserVisible(gfx::AcceleratedWidget widget, bool visible) {
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    const bool was_camera_foreground = state.IsCameraForeground();
    if (widget == gfx::kNullAcceleratedWidget) {
      state.app_visible = visible;
      if (!visible) {
        state.app_focused = false;
      }
    } else {
      state.window_visibility[widget] = visible;
      state.app_visible = std::ranges::any_of(
          state.window_visibility,
          [](const auto& item) { return item.second; });
      if (!visible) {
        state.window_focus[widget] = false;
      }
    }
    ui_task_runner = state.ui_task_runner;
    const bool is_camera_foreground = state.IsCameraForeground();
    if (ui_task_runner && was_camera_foreground != is_camera_foreground) {
      // Post in the same order as visibility transitions, before taking any
      // early return while applying a window that has not been created yet.
      // A hidden Pad window must not stop capture in another visible window.
      ui_task_runner->PostTask(
          FROM_HERE,
          base::BindOnce(
              &content::MediaCaptureDevices::SetApplicationForegroundForOhos,
              is_camera_foreground));
    }
  }
  if (ui_task_runner) {
    ui_task_runner->PostTask(
        FROM_HERE, base::BindOnce(&ApplyWindowStateOnUiThread, widget, 0));
  }
}

void SetAuraShellBrowserFocused(bool focused) {
  SetAuraShellBrowserFocused(gfx::kNullAcceleratedWidget, focused);
}

void SetAuraShellBrowserFocused(gfx::AcceleratedWidget widget, bool focused) {
  if (!focused && g_open_shell_pickers.load() > 0) {
    return;
  }
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    // Re-asserting focus the window already has is not free: applying it runs
    // ShowInactive() then Activate() then focuses the web contents, and that
    // deactivates whatever Views bubble is open. The shell reports focus on
    // every touch press -- ohos_aura_shell_napi.cc calls OnFocusChanged(true)
    // on each DOWN -- so in the steady state this arrived once per tap, as a
    // task racing the tap's own dispatch. A bubble that closes on deactivation
    // died in that gap, including when the tap was inside the bubble.
    //
    // Only a change is worth applying. The first report for a window is a
    // change by definition, which is why the map's absent key and the app-wide
    // flag are treated as "not yet applied" rather than as a value.
    if (widget == gfx::kNullAcceleratedWidget) {
      if (state.app_focus_applied && state.app_focused == focused) {
        return;
      }
      state.app_focused = focused;
      state.app_focus_applied = true;
    } else {
      const auto [it, inserted] = state.window_focus.insert({widget, focused});
      if (!inserted) {
        if (it->second == focused) {
          return;
        }
        it->second = focused;
      }
      // One window has focus at a time. The shell need not report the
      // previous window losing it, and a window still recorded as focused
      // took its next "focused" for a repeat: with a second browser window
      // opened, bringing the first back to front never activated it again,
      // and the keyboard stayed on the second window's address bar.
      if (focused) {
        for (auto& [other, other_focused] : state.window_focus) {
          if (other != widget) {
            other_focused = false;
          }
        }
      }
    }
    ui_task_runner = state.ui_task_runner;
  }
  if (ui_task_runner) {
    ui_task_runner->PostTask(
        FROM_HERE, base::BindOnce(&ApplyWindowStateOnUiThread, widget, 0));
  }
}

void NotifyAuraShellThemeFontChanged(const std::string& font_id) {
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  bool duplicate_request = false;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    if (state.requested_theme_font_id &&
        *state.requested_theme_font_id == font_id) {
      duplicate_request = true;
    } else {
      state.requested_theme_font_id = font_id;
      ui_task_runner = state.ui_task_runner;
      if (!ui_task_runner) {
        state.pending_theme_font_id = font_id;
      }
    }
  }
  if (duplicate_request) {
    LOG(INFO) << "OHOS theme font refresh skipped duplicate fontId=" << font_id;
    return;
  }
  if (!ui_task_runner) {
    return;
  }
  ui_task_runner->PostTask(
      FROM_HERE, base::BindOnce(&ReloadThemeFontsOnUiThread, font_id));
}

void ShutdownAuraShellBrowser() {
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner;
  {
    RuntimeBridgeState& state = GetState();
    base::AutoLock lock(state.lock);
    ui_task_runner = state.ui_task_runner;
    if (!ui_task_runner) {
      state.pending_shutdown = true;
      return;
    }
  }

  ui_task_runner->PostTask(FROM_HERE, base::BindOnce(&ShutdownOnUiThread));
}

namespace {

// navigator.share() for one document. The renderer has already checked for a
// secure context and consumed the user activation, as it does everywhere.
//
// The shell's sheet does not say whether the user went through with it, so a
// share that reached the shell resolves at once, the way Windows does before
// its picker closes. Files are refused until the shell can take them: a page
// then learns at once, rather than a share sheet opening without them.
class ShellShareService
    : public content::DocumentService<blink::mojom::ShareService> {
 public:
  ShellShareService(content::RenderFrameHost& frame,
                    mojo::PendingReceiver<blink::mojom::ShareService> receiver,
                    base::SelfDeletingPassKey key)
      : DocumentService(frame, std::move(receiver), key) {}

  void Share(const std::string& title,
             const std::string& text,
             const GURL& url,
             std::vector<blink::mojom::SharedFilePtr> files,
             ShareCallback callback) override {
    content::WebContents* contents =
        content::WebContents::FromRenderFrameHost(&render_frame_host());
    BrowserWindowInterface* browser =
        contents ? FindBrowserForWebContents(contents) : nullptr;
    if (!files.empty() || !browser) {
      std::move(callback).Run(blink::mojom::ShareError::PERMISSION_DENIED);
      return;
    }
    base::DictValue event;
    event.Set("event", "shareRequested");
    event.Set("url", url.is_valid() ? url.spec() : std::string());
    event.Set("title", title);
    event.Set("text", text);
    event.Set("fromPage", true);
    DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
    std::move(callback).Run(blink::mojom::ShareError::OK);
  }

 private:
  ~ShellShareService() override = default;
};

}  // namespace

void BindAuraShellShareService(
    content::RenderFrameHost* frame,
    mojo::PendingReceiver<blink::mojom::ShareService> receiver) {
  // DocumentService owns itself and goes with the document.
  base::MakeSelfDeleting<ShellShareService>(*frame, std::move(receiver));
}

namespace {

// --- Date and time pickers. ----------------------------------------------
//
// Blink hands over a date as a number whose unit depends on the input type
// (InputType::ValueAsDouble): milliseconds since the epoch for date,
// datetime-local and week (its Monday), months since January 1970 for month,
// milliseconds since midnight for time; NaN when empty. The shell gets and
// returns the HTML value strings instead -- 2026-10-03, 2026-10-03T14:30,
// 2026-10, 14:30, 2026-W40 -- so it needs no knowledge of these.

const char* DateTimeTypeName(ui::TextInputType type) {
  switch (type) {
    case ui::TEXT_INPUT_TYPE_DATE:
      return "date";
    case ui::TEXT_INPUT_TYPE_DATE_TIME:
    case ui::TEXT_INPUT_TYPE_DATE_TIME_LOCAL:
      return "datetime-local";
    case ui::TEXT_INPUT_TYPE_MONTH:
      return "month";
    case ui::TEXT_INPUT_TYPE_TIME:
      return "time";
    case ui::TEXT_INPUT_TYPE_WEEK:
      return "week";
    default:
      return nullptr;
  }
}

constexpr int64_t kMsPerDay = 24 * 60 * 60 * 1000;

std::string DateTimeToShell(ui::TextInputType type, double value) {
  if (!std::isfinite(value)) {
    return std::string();
  }
  if (type == ui::TEXT_INPUT_TYPE_MONTH) {
    const int64_t months = static_cast<int64_t>(std::floor(value));
    const int64_t year = 1970 + (months >= 0 ? months / 12 : (months - 11) / 12);
    const int64_t month = months - (year - 1970) * 12 + 1;
    return base::StringPrintf("%04d-%02d", static_cast<int>(year),
                              static_cast<int>(month));
  }
  if (type == ui::TEXT_INPUT_TYPE_TIME) {
    const int64_t ms = static_cast<int64_t>(value);
    const int hours = static_cast<int>(ms / 3600000);
    const int minutes = static_cast<int>(ms / 60000 % 60);
    const int seconds = static_cast<int>(ms / 1000 % 60);
    return seconds ? base::StringPrintf("%02d:%02d:%02d", hours, minutes,
                                        seconds)
                   : base::StringPrintf("%02d:%02d", hours, minutes);
  }
  base::Time::Exploded day;
  if (type == ui::TEXT_INPUT_TYPE_WEEK) {
    // The ISO week belongs to the year its Thursday falls in.
    base::Time::FromMillisecondsSinceUnixEpoch(value + 3 * kMsPerDay)
        .UTCExplode(&day);
    base::Time::Exploded jan1 = {};
    jan1.year = day.year;
    jan1.month = 1;
    jan1.day_of_month = 1;
    base::Time start;
    if (!base::Time::FromUTCExploded(jan1, &start)) {
      return std::string();
    }
    const int64_t ordinal =
        (static_cast<int64_t>(value + 3 * kMsPerDay) -
         start.InMillisecondsSinceUnixEpoch()) /
        kMsPerDay;
    return base::StringPrintf("%04d-W%02d", day.year,
                              static_cast<int>(ordinal / 7 + 1));
  }
  base::Time::FromMillisecondsSinceUnixEpoch(value).UTCExplode(&day);
  if (type == ui::TEXT_INPUT_TYPE_DATE) {
    return base::StringPrintf("%04d-%02d-%02d", day.year, day.month,
                              day.day_of_month);
  }
  return base::StringPrintf("%04d-%02d-%02dT%02d:%02d", day.year, day.month,
                            day.day_of_month, day.hour, day.minute);
}

// NaN when `text` is not a value of that type.
double DateTimeFromShell(ui::TextInputType type, const std::string& text) {
  const double invalid = std::numeric_limits<double>::quiet_NaN();
  int year = 0, month = 1, day = 1, hour = 0, minute = 0, second = 0, week = 0;
  switch (type) {
    case ui::TEXT_INPUT_TYPE_MONTH:
      if (sscanf(text.c_str(), "%d-%d", &year, &month) != 2 || month < 1 ||
          month > 12) {
        return invalid;
      }
      return (year - 1970) * 12.0 + (month - 1);
    case ui::TEXT_INPUT_TYPE_TIME:
      if (sscanf(text.c_str(), "%d:%d:%d", &hour, &minute, &second) < 2) {
        return invalid;
      }
      return ((hour * 60.0 + minute) * 60.0 + second) * 1000.0;
    case ui::TEXT_INPUT_TYPE_WEEK: {
      if (sscanf(text.c_str(), "%d-W%d", &year, &week) != 2 || week < 1 ||
          week > 53) {
        return invalid;
      }
      // Week 1 is the one with January 4th in it.
      base::Time::Exploded jan4 = {};
      jan4.year = year;
      jan4.month = 1;
      jan4.day_of_month = 4;
      base::Time time;
      if (!base::Time::FromUTCExploded(jan4, &time)) {
        return invalid;
      }
      base::Time::Exploded exploded;
      time.UTCExplode(&exploded);
      const int iso_weekday = exploded.day_of_week == 0 ? 7 : exploded.day_of_week;
      return static_cast<double>(time.InMillisecondsSinceUnixEpoch()) +
             static_cast<double>((week - 1) * 7 - (iso_weekday - 1)) *
                 kMsPerDay;
    }
    case ui::TEXT_INPUT_TYPE_DATE:
      if (sscanf(text.c_str(), "%d-%d-%d", &year, &month, &day) != 3) {
        return invalid;
      }
      break;
    default:
      if (sscanf(text.c_str(), "%d-%d-%dT%d:%d", &year, &month, &day, &hour,
                 &minute) != 5) {
        return invalid;
      }
      break;
  }
  base::Time::Exploded exploded = {};
  exploded.year = year;
  exploded.month = month;
  exploded.day_of_month = day;
  exploded.hour = hour;
  exploded.minute = minute;
  base::Time time;
  if (!base::Time::FromUTCExploded(exploded, &time)) {
    return invalid;
  }
  return static_cast<double>(time.InMillisecondsSinceUnixEpoch());
}

class ShellDateTimeChooser;

std::map<int, base::WeakPtr<ShellDateTimeChooser>>& DateTimePickerRequests() {
  static base::NoDestructor<std::map<int, base::WeakPtr<ShellDateTimeChooser>>>
      requests;
  return *requests;
}

int NextShellPickerRequestId() {
  static int next = 1;
  return next++;
}

// One per document that opened a picker. Answers the page when the shell
// sends dateTimePickerResult; a second open before that cancels the first.
class ShellDateTimeChooser
    : public content::DocumentService<blink::mojom::DateTimeChooser> {
 public:
  ShellDateTimeChooser(
      content::RenderFrameHost& frame,
      mojo::PendingReceiver<blink::mojom::DateTimeChooser> receiver,
      base::SelfDeletingPassKey key)
      : DocumentService(frame, std::move(receiver), key) {}


  void OpenDateTimeDialog(blink::mojom::DateTimeDialogValuePtr value,
                          OpenDateTimeDialogCallback callback) override {
    Finish(false, 0);
    const char* type_name = DateTimeTypeName(value->dialog_type);
    content::WebContents* contents =
        content::WebContents::FromRenderFrameHost(&render_frame_host());
    BrowserWindowInterface* browser =
        contents ? FindBrowserForWebContents(contents) : nullptr;
    if (!type_name || !browser) {
      std::move(callback).Run(false, 0);
      return;
    }
    type_ = value->dialog_type;
    callback_ = std::move(callback);
    request_id_ = NextShellPickerRequestId();
    DateTimePickerRequests()[request_id_] = weak_factory_.GetWeakPtr();
    ++g_open_shell_pickers;

    base::DictValue event;
    event.Set("event", "dateTimePickerRequested");
    event.Set("requestId", request_id_);
    event.Set("inputType", type_name);
    event.Set("value", DateTimeToShell(type_, value->dialog_value));
    event.Set("min", DateTimeToShell(type_, value->minimum));
    event.Set("max", DateTimeToShell(type_, value->maximum));
    DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
  }

  // The page closed the picker itself (the input lost focus or went away).
  void CloseDateTimeDialog() override {
    const int request_id = request_id_;
    Finish(false, 0);
    if (request_id) {
      base::DictValue event;
      event.Set("event", "dateTimePickerClosed");
      event.Set("requestId", request_id);
      DispatchRuntimeEvent(std::move(event));
    }
  }

  void Complete(const base::DictValue& command) {
    if (command.FindBool("canceled").value_or(false)) {
      Finish(false, 0);
      return;
    }
    const std::string* text = command.FindString("value");
    if (!text) {
      Finish(false, 0);
      return;
    }
    // An empty value clears the input, as the clear button of Android's
    // picker does; NaN is how Blink spells that.
    const double value = text->empty()
                             ? std::numeric_limits<double>::quiet_NaN()
                             : DateTimeFromShell(type_, *text);
    if (!text->empty() && std::isnan(value)) {
      LOG(WARNING) << "OHOS date picker returned an unreadable value " << *text;
      Finish(false, 0);
      return;
    }
    Finish(true, value);
  }

 private:
  ~ShellDateTimeChooser() override { Finish(false, 0); }

  void Finish(bool success, double value) {
    if (request_id_) {
      DateTimePickerRequests().erase(request_id_);
      request_id_ = 0;
      --g_open_shell_pickers;
    }
    if (callback_) {
      std::move(callback_).Run(success, value);
    }
  }

  ui::TextInputType type_ = ui::TEXT_INPUT_TYPE_NONE;
  int request_id_ = 0;
  OpenDateTimeDialogCallback callback_;
  base::WeakPtrFactory<ShellDateTimeChooser> weak_factory_{this};
};

// --- <select> popups. --------------------------------------------------------

const char* MenuItemTypeShellName(blink::mojom::MenuItem::Type type) {
  switch (type) {
    case blink::mojom::MenuItem::Type::kOption:
    case blink::mojom::MenuItem::Type::kCheckableOption:
      return "option";
    case blink::mojom::MenuItem::Type::kGroup:
      return "group";
    case blink::mojom::MenuItem::Type::kSeparator:
      return "separator";
    case blink::mojom::MenuItem::Type::kSubMenu:
      return "group";
  }
  return "option";
}

std::map<int, mojo::Remote<blink::mojom::PopupMenuClient>>&
SelectPopupRequests() {
  static base::NoDestructor<
      std::map<int, mojo::Remote<blink::mojom::PopupMenuClient>>>
      requests;
  return *requests;
}

}  // namespace

void BindAuraShellDateTimeChooser(
    content::RenderFrameHost* frame,
    mojo::PendingReceiver<blink::mojom::DateTimeChooser> receiver) {
  // DocumentService owns itself and goes with the document.
  base::MakeSelfDeleting<ShellDateTimeChooser>(*frame, std::move(receiver));
}

void CompleteShellDateTimePicker(const base::DictValue& command) {
  const std::optional<int> request_id = command.FindInt("requestId");
  if (!request_id) {
    return;
  }
  auto it = DateTimePickerRequests().find(*request_id);
  if (it == DateTimePickerRequests().end() || !it->second) {
    return;
  }
  it->second->Complete(command);
}

void ShowShellSelectPopup(
    content::RenderFrameHost* frame,
    mojo::PendingRemote<blink::mojom::PopupMenuClient> client,
    int32_t selected_item,
    std::vector<blink::mojom::MenuItemPtr> items,
    bool allow_multiple_selection) {
  mojo::Remote<blink::mojom::PopupMenuClient> remote(std::move(client));
  content::WebContents* contents =
      content::WebContents::FromRenderFrameHost(frame);
  BrowserWindowInterface* browser =
      contents ? FindBrowserForWebContents(contents) : nullptr;
  if (!browser) {
    remote->DidCancel();
    return;
  }
  const int request_id = NextShellPickerRequestId();
  // The page took the menu back (the <select> went away or lost focus).
  remote.set_disconnect_handler(base::BindOnce(
      [](int request_id) {
        if (SelectPopupRequests().erase(request_id)) {
          --g_open_shell_pickers;
          base::DictValue event;
          event.Set("event", "selectPopupClosed");
          event.Set("requestId", request_id);
          DispatchRuntimeEvent(std::move(event));
        }
      },
      request_id));
  SelectPopupRequests()[request_id] = std::move(remote);
  ++g_open_shell_pickers;

  base::ListValue list;
  for (const blink::mojom::MenuItemPtr& item : items) {
    base::DictValue entry;
    entry.Set("label", item->label.value_or(std::string()));
    entry.Set("type", MenuItemTypeShellName(item->type));
    entry.Set("enabled", item->enabled);
    entry.Set("checked", item->checked);
    list.Append(std::move(entry));
  }
  base::DictValue event;
  event.Set("event", "selectPopupRequested");
  event.Set("requestId", request_id);
  event.Set("selectedIndex", selected_item);
  event.Set("multiple", allow_multiple_selection);
  event.Set("options", std::move(list));
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

using ContactsPickerDone = base::OnceCallback<void(
    std::optional<std::vector<blink::mojom::ContactInfoPtr>>)>;

std::map<int, ContactsPickerDone>& ContactsPickerRequests() {
  static base::NoDestructor<std::map<int, ContactsPickerDone>> requests;
  return *requests;
}

void ShowShellContactsPicker(content::RenderFrameHost* frame,
                             bool multiple,
                             bool include_names,
                             bool include_emails,
                             bool include_tel,
                             bool include_addresses,
                             bool include_icons,
                             ContactsPickerDone done) {
  content::WebContents* contents =
      content::WebContents::FromRenderFrameHost(frame);
  BrowserWindowInterface* browser =
      contents ? FindBrowserForWebContents(contents) : nullptr;
  if (!browser) {
    std::move(done).Run(std::nullopt);
    return;
  }
  const int request_id = NextShellPickerRequestId();
  ContactsPickerRequests()[request_id] = std::move(done);
  ++g_open_shell_pickers;

  base::ListValue properties;
  if (include_names) {
    properties.Append("name");
  }
  if (include_emails) {
    properties.Append("email");
  }
  if (include_tel) {
    properties.Append("tel");
  }
  if (include_addresses) {
    properties.Append("address");
  }
  if (include_icons) {
    properties.Append("icon");
  }
  base::DictValue event;
  event.Set("event", "contactsPickerRequested");
  event.Set("requestId", request_id);
  event.Set("multiple", multiple);
  event.Set("properties", std::move(properties));
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

std::optional<std::vector<std::string>> ReadStrings(const base::DictValue& dict,
                                                     std::string_view key) {
  const base::ListValue* list = dict.FindList(key);
  if (!list) {
    return std::nullopt;
  }
  std::vector<std::string> out;
  for (const base::Value& value : *list) {
    if (value.is_string() && !value.GetString().empty()) {
      out.push_back(value.GetString());
    }
  }
  return out;
}

// contactsPickerResult { requestId, contacts: [{ name, email, tel, address }]
// | canceled }. Each property is a list of strings; an address is one line
// of text, which goes into PaymentAddress.address_line.
void CompleteShellContactsPicker(const base::DictValue& command) {
  const std::optional<int> request_id = command.FindInt("requestId");
  if (!request_id) {
    return;
  }
  auto it = ContactsPickerRequests().find(*request_id);
  if (it == ContactsPickerRequests().end()) {
    return;
  }
  ContactsPickerDone done = std::move(it->second);
  ContactsPickerRequests().erase(it);
  --g_open_shell_pickers;
  std::vector<blink::mojom::ContactInfoPtr> contacts;
  if (const base::ListValue* list = command.FindList("contacts")) {
    for (const base::Value& value : *list) {
      if (!value.is_dict()) {
        continue;
      }
      const base::DictValue& entry = value.GetDict();
      auto contact = blink::mojom::ContactInfo::New();
      contact->name = ReadStrings(entry, "name");
      contact->email = ReadStrings(entry, "email");
      contact->tel = ReadStrings(entry, "tel");
      if (std::optional<std::vector<std::string>> lines =
              ReadStrings(entry, "address")) {
        std::vector<payments::mojom::PaymentAddressPtr> addresses;
        for (const std::string& line : *lines) {
          auto address = payments::mojom::PaymentAddress::New();
          address->address_line.push_back(line);
          addresses.push_back(std::move(address));
        }
        contact->address = std::move(addresses);
      }
      contacts.push_back(std::move(contact));
    }
  }
  // Cancelled is an empty list, as the API defines it; only a picker that
  // could not be shown is nullopt.
  std::move(done).Run(std::move(contacts));
}

// --- Installed web apps on the home screen. ---------------------------------
//
// HarmonyOS lets an app put no icon of its own on the home screen; the shell
// offers a service card per web app instead. It asks for the app's icon as a
// file it can show (exportWebAppIcon), and launches the app when the card is
// tapped (launchWebApp).

web_app::WebAppProvider* ShellWebAppProvider() {
  BrowserWindowInterface* browser = GetActiveBrowser();
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  if (!profile && g_browser_process && g_browser_process->profile_manager()) {
    profile = g_browser_process->profile_manager()->GetLastUsedProfileIfLoaded();
  }
  return profile ? web_app::WebAppProvider::GetForWebApps(
                       profile->GetOriginalProfile())
                 : nullptr;
}

// launchWebApp { appId }: opens the app in its own window, as its icon does
// on other platforms.
void LaunchShellWebApp(const base::DictValue& command) {
  const std::string* app_id = command.FindString("appId");
  web_app::WebAppProvider* provider = ShellWebAppProvider();
  // A card tapped while the app was closed asks before the web app registry
  // has loaded from disk; every app looks uninstalled until it has.
  if (app_id && provider && !provider->on_registry_ready().is_signaled()) {
    provider->on_registry_ready().Post(
        FROM_HERE, base::BindOnce(
                       [](base::DictValue command) {
                         LaunchShellWebApp(command);
                       },
                       command.Clone()));
    return;
  }
  if (!app_id || !provider ||
      !provider->registrar_unsafe().IsInstallState(
          *app_id, {web_app::proto::INSTALLED_WITH_OS_INTEGRATION,
                    web_app::proto::INSTALLED_WITHOUT_OS_INTEGRATION})) {
    LOG(WARNING) << "OHOS launchWebApp: no installed app "
                 << (app_id ? *app_id : std::string());
    return;
  }
  provider->scheduler().LaunchApp(
      *app_id, std::nullopt,
      base::BindOnce([](base::WeakPtr<BrowserWindowInterface> browser,
                        base::WeakPtr<content::WebContents>,
                        apps::LaunchContainer) {
        // The initial Show can precede browser registration. Replay only the
        // exact window returned by this launch if it still needs a surface.
        if (IsWebAppBrowser(browser.get())) {
          ui::ReplayOhosAuxiliaryWindowState(GetBrowserWidget(browser.get()));
        }
      }),
      apps::LaunchSource::kFromOtherApp);
}

// getWebApps { requestId } -> webApps { requestId, apps: [{ appId, title,
// startUrl, canUninstall }] }: the web apps installed on this device, by
// title. Waits for the registry, as launchWebApp does.
void ListShellWebApps(gfx::AcceleratedWidget widget,
                      const base::DictValue& command) {
  web_app::WebAppProvider* provider = ShellWebAppProvider();
  if (provider && !provider->on_registry_ready().is_signaled()) {
    provider->on_registry_ready().Post(
        FROM_HERE, base::BindOnce(
                       [](gfx::AcceleratedWidget widget,
                          base::DictValue command) {
                         ListShellWebApps(widget, command);
                       },
                       widget, command.Clone()));
    return;
  }
  struct Entry {
    std::string app_id;
    std::string title;
    std::string start_url;
    bool can_uninstall;
  };
  std::vector<Entry> entries;
  if (provider) {
    const web_app::WebAppRegistrar& registrar = provider->registrar_unsafe();
    for (const webapps::AppId& app_id : registrar.GetAppIds()) {
      if (!registrar.IsInstallState(
              app_id, {web_app::proto::INSTALLED_WITH_OS_INTEGRATION,
                       web_app::proto::INSTALLED_WITHOUT_OS_INTEGRATION})) {
        continue;
      }
      entries.push_back({app_id, registrar.GetAppShortName(app_id),
                         registrar.GetAppStartUrl(app_id).spec(),
                         registrar.CanUserUninstallWebApp(app_id)});
    }
  }
  std::ranges::sort(entries, {}, &Entry::title);
  base::ListValue apps;
  for (const Entry& entry : entries) {
    base::DictValue app;
    app.Set("appId", entry.app_id);
    app.Set("title", entry.title);
    app.Set("startUrl", entry.start_url);
    app.Set("canUninstall", entry.can_uninstall);
    apps.Append(std::move(app));
  }
  base::DictValue event;
  event.Set("event", "webApps");
  event.Set("requestId", ReadRequestId(command));
  event.Set("apps", std::move(apps));
  DispatchRuntimeEvent(widget, std::move(event));
}

// uninstallWebApp { appId } -> webAppUninstalled { appId, ok }. Removes what
// the user installed; an app a policy or the system put there stays.
void UninstallShellWebApp(gfx::AcceleratedWidget widget,
                          const base::DictValue& command) {
  const std::string* app_id = command.FindString("appId");
  web_app::WebAppProvider* provider = ShellWebAppProvider();
  auto reply = [](gfx::AcceleratedWidget widget, std::string app_id, bool ok) {
    base::DictValue event;
    event.Set("event", "webAppUninstalled");
    event.Set("appId", app_id);
    event.Set("ok", ok);
    DispatchRuntimeEvent(widget, std::move(event));
  };
  if (!app_id || !provider || !provider->on_registry_ready().is_signaled() ||
      !provider->registrar_unsafe().CanUserUninstallWebApp(*app_id)) {
    reply(widget, app_id ? *app_id : std::string(), false);
    return;
  }
  provider->scheduler().RemoveUserUninstallableManagements(
      *app_id, webapps::WebappUninstallSource::kAppManagement,
      base::BindOnce(
          [](decltype(reply) reply, gfx::AcceleratedWidget widget,
             std::string app_id, webapps::UninstallResultCode code) {
            reply(widget, app_id, webapps::UninstallSucceeded(code));
          },
          reply, widget, *app_id));
}

// exportWebAppIcon { requestId, appId, directory } -> webAppIcon { requestId,
// appId, title, path }. The icon is written as <directory>/<appId>.png at
// 192 px or the next size up; path is empty when there was none.
void ExportShellWebAppIcon(gfx::AcceleratedWidget widget,
                           const base::DictValue& command) {
  const int request_id = ReadRequestId(command);
  const std::string* app_id = command.FindString("appId");
  const std::string* directory = command.FindString("directory");
  web_app::WebAppProvider* provider = ShellWebAppProvider();
  auto reply = [](gfx::AcceleratedWidget widget, int request_id,
                  std::string app_id, std::string title, std::string path) {
    base::DictValue event;
    event.Set("event", "webAppIcon");
    event.Set("requestId", request_id);
    event.Set("appId", app_id);
    event.Set("title", title);
    event.Set("path", path);
    DispatchRuntimeEvent(widget, std::move(event));
  };
  if (!app_id || !directory || directory->empty() || !provider) {
    reply(widget, request_id, app_id ? *app_id : std::string(), std::string(),
          std::string());
    return;
  }
  const std::string title =
      provider->registrar_unsafe().GetAppShortName(*app_id);
  const base::FilePath path =
      base::FilePath(*directory).AppendASCII(*app_id + ".png");
  provider->icon_manager().ReadSmallestIcon(
      *app_id, {web_app::IconPurpose::ANY, web_app::IconPurpose::MASKABLE}, 192,
      base::BindOnce(
          [](decltype(reply) reply, gfx::AcceleratedWidget widget,
             int request_id, std::string app_id, std::string title,
             base::FilePath path, web_app::IconPurpose, SkBitmap bitmap) {
            if (bitmap.drawsNothing()) {
              reply(widget, request_id, app_id, title, std::string());
              return;
            }
            base::ThreadPool::PostTaskAndReplyWithResult(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](SkBitmap bitmap, base::FilePath path) {
                      std::optional<std::vector<uint8_t>> png =
                          gfx::PNGCodec::EncodeBGRASkBitmap(
                              bitmap, /*discard_transparency=*/false);
                      return png && base::CreateDirectory(path.DirName()) &&
                             base::WriteFile(path, *png);
                    },
                    std::move(bitmap), path),
                base::BindOnce(
                    [](decltype(reply) reply, gfx::AcceleratedWidget widget,
                       int request_id, std::string app_id, std::string title,
                       base::FilePath path, bool written) {
                      reply(widget, request_id, app_id, title,
                            written ? path.value() : std::string());
                    },
                    reply, widget, request_id, app_id, title, path));
          },
          reply, widget, request_id, *app_id, title, path));
}

// --- Web NFC. ------------------------------------------------------------------
//
// The page's NDEF records travel to and from the shell as JSON:
//   { recordType, mediaType?, id?, encoding?, lang?, data: base64,
//     records?: [ ...the same, for a record that holds a message ] }
// recordType is the Web NFC one ("text", "url", "mime", "absolute-url",
// "smart-poster", "empty", "unknown", "example.com:type", ":local"); the shell
// turns them into NDEF bytes and back.

namespace {

constexpr int kMaxNdefNesting = 4;

device::mojom::NDEFRecordTypeCategory NdefCategoryOf(
    const std::string& record_type) {
  if (!record_type.empty() && record_type[0] == ':') {
    return device::mojom::NDEFRecordTypeCategory::kLocal;
  }
  if (record_type.find(':') != std::string::npos) {
    return device::mojom::NDEFRecordTypeCategory::kExternal;
  }
  return device::mojom::NDEFRecordTypeCategory::kStandardized;
}

base::DictValue NdefRecordToShell(const device::mojom::NDEFRecord& record) {
  base::DictValue out;
  out.Set("recordType", record.record_type);
  if (record.media_type) {
    out.Set("mediaType", *record.media_type);
  }
  if (record.id) {
    out.Set("id", *record.id);
  }
  if (record.encoding) {
    out.Set("encoding", *record.encoding);
  }
  if (record.lang) {
    out.Set("lang", *record.lang);
  }
  out.Set("data", base::Base64Encode(record.data));
  if (record.payload_message) {
    base::ListValue records;
    for (const auto& inner : record.payload_message->data) {
      records.Append(NdefRecordToShell(*inner));
    }
    out.Set("records", std::move(records));
  }
  return out;
}

// Null when the record is not usable (no type, bad base64, too deep).
device::mojom::NDEFMessagePtr NdefMessageFromShell(const base::ListValue& list,
                                                   int depth);

device::mojom::NDEFRecordPtr NdefRecordFromShell(const base::DictValue& dict,
                                                 int depth) {
  const std::string* record_type = dict.FindString("recordType");
  if (!record_type || record_type->empty()) {
    return nullptr;
  }
  auto record = device::mojom::NDEFRecord::New();
  record->record_type = *record_type;
  record->category = NdefCategoryOf(*record_type);
  if (const std::string* value = dict.FindString("mediaType")) {
    record->media_type = *value;
  }
  if (const std::string* value = dict.FindString("id")) {
    record->id = *value;
  }
  if (const std::string* value = dict.FindString("encoding")) {
    record->encoding = *value;
  }
  if (const std::string* value = dict.FindString("lang")) {
    record->lang = *value;
  }
  if (const std::string* data = dict.FindString("data")) {
    std::optional<std::vector<uint8_t>> bytes = base::Base64Decode(*data);
    if (!bytes) {
      return nullptr;
    }
    record->data = std::move(*bytes);
  }
  if (const base::ListValue* records = dict.FindList("records")) {
    if (depth >= kMaxNdefNesting) {
      return nullptr;
    }
    record->payload_message = NdefMessageFromShell(*records, depth + 1);
    if (!record->payload_message) {
      return nullptr;
    }
  }
  return record;
}

device::mojom::NDEFMessagePtr NdefMessageFromShell(const base::ListValue& list,
                                                   int depth) {
  auto message = device::mojom::NDEFMessage::New();
  for (const base::Value& value : list) {
    if (!value.is_dict()) {
      return nullptr;
    }
    device::mojom::NDEFRecordPtr record =
        NdefRecordFromShell(value.GetDict(), depth);
    if (!record) {
      return nullptr;
    }
    message->data.push_back(std::move(record));
  }
  return message;
}

device::mojom::NDEFErrorPtr NdefErrorFromShell(const base::DictValue& command) {
  using Type = device::mojom::NDEFErrorType;
  static constexpr std::pair<std::string_view, Type> kTypes[] = {
      {"notAllowed", Type::NOT_ALLOWED},
      {"notSupported", Type::NOT_SUPPORTED},
      {"notReadable", Type::NOT_READABLE},
      {"invalidMessage", Type::INVALID_MESSAGE},
      {"operationCancelled", Type::OPERATION_CANCELLED},
      {"ioError", Type::IO_ERROR},
  };
  const std::string* name = command.FindString("errorType");
  Type type = Type::IO_ERROR;
  if (name) {
    const auto found = std::ranges::find(
        kTypes, *name, &std::pair<std::string_view, Type>::first);
    if (found != std::ranges::end(kTypes)) {
      type = found->second;
    }
  }
  const std::string* message = command.FindString("message");
  return device::mojom::NDEFError::New(type, message ? *message : std::string());
}

class ShellNfc;

std::map<int, base::WeakPtr<ShellNfc>>& ShellNfcSessions() {
  static base::NoDestructor<std::map<int, base::WeakPtr<ShellNfc>>> sessions;
  return *sessions;
}

// One per document that uses NDEFReader. Scanning runs while the page has a
// watch; a write or makeReadOnly waits for the shell's answer.
class ShellNfc : public content::DocumentService<device::mojom::NFC> {
 public:
  ShellNfc(content::RenderFrameHost& frame,
           mojo::PendingReceiver<device::mojom::NFC> receiver,
           base::SelfDeletingPassKey key)
      : DocumentService(frame, std::move(receiver), key),
        session_id_(NextShellPickerRequestId()) {
    ShellNfcSessions()[session_id_] = weak_factory_.GetWeakPtr();
  }


  // device::mojom::NFC:
  void SetClient(mojo::PendingRemote<device::mojom::NFCClient> client) override {
    client_.reset();
    client_.Bind(std::move(client));
  }

  void Push(device::mojom::NDEFMessagePtr message,
            device::mojom::NDEFWriteOptionsPtr options,
            PushCallback callback) override {
    // A new write replaces the one still waiting for a tag, as on Android.
    FinishWrite(device::mojom::NDEFError::New(
        device::mojom::NDEFErrorType::OPERATION_CANCELLED,
        "Push is cancelled due to a new push request."));
    push_callback_ = std::move(callback);
    base::ListValue records;
    for (const auto& record : message->data) {
      records.Append(NdefRecordToShell(*record));
    }
    base::DictValue event;
    event.Set("ndefRecords", std::move(records));
    event.Set("overwrite", options ? options->overwrite : true);
    Dispatch("nfcWrite", std::move(event));
  }

  void CancelPush() override {
    if (push_callback_) {
      FinishWrite(Cancelled());
      Dispatch("nfcWriteCancel", base::DictValue());
    }
  }

  void MakeReadOnly(MakeReadOnlyCallback callback) override {
    FinishReadOnly(device::mojom::NDEFError::New(
        device::mojom::NDEFErrorType::OPERATION_CANCELLED,
        "Make read-only is cancelled due to a new request."));
    read_only_callback_ = std::move(callback);
    Dispatch("nfcMakeReadOnly", base::DictValue());
  }

  void CancelMakeReadOnly() override {
    if (read_only_callback_) {
      FinishReadOnly(Cancelled());
      Dispatch("nfcWriteCancel", base::DictValue());
    }
  }

  // A scan answers once the shell has asked the reader and started reading
  // (nfcScanStarted), so a refusal rejects the page's scan() rather than
  // arriving later as a reading error.
  void Watch(uint32_t id, WatchCallback callback) override {
    const bool first = watch_ids_.empty();
    watch_ids_.insert(id);
    if (scan_started_) {
      std::move(callback).Run(nullptr);
      return;
    }
    pending_watches_.push_back(std::move(callback));
    if (first) {
      Dispatch("nfcScanStart", base::DictValue());
    }
  }

  void CancelWatch(uint32_t id) override {
    if (watch_ids_.erase(id) && watch_ids_.empty()) {
      scan_started_ = false;
      FinishWatches(Cancelled());
      Dispatch("nfcScanStop", base::DictValue());
    }
  }

  void OnScanStarted(const base::DictValue& command) {
    if (pending_watches_.empty()) {
      return;
    }
    if (command.FindString("errorType")) {
      // Nothing is reading: forget the watches, as Android does on failure.
      watch_ids_.clear();
      FinishWatches(NdefErrorFromShell(command));
      return;
    }
    scan_started_ = true;
    FinishWatches(nullptr);
  }

  // From the shell.
  void OnTagRead(const base::DictValue& command) {
    if (watch_ids_.empty() || !client_) {
      return;
    }
    const base::ListValue* records = command.FindList("ndefRecords");
    device::mojom::NDEFMessagePtr message =
        records ? NdefMessageFromShell(*records, 0)
                : device::mojom::NDEFMessage::New();
    if (!message) {
      client_->OnError(device::mojom::NDEFError::New(
          device::mojom::NDEFErrorType::INVALID_MESSAGE,
          "The tag's NDEF message could not be read."));
      return;
    }
    const std::string* serial = command.FindString("serialNumber");
    client_->OnWatch(std::vector<uint32_t>(watch_ids_.begin(), watch_ids_.end()),
                     serial ? std::optional<std::string>(*serial)
                            : std::nullopt,
                     std::move(message));
  }

  void OnWriteResult(const base::DictValue& command) {
    device::mojom::NDEFErrorPtr error =
        command.FindString("errorType") ? NdefErrorFromShell(command)
                                        : nullptr;
    const std::string* kind = command.FindString("nfcOperation");
    if (kind && *kind == "makeReadOnly") {
      FinishReadOnly(std::move(error));
    } else {
      FinishWrite(std::move(error));
    }
  }

  void OnError(const base::DictValue& command) {
    if (client_) {
      client_->OnError(NdefErrorFromShell(command));
    }
  }

 private:
  ~ShellNfc() override {
    ShellNfcSessions().erase(session_id_);
    if (!watch_ids_.empty()) {
      Dispatch("nfcScanStop", base::DictValue());
    }
    FinishWatches(Cancelled());
    FinishWrite(Cancelled());
    FinishReadOnly(Cancelled());
  }

  static device::mojom::NDEFErrorPtr Cancelled() {
    return device::mojom::NDEFError::New(
        device::mojom::NDEFErrorType::OPERATION_CANCELLED,
        "The NFC operation was cancelled.");
  }

  void FinishWatches(device::mojom::NDEFErrorPtr error) {
    std::vector<WatchCallback> callbacks = std::move(pending_watches_);
    pending_watches_.clear();
    for (WatchCallback& callback : callbacks) {
      std::move(callback).Run(error ? error.Clone() : nullptr);
    }
  }

  void FinishWrite(device::mojom::NDEFErrorPtr error) {
    if (push_callback_) {
      std::move(push_callback_).Run(std::move(error));
    }
  }

  void FinishReadOnly(device::mojom::NDEFErrorPtr error) {
    if (read_only_callback_) {
      std::move(read_only_callback_).Run(std::move(error));
    }
  }

  void Dispatch(const char* name, base::DictValue event) {
    event.Set("event", name);
    event.Set("requestId", session_id_);
    event.Set("origin", render_frame_host().GetLastCommittedOrigin().Serialize());
    content::WebContents* contents =
        content::WebContents::FromRenderFrameHost(&render_frame_host());
    BrowserWindowInterface* browser =
        contents ? FindBrowserForWebContents(contents) : nullptr;
    DispatchRuntimeEvent(
        browser ? GetBrowserWidget(browser) : gfx::kNullAcceleratedWidget,
        std::move(event));
  }

  const int session_id_;
  mojo::Remote<device::mojom::NFCClient> client_;
  std::set<uint32_t> watch_ids_;
  bool scan_started_ = false;
  std::vector<WatchCallback> pending_watches_;
  PushCallback push_callback_;
  MakeReadOnlyCallback read_only_callback_;
  base::WeakPtrFactory<ShellNfc> weak_factory_{this};
};

}  // namespace

void BindAuraShellNfc(content::RenderFrameHost* frame,
                      mojo::PendingReceiver<device::mojom::NFC> receiver) {
  // DocumentService owns itself and goes with the document.
  base::MakeSelfDeleting<ShellNfc>(*frame, std::move(receiver));
}

// nfcScanStarted { requestId, errorType?, message? } / nfcTagRead {
// requestId, serialNumber?, ndefRecords } / nfcWriteResult {
// requestId, nfcOperation: "push" | "makeReadOnly", errorType?, message? } /
// nfcError { requestId, errorType, message }.
void ForwardShellNfcCommand(std::string_view name,
                            const base::DictValue& command) {
  const std::optional<int> request_id = command.FindInt("requestId");
  if (!request_id) {
    return;
  }
  auto it = ShellNfcSessions().find(*request_id);
  if (it == ShellNfcSessions().end() || !it->second) {
    return;
  }
  if (name == "nfcScanStarted") {
    it->second->OnScanStarted(command);
  } else if (name == "nfcTagRead") {
    it->second->OnTagRead(command);
  } else if (name == "nfcWriteResult") {
    it->second->OnWriteResult(command);
  } else {
    it->second->OnError(command);
  }
}

// --- Speech recognition. -----------------------------------------------------

void StartShellSpeechRecognition(int session_id,
                                 content::GlobalRenderFrameHostId frame,
                                 const std::string& language,
                                 bool continuous,
                                 bool interim_results) {
  content::RenderFrameHost* host = content::RenderFrameHost::FromID(frame);
  content::WebContents* contents =
      host ? content::WebContents::FromRenderFrameHost(host) : nullptr;
  BrowserWindowInterface* browser =
      contents ? FindBrowserForWebContents(contents) : nullptr;
  if (!browser) {
    content::OnOhosSpeechRecognitionEvent(
        session_id, content::OhosSpeechEvent::kError, std::u16string(), false,
        0,
        static_cast<int>(media::mojom::SpeechRecognitionErrorCode::kAborted));
    content::OnOhosSpeechRecognitionEvent(session_id,
                                          content::OhosSpeechEvent::kEnd,
                                          std::u16string(), false, 0, 0);
    return;
  }
  base::DictValue event;
  event.Set("event", "speechRecognitionRequested");
  event.Set("requestId", session_id);
  event.Set("language", language);
  event.Set("continuous", continuous);
  event.Set("interimResults", interim_results);
  DispatchRuntimeEvent(GetBrowserWidget(browser), std::move(event));
}

// speechRecognitionEvent { requestId, speechEvent, transcript?, isFinal?,
// confidence?, error? } -- speechEvent is audioStart, soundStart, soundEnd,
// audioEnd, result, error or end; error is the Web Speech error name.
void ForwardShellSpeechEvent(const base::DictValue& command) {
  const std::optional<int> request_id = command.FindInt("requestId");
  const std::string* type = command.FindString("speechEvent");
  if (!request_id || !type) {
    return;
  }
  using Event = content::OhosSpeechEvent;
  using Code = media::mojom::SpeechRecognitionErrorCode;
  static constexpr std::pair<std::string_view, Event> kEvents[] = {
      {"audioStart", Event::kAudioStart}, {"soundStart", Event::kSoundStart},
      {"soundEnd", Event::kSoundEnd},     {"audioEnd", Event::kAudioEnd},
      {"result", Event::kResult},         {"error", Event::kError},
      {"end", Event::kEnd},
  };
  static constexpr std::pair<std::string_view, Code> kErrors[] = {
      {"no-speech", Code::kNoSpeech},
      {"aborted", Code::kAborted},
      {"audio-capture", Code::kAudioCapture},
      {"network", Code::kNetwork},
      {"not-allowed", Code::kNotAllowed},
      {"service-not-allowed", Code::kServiceNotAllowed},
      {"language-not-supported", Code::kLanguageNotSupported},
      {"no-match", Code::kNoMatch},
  };
  const auto event = std::ranges::find(
      kEvents, *type, &std::pair<std::string_view, Event>::first);
  if (event == std::ranges::end(kEvents)) {
    return;
  }
  int error_code = static_cast<int>(Code::kAborted);
  if (const std::string* error = command.FindString("error")) {
    const auto found = std::ranges::find(
        kErrors, *error, &std::pair<std::string_view, Code>::first);
    if (found != std::ranges::end(kErrors)) {
      error_code = static_cast<int>(found->second);
    }
  }
  const std::string* transcript = command.FindString("transcript");
  content::OnOhosSpeechRecognitionEvent(
      *request_id, event->second,
      transcript ? base::UTF8ToUTF16(*transcript) : std::u16string(),
      command.FindBool("isFinal").value_or(false),
      command.FindDouble("confidence").value_or(1.0), error_code);
}

void CompleteShellSelectPopup(const base::DictValue& command) {
  const std::optional<int> request_id = command.FindInt("requestId");
  if (!request_id) {
    return;
  }
  auto it = SelectPopupRequests().find(*request_id);
  if (it == SelectPopupRequests().end()) {
    return;
  }
  mojo::Remote<blink::mojom::PopupMenuClient> remote = std::move(it->second);
  SelectPopupRequests().erase(it);
  --g_open_shell_pickers;
  const base::ListValue* indices = command.FindList("indices");
  if (command.FindBool("canceled").value_or(false) || !indices) {
    remote->DidCancel();
    return;
  }
  std::vector<int32_t> chosen;
  for (const base::Value& index : *indices) {
    if (index.is_int()) {
      chosen.push_back(index.GetInt());
    }
  }
  remote->DidAcceptIndices(chosen);
}

}  // namespace chrome::ohos
