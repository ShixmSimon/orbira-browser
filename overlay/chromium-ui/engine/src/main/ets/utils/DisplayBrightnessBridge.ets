/* Copyright 2026. Licensed under the Apache License, Version 2.0. */
import display from '@ohos.display';

export interface DisplayBrightnessNativePort {
  UpdateDisplayBrightness(displayId: number, sdrNits: number,
    currentHeadroom: number, maxHeadroom: number): void;
}

const MIN_PUBLISH_INTERVAL_MS: number = 80;
const REFERENCE_WHITE_NITS: number = 203.0;
const CONTENT_PEAK_EPSILON_NITS: number = 1.0;
const HEADROOM_IMMEDIATE_DELTA: number = 0.15;
const HDR_ACTIVE_THRESHOLD: number = 1.001;
const HEADROOM_CEILING_EPSILON: number = 0.005;

// Public API 22. Query before Chromium startup; keep all backends up to date
// using system events, with no per-frame calls into the display service.
// Continuous HDR brightness ramps fire at display refresh rate (~120 Hz);
// coalesce intermediate ramp steps while keeping startup, display changes,
// HDR boundary transitions, and the final steady-state value immediate/exact.
// Pure panel sdrNits ramps with steady headroom and sub-nit content peak jitter
// (< 1 nit) are dropped because RenderService applies panel sdrNits itself.
export class DisplayBrightnessBridge {
  private static readonly activeInstances: Set<DisplayBrightnessBridge> = new Set();
  private static sharedDisplayId: number = -1;
  private static brightnessListening: boolean = false;
  private static displayListening: boolean = false;
  private static warned: boolean = false;
  private static queryReported: boolean = false;
  private static eventReported: boolean = false;
  private static lastReported: string = "";
  private static hasPublished: boolean = false;
  private static lastPublishedDisplayId: number = -1;
  private static lastPublishedValid: boolean = false;
  private static lastPublishedEffectiveHeadroom: number = 0;
  private static lastPublishedMaxHeadroom: number = 0;
  private static lastPublishedInfo: display.BrightnessInfo | null = null;
  private static lastPublishAtMs: number = 0;
  private static publishTimer: number = -1;
  private static pendingInfo: display.BrightnessInfo | null = null;
  private static activePort: DisplayBrightnessNativePort | null = null;
  private static readonly sharedOnBrightness = (id: number, info: display.BrightnessInfo): void => {
    if (id !== DisplayBrightnessBridge.sharedDisplayId) {
      return;
    }
    if (!DisplayBrightnessBridge.eventReported) {
      DisplayBrightnessBridge.report('first-event', info);
      DisplayBrightnessBridge.eventReported = true;
    }
    DisplayBrightnessBridge.schedulePublish(info);
  };
  private static readonly sharedOnDisplay = (_id: number): void => {
    DisplayBrightnessBridge.refreshShared();
  };

  private port: DisplayBrightnessNativePort;

  constructor(port: DisplayBrightnessNativePort) {
    this.port = port;
  }

  start(): void {
    DisplayBrightnessBridge.activeInstances.add(this);
    DisplayBrightnessBridge.activePort = this.port;
    // Subscribe once per process so multiple WebWindows do not race or overwrite valid headroom.
    if (!DisplayBrightnessBridge.brightnessListening) {
      try {
        display.on('brightnessInfoChange', DisplayBrightnessBridge.sharedOnBrightness);
        DisplayBrightnessBridge.brightnessListening = true;
      } catch (error) {
        DisplayBrightnessBridge.warn(error);
      }
    }
    if (!DisplayBrightnessBridge.displayListening) {
      try {
        display.on('change', DisplayBrightnessBridge.sharedOnDisplay);
        DisplayBrightnessBridge.displayListening = true;
      } catch (error) {
        DisplayBrightnessBridge.warn(error);
      }
    }
    if (DisplayBrightnessBridge.lastPublishedValid && DisplayBrightnessBridge.lastPublishedInfo) {
      this.port.UpdateDisplayBrightness(
        DisplayBrightnessBridge.sharedDisplayId,
        DisplayBrightnessBridge.lastPublishedInfo.sdrNits,
        DisplayBrightnessBridge.lastPublishedInfo.currentHeadroom,
        DisplayBrightnessBridge.lastPublishedInfo.maxHeadroom);
      return;
    }
    this.refresh();
  }

  refresh(): void {
    DisplayBrightnessBridge.activePort = this.port;
    DisplayBrightnessBridge.refreshShared();
  }

  destroy(): void {
    DisplayBrightnessBridge.activeInstances.delete(this);
    if (DisplayBrightnessBridge.activePort === this.port) {
      let replacement: DisplayBrightnessNativePort | null = null;
      DisplayBrightnessBridge.activeInstances.forEach((instance: DisplayBrightnessBridge): void => {
        if (replacement === null) {
          replacement = instance.port;
        }
      });
      DisplayBrightnessBridge.activePort = replacement;
    }
    if (DisplayBrightnessBridge.activeInstances.size > 0) {
      return;
    }
    DisplayBrightnessBridge.clearPendingPublish();
    DisplayBrightnessBridge.sharedDisplayId = -1;
    if (DisplayBrightnessBridge.brightnessListening) {
      try {
        display.off('brightnessInfoChange', DisplayBrightnessBridge.sharedOnBrightness);
      } catch (error) {
        DisplayBrightnessBridge.warn(error);
      }
      DisplayBrightnessBridge.brightnessListening = false;
    }
    if (DisplayBrightnessBridge.displayListening) {
      try {
        display.off('change', DisplayBrightnessBridge.sharedOnDisplay);
      } catch (error) {
        DisplayBrightnessBridge.warn(error);
      }
      DisplayBrightnessBridge.displayListening = false;
    }
  }

  private static refreshShared(): void {
    DisplayBrightnessBridge.clearPendingPublish();
    try {
      const nextDisplayId = display.getDefaultDisplaySync().id;
      const displayChanged = DisplayBrightnessBridge.sharedDisplayId !== nextDisplayId;
      DisplayBrightnessBridge.sharedDisplayId = nextDisplayId;
      const info = display.getBrightnessInfo(nextDisplayId);
      if (!DisplayBrightnessBridge.queryReported) {
        DisplayBrightnessBridge.report('first-query', info);
        DisplayBrightnessBridge.queryReported = true;
      }
      if (!DisplayBrightnessBridge.isValidInfo(info) &&
          !displayChanged && DisplayBrightnessBridge.lastPublishedValid) {
        return;
      }
      DisplayBrightnessBridge.publishNow(info);
    } catch (error) {
      // Retain any previously published valid headroom on transient query errors.
      if (!DisplayBrightnessBridge.lastPublishedValid) {
        DisplayBrightnessBridge.hasPublished = false;
        DisplayBrightnessBridge.lastPublishedValid = false;
        DisplayBrightnessBridge.activePort?.UpdateDisplayBrightness(0, 0, 0, 0);
      }
      DisplayBrightnessBridge.warn(error);
    }
  }

  private static clearPendingPublish(): void {
    if (DisplayBrightnessBridge.publishTimer >= 0) {
      clearTimeout(DisplayBrightnessBridge.publishTimer);
      DisplayBrightnessBridge.publishTimer = -1;
    }
    DisplayBrightnessBridge.pendingInfo = null;
  }

  private static isValidInfo(info: display.BrightnessInfo): boolean {
    return Number.isFinite(info.sdrNits) &&
      Number.isFinite(info.currentHeadroom) &&
      Number.isFinite(info.maxHeadroom) &&
      info.sdrNits > 0 &&
      info.currentHeadroom > 0 &&
      info.maxHeadroom > 0;
  }

  private static effectiveHeadroom(info: display.BrightnessInfo): number {
    return Math.max(1.0, Math.min(info.currentHeadroom, info.maxHeadroom));
  }

  private static contentPeakNits(headroom: number): number {
    return Math.min(REFERENCE_WHITE_NITS * headroom, 10000.0);
  }

  private static isDuplicateOfPublished(info: display.BrightnessInfo): boolean {
    if (!DisplayBrightnessBridge.hasPublished ||
        DisplayBrightnessBridge.sharedDisplayId !== DisplayBrightnessBridge.lastPublishedDisplayId) {
      return false;
    }
    const valid = DisplayBrightnessBridge.isValidInfo(info);
    if (valid !== DisplayBrightnessBridge.lastPublishedValid) {
      return false;
    }
    if (!valid) {
      return true;
    }
    const nextHeadroom = DisplayBrightnessBridge.effectiveHeadroom(info);
    const prevHdr = DisplayBrightnessBridge.lastPublishedEffectiveHeadroom > HDR_ACTIVE_THRESHOLD;
    const nextHdr = nextHeadroom > HDR_ACTIVE_THRESHOLD;
    if (prevHdr !== nextHdr) {
      return false;
    }
    return Math.abs(
      DisplayBrightnessBridge.contentPeakNits(nextHeadroom) -
      DisplayBrightnessBridge.contentPeakNits(DisplayBrightnessBridge.lastPublishedEffectiveHeadroom)
    ) < CONTENT_PEAK_EPSILON_NITS;
  }

  private static shouldPublishImmediately(info: display.BrightnessInfo, nowMs: number): boolean {
    if (!DisplayBrightnessBridge.hasPublished ||
        DisplayBrightnessBridge.sharedDisplayId !== DisplayBrightnessBridge.lastPublishedDisplayId) {
      return true;
    }
    const valid = DisplayBrightnessBridge.isValidInfo(info);
    if (valid !== DisplayBrightnessBridge.lastPublishedValid) {
      return true;
    }
    if (nowMs - DisplayBrightnessBridge.lastPublishAtMs >= MIN_PUBLISH_INTERVAL_MS) {
      return true;
    }
    if (!valid) {
      return false;
    }
    const nextHeadroom = DisplayBrightnessBridge.effectiveHeadroom(info);
    const enteringOrLeavingHdr =
      (nextHeadroom > HDR_ACTIVE_THRESHOLD) !==
      (DisplayBrightnessBridge.lastPublishedEffectiveHeadroom > HDR_ACTIVE_THRESHOLD);
    if (enteringOrLeavingHdr) {
      return true;
    }
    const reachedCeiling =
      (info.maxHeadroom - nextHeadroom) <= HEADROOM_CEILING_EPSILON &&
      (DisplayBrightnessBridge.lastPublishedMaxHeadroom -
       DisplayBrightnessBridge.lastPublishedEffectiveHeadroom) > HEADROOM_CEILING_EPSILON;
    if (reachedCeiling) {
      return true;
    }
    return Math.abs(nextHeadroom - DisplayBrightnessBridge.lastPublishedEffectiveHeadroom) >= HEADROOM_IMMEDIATE_DELTA;
  }

  private static schedulePublish(info: display.BrightnessInfo): void {
    const valid = DisplayBrightnessBridge.isValidInfo(info);
    if (!valid && DisplayBrightnessBridge.lastPublishedValid) {
      // Transient invalid brightness events must not clear established HDR headroom.
      return;
    }
    if (DisplayBrightnessBridge.isDuplicateOfPublished(info)) {
      DisplayBrightnessBridge.clearPendingPublish();
      return;
    }
    const nowMs = Date.now();
    if (DisplayBrightnessBridge.shouldPublishImmediately(info, nowMs)) {
      DisplayBrightnessBridge.clearPendingPublish();
      DisplayBrightnessBridge.publishNow(info);
      return;
    }
    DisplayBrightnessBridge.pendingInfo = info;
    if (DisplayBrightnessBridge.publishTimer < 0) {
      const delay = Math.max(1, MIN_PUBLISH_INTERVAL_MS - (nowMs - DisplayBrightnessBridge.lastPublishAtMs));
      DisplayBrightnessBridge.publishTimer = setTimeout(() => {
        DisplayBrightnessBridge.publishTimer = -1;
        const next = DisplayBrightnessBridge.pendingInfo;
        DisplayBrightnessBridge.pendingInfo = null;
        if (next && DisplayBrightnessBridge.sharedDisplayId >= 0 &&
            !DisplayBrightnessBridge.isDuplicateOfPublished(next)) {
          DisplayBrightnessBridge.publishNow(next);
        }
      }, delay);
    }
  }

  private static publishNow(info: display.BrightnessInfo): void {
    const signature = `${DisplayBrightnessBridge.sharedDisplayId}:${info.sdrNits}:${info.currentHeadroom}:${info.maxHeadroom}`;
    if (signature !== DisplayBrightnessBridge.lastReported) {
      DisplayBrightnessBridge.report('changed', info);
    }
    const valid = DisplayBrightnessBridge.isValidInfo(info);
    DisplayBrightnessBridge.hasPublished = true;
    DisplayBrightnessBridge.lastPublishedDisplayId = DisplayBrightnessBridge.sharedDisplayId;
    DisplayBrightnessBridge.lastPublishedValid = valid;
    DisplayBrightnessBridge.lastPublishedEffectiveHeadroom =
      valid ? DisplayBrightnessBridge.effectiveHeadroom(info) : 0;
    DisplayBrightnessBridge.lastPublishedMaxHeadroom = info.maxHeadroom;
    DisplayBrightnessBridge.lastPublishedInfo = valid ? info : null;
    DisplayBrightnessBridge.lastPublishAtMs = Date.now();
    DisplayBrightnessBridge.activePort?.UpdateDisplayBrightness(
      DisplayBrightnessBridge.sharedDisplayId, info.sdrNits,
      info.currentHeadroom, info.maxHeadroom);
  }

  private static report(source: string, info: display.BrightnessInfo): void {
    DisplayBrightnessBridge.lastReported = `${DisplayBrightnessBridge.sharedDisplayId}:${info.sdrNits}:${info.currentHeadroom}:${info.maxHeadroom}`;
    // Chromium's hilog handler is not installed yet during the initial query.
    console.info(`OHOS brightness bridge: source=${source} display=${DisplayBrightnessBridge.sharedDisplayId}` +
      ` sdr_nits=${info.sdrNits} current_headroom=${info.currentHeadroom}` +
      ` max_headroom=${info.maxHeadroom}`);
  }

  private static warn(error: Object): void {
    if (!DisplayBrightnessBridge.warned) {
      console.warn('OHOS brightness: system query/listener unavailable:', error);
      DisplayBrightnessBridge.warned = true;
    }
  }
}
