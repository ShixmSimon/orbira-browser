// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_OHOS_SHELL_PAGE_POSITION_OHOS_H_
#define CHROME_BROWSER_UI_OHOS_SHELL_PAGE_POSITION_OHOS_H_

#include "base/values.h"

class GURL;

namespace content {
class WebContents;
}

namespace chrome::ohos {

// Where the reader is in the page, for HarmonyOS app continuation: the phone
// hands the tablet a URL and a position, and the tablet opens the same page in
// the same place.
//
// Two ways to ask, because onContinue is a synchronous callback the system
// wants back quickly. The shell should prefer the first.

// Starts telling this tab's window where the page has been scrolled to, once
// the scrolling stops. Event pageScrollSettled { url, scrollX, scrollY,
// pageWidth, pageHeight, tabId, imageIndex?, imageOffset?, imageKey? }.
// Idempotent, so it can be called whenever a tab becomes the current one.
void WatchPageScroll(content::WebContents* contents);

// Asks now. Event pageContinuation { requestId, url, title, scrollX, scrollY,
// pageWidth, pageHeight }. Reading the position means asking the renderer, so
// the answer arrives a frame or two later -- which is why the settled event
// exists.
void ReadPageContinuation(content::WebContents* contents, int request_id);

// Restore the reading point for a newTab continuation on this URL. Anchored
// panels can settle as lazy images load, until the reader takes over.
void RestorePagePosition(content::WebContents* contents,
                         const GURL& url,
                         const base::DictValue& command);

}  // namespace chrome::ohos

#endif  // CHROME_BROWSER_UI_OHOS_SHELL_PAGE_POSITION_OHOS_H_
