// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/ui/ohos/shell_page_position_ohos.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/string_escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/ohos/aura_shell_runtime_bridge.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "components/sessions/content/session_tab_helper.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "url/gurl.h"

namespace chrome::ohos {

namespace {

// Long enough that a flick's momentum has run out and the reader has settled,
// short enough that it is still the position they are looking at when the
// system asks where they are.
constexpr base::TimeDelta kScrollSettleDelay = base::Milliseconds(300);

// If the page never finishes loading -- a video stream, an advert that hangs
// -- the position is restored anyway rather than never.
constexpr base::TimeDelta kRestoreFallbackDelay = base::Seconds(4);

// A moment later than the load event, so pages that fill in their content
// from script have laid out before their scrollability is judged. Reading
// too early reported a normal feed as "cannot scroll" and pinned its bar.
constexpr base::TimeDelta kLoadProbeDelay = base::Milliseconds(600);

// Both numbers the shell needs, in CSS pixels, read from the document rather
// than from the compositor: the compositor's copy of the scroll offset is
// marked "only sent during tests" and its document size is compiled in for
// Android and iOS only.
//
// scrollHeight is taken from whichever of the two roots is larger, because
// which one scrolls depends on the page's own CSS.
constexpr char16_t kReadPositionScript[] =
    uR"(JSON.stringify({
      scrollX: Math.round(window.scrollX),
      scrollY: Math.round(window.scrollY),
      // 1 = the page can scroll (so the reader can collapse the top bar),
      // 0 = it cannot, either because the document fits the viewport or a
      // modal has locked scrolling. Reported to the shell, which pins the
      // top bar on such a page; the engine itself changes no geometry here.
      scrollable: (function() {
        try {
          // While the document is still filling in, say "scrollable" -- a
          // half-built page must never pin the top bar.
          if (document.readyState !== 'complete') { return 1; }
          var de = document.documentElement;
          var b = document.body;
          var root = de || b;
          if (!root) { return 1; }
          var cs = window.getComputedStyle(root);
          var bs = b ? window.getComputedStyle(b) : null;
          if (cs.overflowY === 'hidden' || cs.overflow === 'hidden' ||
              (bs && (bs.overflowY === 'hidden' || bs.overflow === 'hidden'))) {
            return 0;
          }
          var h = Math.max(de ? de.scrollHeight : 0, b ? b.scrollHeight : 0);
          var v = window.innerHeight || (de ? de.clientHeight : 0);
          return (h - v > 24) ? 1 : 0;
        } catch (err) {}
        return 1;
      })(),
      pageWidth: Math.round(Math.max(
          document.documentElement ? document.documentElement.scrollWidth : 0,
          document.body ? document.body.scrollWidth : 0)),
      pageHeight: Math.round(Math.max(
          document.documentElement ? document.documentElement.scrollHeight : 0,
          document.body ? document.body.scrollHeight : 0))
    }))";

// Shared by capture and restore in the browser's isolated world. Only the
// unsigned path fingerprint leaves the renderer. Hosts and signed queries can
// differ between devices, even for the same chapter artwork.
constexpr char16_t kImageKeyScript[] =
    uR"JS(
function continuationImageKey(image) {
  for (const attr of ['data-src', 'data-original', 'src', 'currentSrc']) {
    const src = attr === 'currentSrc' ? image.currentSrc : image.getAttribute(attr);
    if (!src || src.length > 8192 || /^(?:data|blob):/i.test(src)) continue;
    let url;
    try { url = new URL(src, document.baseURI); } catch { continue; }
    if (!['http:', 'https:'].includes(url.protocol) || url.pathname === '/') continue;
    let hash = 2166136261;
    for (let i = 0; i < url.pathname.length; ++i)
      hash = Math.imul(hash ^ url.pathname.charCodeAt(i), 16777619);
    return (hash >>> 0) || 1;
  }
  return 0;
}
function continuationScrollRoot() {
  const root = document.scrollingElement || document.documentElement;
  for (const hit of document.elementsFromPoint(innerWidth / 2, innerHeight / 2)) {
    if (hit.tagName === 'IFRAME' || hit.tagName === 'FRAME') break;
    for (let node = hit; node && node !== root; node = node.parentElement) {
      if (node.clientHeight >= Math.min(160, innerHeight / 3) &&
          node.clientWidth >= Math.min(140, innerWidth / 3) &&
          node.scrollHeight > node.clientHeight &&
          /^(auto|scroll|overlay)$/.test(getComputedStyle(node).overflowY)) return node;
    }
  }
  return root;
}
function continuationImageSize(rect) {
  return rect.width >= Math.min(140, innerWidth * 0.35) && rect.height >= 96;
}
)JS";

constexpr char16_t kReadPositionScript[] =
    uR"JS(
(() => {
  const root = document.scrollingElement || document.documentElement;
  const position = {
    scrollX: Math.round(scrollX), scrollY: Math.round(scrollY),
    pageWidth: Math.max(root?.scrollWidth || 0, document.body?.scrollWidth || 0),
    pageHeight: Math.max(root?.scrollHeight || 0, document.body?.scrollHeight || 0)
  };
  const readingRoot = continuationScrollRoot();
  if (readingRoot && readingRoot !== root && readingRoot.scrollHeight > 0)
    position.scrollRatio = Math.max(0, Math.min(1, readingRoot.scrollTop / readingRoot.scrollHeight));
  if (!document.images.length) return JSON.stringify(position);
  let wrapperBudget = 128;
  const x = innerWidth / 2, y = innerHeight / 2;
  const hits = document.elementsFromPoint(x, y);
  for (const hit of hits) {
    // An embedded reader owns its document. Do not sample the content behind it.
    if (hit.tagName === 'IFRAME' || hit.tagName === 'FRAME') break;
    let image = hit.tagName === 'IMG' ? hit : null;
    // Readers often disable pointer events on their artwork. Hit-testing then
    // returns its wrapper; inspect just that wrapper's direct panels.
    if (!image) {
      const limit = Math.min(hit.children.length, wrapperBudget);
      wrapperBudget -= limit;
      for (let i = 0; i < limit; ++i) {
        const child = hit.children[i];
        const img = child.tagName === 'PICTURE' ? child.querySelector('img') : child;
        if (img?.tagName !== 'IMG') continue;
        const box = img.getBoundingClientRect();
        if (box.left <= x && x <= box.right && box.top <= y && y <= box.bottom &&
            continuationImageSize(box) && getComputedStyle(img).pointerEvents === 'none') {
          image = img;
          break;
        }
      }
    }
    if (!image) continue;
    const rect = image.getBoundingClientRect();
    if (!continuationImageSize(rect)) continue;
    const images = document.images;
    const limit = Math.min(images.length, 4096);
    for (let i = 0; i < limit; ++i) {
      if (images[i] !== image) continue;
      position.imageIndex = i;
      position.imageOffset = Math.min(1, Math.max(0, (y - rect.top) / rect.height));
      const key = continuationImageKey(image);
      if (key) position.imageKey = key;
      break;
    }
    break;
  }
  return JSON.stringify(position);
})()
)JS";

constexpr char16_t kRestorePositionScript[] =
    uR"JS(
(function(ratio, index, offset, key, expectedUrl) {
  if (location.href !== expectedUrl || document.visibilityState === 'hidden') return;
  function restoreRatio() {
    const root = continuationScrollRoot();
    if (root && root !== document.scrollingElement) {
      root.scrollTo({top: root.scrollHeight * ratio, behavior: 'instant'});
      return;
    }
    const height = Math.max(document.documentElement?.scrollHeight || 0,
                            document.body?.scrollHeight || 0);
    window.scrollTo({top: height * ratio, left: 0, behavior: 'instant'});
  }
  if (!Number.isInteger(index) || index < 0 || index >= 4096 ||
      !Number.isFinite(offset) || offset < 0 || offset > 1) {
    restoreRatio();
    return;
  }

  // The listeners belong to this document and disappear on navigation or
  // timeout. An input handler may update an inner scroller before a native
  // gesture is observed (especially for touch and keyboard chapter controls).
  const lifetime = new AbortController();
  const options = {capture: true, passive: true, signal: lifetime.signal};
  let timer = 0;
  function stop() {
    clearTimeout(timer);
    lifetime.abort();
    if (globalThis.__ohosCancelReadingRestore === stop)
      delete globalThis.__ohosCancelReadingRestore;
  }
  // The browser's input observer can also cancel when a site's event listener
  // intercepts the initiating input before this isolated-world listener runs.
  globalThis.__ohosCancelReadingRestore?.();
  globalThis.__ohosCancelReadingRestore = stop;
  function onInput(e) { if (e.isTrusted) stop(); }
  for (const event of ['pointerdown', 'touchstart', 'wheel', 'keydown'])
    window.addEventListener(event, onInput, options);
  window.navigation?.addEventListener('navigate', stop, options);
  for (const event of ['pagehide', 'hashchange', 'popstate', 'blur'])
    window.addEventListener(event, stop, options);
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) stop();
  }, options);

  let match = null;
  function target() {
    const images = document.images;
    const limit = Math.min(images.length, 4096);
    if (!key) return index < limit ? images[index] : null;
    const original = images[index];
    function displayed(image) {
      return image?.isConnected && image.checkVisibility({visibilityProperty: true,
                                                         opacityProperty: true});
    }
    function ready(image) {
      return displayed(image) && continuationImageSize(image.getBoundingClientRect());
    }
    if (original && continuationImageKey(original) === key && ready(original))
      return original;
    if (ready(match) && continuationImageKey(match) === key) return match;
    match = null;
    let placeholder = null;
    let bestDistance = Infinity, placeholderDistance = Infinity;
    // Different responsive layouts can keep an invisible duplicate at the
    // original index. Prefer a laid-out panel, then the nearest placeholder.
    for (let i = 0; i < limit; ++i) {
      const distance = Math.abs(i - index);
      if (distance >= bestDistance) continue;
      const image = images[i];
      if (continuationImageKey(image) !== key || !displayed(image)) continue;
      if (continuationImageSize(image.getBoundingClientRect())) {
        match = image;
        bestDistance = distance;
      } else if (distance < placeholderDistance) {
        placeholder = image;
        placeholderDistance = distance;
      }
    }
    return match || placeholder;
  }

  function align(image) {
    const rect = image.getBoundingClientRect();
    if (!continuationImageSize(rect) || !image.getClientRects().length) return false;
    // Align the same point in the panel within each scrollable ancestor, then
    // the viewport. A comic often has its own overflow:auto reading pane.
    const root = document.scrollingElement;
    for (let node = image.parentElement; node && node !== root; node = node.parentElement) {
      if (node.scrollHeight <= node.clientHeight ||
          !/^(auto|scroll|overlay)$/.test(getComputedStyle(node).overflowY)) continue;
      const box = node.getBoundingClientRect();
      const middle = Math.max(box.top + node.clientTop,
          Math.min(box.top + node.clientTop + node.clientHeight, innerHeight / 2));
      const panel = image.getBoundingClientRect();
      const delta = panel.top + offset * panel.height - middle;
      if (Math.abs(delta) > 1) node.scrollBy({top: delta, behavior: 'instant'});
    }
    const panel = image.getBoundingClientRect();
    const delta = panel.top + offset * panel.height - innerHeight / 2;
    if (Math.abs(delta) > 1) window.scrollBy({top: delta, behavior: 'instant'});
    return true;
  }

  // A first estimate reveals loading="lazy" panels. Recheck only during this
  // bounded handoff, also correcting shifts when earlier images acquire size.
  const delays = [80, 160, 300, 500, 800, 1200, 1960];
  let attempt = 0;
  function update() {
    if (document.hidden || location.href !== expectedUrl) { stop(); return; }
    const image = target();
    if (!image || !align(image)) {
      if (attempt === 0 || attempt === delays.length) restoreRatio();
      if (image && attempt === 0 && key)
        image.scrollIntoView({block: 'center', inline: 'nearest', behavior: 'instant'});
    }
    if (attempt === delays.length) { stop(); return; }
    timer = setTimeout(update, delays[attempt++]);
  }
  update();
})
)JS";

// Use the committed document and URL both when reading and when delivering
// the reply. A same-URL reload can reuse its RenderFrameHost.
void ReportPosition(content::WebContents* contents,
                    std::optional<int> request_id) {
  if (!contents || contents->GetBrowserContext()->IsOffTheRecord() ||
      contents->GetVisibility() != content::Visibility::VISIBLE) {
    return;
  }
  auto* frame = contents->GetPrimaryMainFrame();
  const GURL url = contents->GetLastCommittedURL();
  if (!frame || !frame->IsRenderFrameLive() || !url.SchemeIsHTTPOrHTTPS() ||
      url.has_username() || url.has_password() ||
      url != contents->GetVisibleURL()) {
    return;
  }
  frame->ExecuteJavaScriptInIsolatedWorld(
      std::u16string(kImageKeyScript) + kReadPositionScript,
      base::BindOnce(
          [](base::WeakPtr<content::WebContents> contents,
             content::WeakDocumentPtr document, GURL url,
             std::optional<int> request_id, base::Value result) {
            if (!contents || !document.AsRenderFrameHostIfValid() ||
                document.AsRenderFrameHostIfValid() !=
                    contents->GetPrimaryMainFrame() ||
                contents->GetVisibility() != content::Visibility::VISIBLE ||
                url != contents->GetVisibleURL() ||
                url != contents->GetLastCommittedURL() || !result.is_string()) {
              return;
            }
            auto event = base::JSONReader::ReadDict(
                result.GetString(), base::JSON_PARSE_CHROMIUM_EXTENSIONS);
            if (!event || !event->FindDouble("pageHeight"))
              return;
            const SessionID id =
                sessions::SessionTabHelper::IdForTab(contents.get());
            if (!id.is_valid())
              return;
            event->Set("tabId", base::NumberToString(id.id()));
            event->Set("url", url.spec());
            event->Set("event",
                       request_id ? "pageContinuation" : "pageScrollSettled");
            if (request_id) {
              event->Set("requestId", *request_id);
              event->Set("title", base::UTF16ToUTF8(contents->GetTitle()));
            }
            DispatchAuraShellRuntimeEvent(contents.get(), std::move(*event));
          },
          contents->GetWeakPtr(), frame->GetWeakDocumentPtr(), url, request_id),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

// Watches one tab: reports where the page ended up each time scrolling stops,
// and, when the shell asked for it, puts the page back where it was on the
// device the reader came from.
class PagePositionWatcher
    : public content::WebContentsObserver,
      public content::RenderWidgetHost::InputEventObserver,
      public content::WebContentsUserData<PagePositionWatcher> {
 public:
  ~PagePositionWatcher() override { StopWatchingInput(); }

  void RestoreOnce(const GURL& url,
                   const base::DictValue& command,
                   double ratio) {
    CancelRestore();
    restore_url_ = url;
    restore_ratio_ = std::clamp(ratio, 0.0, 1.0);
    if (web_contents()->GetLastCommittedURL() == url) {
      restore_document_ =
          web_contents()->GetPrimaryMainFrame()->GetWeakDocumentPtr();
    }
    image_index_ = -1;
    image_offset_ = 0;
    image_key_ = 0;
    const auto index = command.FindDouble("imageIndex");
    const auto offset = command.FindDouble("imageOffset");
    if (index && *index >= 0 && *index < 4096 && *index == std::floor(*index) &&
        offset && *offset >= 0 && *offset <= 1) {
      image_index_ = static_cast<int>(*index);
      image_offset_ = *offset;
      const auto key = command.FindDouble("imageKey");
      if (key && *key >= 1 && *key <= 4294967295.0 &&
          *key == std::floor(*key)) {
        image_key_ = static_cast<uint32_t>(*key);
      }
    }
    restore_fallback_.Start(FROM_HERE, kRestoreFallbackDelay, this,
                            &PagePositionWatcher::ApplyRestore);
  }

  // content::RenderWidgetHost::InputEventObserver:
  void OnInputEvent(const content::RenderWidgetHost& host,
                    const blink::WebInputEvent& event,
                    InputEventSource source) override {
    switch (event.GetType()) {
      case blink::WebInputEvent::Type::kGestureTap:
        // A modal opened by a tap often locks page scrolling. Re-read the
        // page state once it has had time to appear, without touching the
        // restore bookkeeping below (a tap is not the reader scrolling).
        probe_timer_.Start(
            FROM_HERE, kScrollSettleDelay,
            base::BindOnce(&PagePositionWatcher::ReportSettled,
                           weak_factory_.GetWeakPtr()));
        return;
      case blink::WebInputEvent::Type::kMouseDown:
      case blink::WebInputEvent::Type::kTouchStart:
      case blink::WebInputEvent::Type::kRawKeyDown:
      case blink::WebInputEvent::Type::kKeyDown:
      case blink::WebInputEvent::Type::kGestureScrollBegin:
        CancelRestore();
        return;
      case blink::WebInputEvent::Type::kKeyUp: {
        const int key =
            static_cast<const blink::WebKeyboardEvent&>(event).windows_key_code;
        if (key != ui::VKEY_SPACE && key != ui::VKEY_RETURN &&
            (key < ui::VKEY_PRIOR || key > ui::VKEY_DOWN)) {
          return;
        }
        [[fallthrough]];
      }
      case blink::WebInputEvent::Type::kMouseUp:
      case blink::WebInputEvent::Type::kTouchEnd:
      case blink::WebInputEvent::Type::kGestureScrollUpdate:
      case blink::WebInputEvent::Type::kGestureScrollEnd:
      case blink::WebInputEvent::Type::kMouseWheel:
        CancelRestore();
        ScheduleSample();
        break;
      default:
        break;
    }
  }

  // content::WebContentsObserver:
  void RenderFrameHostChanged(content::RenderFrameHost* old_host,
                              content::RenderFrameHost* new_host) override {
    StartWatchingInput();
  }

  void PrimaryPageChanged(content::Page& page) override {
    settle_timer_.Stop();
    probe_timer_.Stop();
    final_sample_.Stop();
    restore_sample_.Stop();
    StartWatchingInput();
  }

  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (handle->IsInPrimaryMainFrame() &&
        (restore_sample_.IsRunning() ||
         (restore_ratio_ && (handle->GetURL() != restore_url_ ||
                             restore_document_.AsRenderFrameHostIfValid())))) {
      CancelRestore();
    }
  }

  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!restore_ratio_ || !handle->IsInPrimaryMainFrame() ||
        !handle->HasCommitted())
      return;
    if (handle->GetURL() != restore_url_ || handle->IsErrorPage()) {
      CancelRestore();
    } else {
      restore_document_ = handle->GetRenderFrameHost()->GetWeakDocumentPtr();
      if (!restore_fallback_.IsRunning()) {
        restore_fallback_.Start(FROM_HERE, kRestoreFallbackDelay, this,
                                &PagePositionWatcher::ApplyRestore);
      }
    }
  }

  void OnVisibilityChanged(content::Visibility visibility) override {
    if (visibility != content::Visibility::VISIBLE) {
      CancelRestore();
    } else if (restore_ratio_ && (!web_contents()->IsLoading() ||
                                  !restore_fallback_.IsRunning())) {
      // A cold continuation can finish loading before the new stage is shown.
      ApplyRestore();
    }
  }

  void DocumentOnLoadCompletedInPrimaryMainFrame() override {
    ApplyRestore();
    // A page that cannot scroll never produces a scroll-settled event, so
    // report its state after load instead of waiting for a gesture that will
    // never come. Delayed so script-built pages have finished laying out.
    probe_timer_.Start(FROM_HERE, kLoadProbeDelay,
                       base::BindOnce(&PagePositionWatcher::ReportSettled,
                                      weak_factory_.GetWeakPtr()));
    ScheduleSample();
  }

  void WebContentsDestroyed() override { StopWatchingInput(); }

 private:
  friend class content::WebContentsUserData<PagePositionWatcher>;

  explicit PagePositionWatcher(content::WebContents* contents)
      : content::WebContentsObserver(contents),
        content::WebContentsUserData<PagePositionWatcher>(*contents) {
    StartWatchingInput();
  }

  void StartWatchingInput() {
    content::RenderWidgetHost* host = CurrentWidget();
    if (host == watched_) {
      return;
    }
    StopWatchingInput();
    if (host) {
      host->AddInputEventObserver(this);
      watched_ = host;
    }
  }

  void StopWatchingInput() {
    if (watched_) {
      watched_->RemoveInputEventObserver(this);
      watched_ = nullptr;
    }
  }

  content::RenderWidgetHost* CurrentWidget() {
    content::RenderFrameHost* frame =
        web_contents() ? web_contents()->GetPrimaryMainFrame() : nullptr;
    return frame ? frame->GetRenderWidgetHost() : nullptr;
  }

  void ReportSettled() { ReportPosition(web_contents(), std::nullopt); }

  void ScheduleSample() {
    settle_timer_.Start(FROM_HERE, kScrollSettleDelay, this,
                        &PagePositionWatcher::ReportSettled);
    // Lazy panels above the reader can acquire height after the initial settle.
    // Take one trailing sample, reset on interactions, without polling idle
    // tabs.
    final_sample_.Start(FROM_HERE, base::Seconds(2), this,
                        &PagePositionWatcher::ReportSettled);
  }

  void CancelRestore() {
    if (restore_sample_.IsRunning()) {
      auto* frame = restore_document_.AsRenderFrameHostIfValid();
      if (frame && frame == web_contents()->GetPrimaryMainFrame() &&
          frame->IsRenderFrameLive()) {
        frame->ExecuteJavaScriptInIsolatedWorld(
            u"globalThis.__ohosCancelReadingRestore?.()", base::DoNothing(),
            ISOLATED_WORLD_ID_CHROME_INTERNAL);
      }
      restore_sample_.Stop();
    }
    restore_ratio_.reset();
    restore_document_ = {};
    restore_fallback_.Stop();
  }

  void ApplyRestore() {
    if (!restore_ratio_ ||
        web_contents()->GetVisibility() != content::Visibility::VISIBLE) {
      return;
    }
    auto* frame = web_contents()->GetPrimaryMainFrame();
    if (!frame || !frame->IsRenderFrameLive() ||
        frame != restore_document_.AsRenderFrameHostIfValid() ||
        web_contents()->GetLastCommittedURL() != restore_url_ ||
        web_contents()->GetVisibleURL() != restore_url_) {
      return;
    }
    const std::string args = "(" + base::NumberToString(*restore_ratio_) + "," +
                             base::NumberToString(image_index_) + "," +
                             base::NumberToString(image_offset_) + "," +
                             base::NumberToString(image_key_) + "," +
                             base::GetQuotedJSONString(restore_url_.spec()) +
                             ")";
    CancelRestore();
    frame->ExecuteJavaScriptInIsolatedWorld(
        std::u16string(kImageKeyScript) + kRestorePositionScript +
            base::UTF8ToUTF16(args),
        base::DoNothing(), ISOLATED_WORLD_ID_CHROME_INTERNAL);
    // The bounded renderer retries end after five seconds.
    if (image_index_ >= 0) {
      restore_document_ = frame->GetWeakDocumentPtr();
      restore_sample_.Start(FROM_HERE, base::Milliseconds(5300), this,
                            &PagePositionWatcher::ReportSettled);
    }
  }

  raw_ptr<content::RenderWidgetHost> watched_ = nullptr;
  base::OneShotTimer settle_timer_;
  base::OneShotTimer probe_timer_;
  base::OneShotTimer final_sample_;
  base::OneShotTimer restore_fallback_;
  base::OneShotTimer restore_sample_;
  GURL restore_url_;
  content::WeakDocumentPtr restore_document_;
  std::optional<double> restore_ratio_;
  int image_index_ = -1;
  double image_offset_ = 0;
  uint32_t image_key_ = 0;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(PagePositionWatcher);

}  // namespace

void WatchPageScroll(content::WebContents* contents) {
  if (contents && !contents->GetBrowserContext()->IsOffTheRecord()) {
    PagePositionWatcher::CreateForWebContents(contents);
  }
}

void ReadPageContinuation(content::WebContents* contents, int request_id) {
  ReportPosition(contents, request_id);
}

void RestorePagePosition(content::WebContents* contents,
                         const GURL& url,
                         const base::DictValue& command) {
  const auto ratio = command.FindDouble("scrollRatio");
  if (!contents || contents->GetBrowserContext()->IsOffTheRecord() ||
      !url.SchemeIsHTTPOrHTTPS() || url.has_username() || url.has_password() ||
      !ratio || !std::isfinite(*ratio)) {
    return;
  }
  PagePositionWatcher::CreateForWebContents(contents);
  PagePositionWatcher::FromWebContents(contents)->RestoreOnce(url, command,
                                                              *ratio);
}

}  // namespace chrome::ohos
