import { window } from '@kit.ArkUI';

// Browser and incognito surfaces can share a HarmonyOS window.
export class WebWindowFullscreenLayout {
  private static readonly windows: Map<number, WebWindowFullscreenLayout> = new Map();
  private static readonly ids: WeakMap<window.Window, number> = new WeakMap();
  private readonly surfaces: Set<string> = new Set();
  private previousLayout: boolean = false;
  private pending: Promise<void> = Promise.resolve();

  static async set(win: window.Window, surface: string, fullscreen: boolean, disposing: boolean = false): Promise<void> {
    // Separate ArkUI surfaces may receive different wrappers for the same native window.
    // Cache the ID while it is alive so destruction can still release its last surface.
    let id = WebWindowFullscreenLayout.ids.get(win);
    if (id === undefined) {
      if (!fullscreen) {
        return;
      }
      id = win.getWindowProperties().id;
      WebWindowFullscreenLayout.ids.set(win, id);
    }
    let layout = WebWindowFullscreenLayout.windows.get(id);
    if (layout === undefined) {
      if (!fullscreen) {
        return;
      }
      layout = new WebWindowFullscreenLayout();
      WebWindowFullscreenLayout.windows.set(id, layout);
    }
    return layout.enqueue(id, win, surface, fullscreen, disposing);
  }

  private enqueue(id: number, win: window.Window, surface: string, fullscreen: boolean, disposing: boolean): Promise<void> {
    const change = this.pending.then(() => this.apply(win, surface, fullscreen));
    const tail = change.catch((): void => {});
    this.pending = tail;
    return change.finally((): void => {
      if (disposing) {
        this.surfaces.delete(surface);
      }
      if (this.pending === tail && this.surfaces.size === 0) {
        WebWindowFullscreenLayout.windows.delete(id);
        WebWindowFullscreenLayout.ids.delete(win);
      }
    });
  }

  private async apply(win: window.Window, surface: string, fullscreen: boolean): Promise<void> {
    if (fullscreen) {
      if (this.surfaces.size === 0) {
        this.previousLayout = win.getWindowProperties().isLayoutFullScreen;
        if (!this.previousLayout) {
          await win.setWindowLayoutFullScreen(true);
        }
      }
      this.surfaces.add(surface);
    } else if (this.surfaces.has(surface)) {
      try {
        if (this.surfaces.size === 1 && win.getWindowProperties().isLayoutFullScreen !== this.previousLayout) {
          await win.setWindowLayoutFullScreen(this.previousLayout);
        }
      } finally {
        this.surfaces.delete(surface);
      }
    }
  }
}
