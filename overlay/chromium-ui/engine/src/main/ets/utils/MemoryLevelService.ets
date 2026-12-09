/*
 * Copyright (c) 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

// The system's memory level, for Chromium's tab discarding.
//
// HarmonyOS reports memory pressure only to ArkTS, through onMemoryLevel.
// This forwards every report to C++ as the event
//   level { level: AbilityConstant.MemoryLevel }
// (see chrome/browser/performance_manager/policies/
// ohos_tab_discarding_policy.cc). It has no methods.
//
// The level belongs to the application, not to a window, so the callback is
// registered once however many windows -- and so bridges -- there are. Every
// bridge reaches the same C++ dispatcher, so the newest one is used to send.

import { AbilityConstant, Configuration, EnvironmentCallback, common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { SystemServiceEmitter, SystemServiceHandler } from './SystemServiceBridge';

const DOMAIN: number = 0x0000;
const TAG: string = 'MemoryLevel';

const emitters: SystemServiceEmitter[] = [];
let appContext: common.ApplicationContext | null = null;
let callbackId: number = -1;
let watching: boolean = false;

class MemoryLevelWatcher extends EnvironmentCallback {
  onConfigurationUpdated(_config: Configuration): void {
  }

  onMemoryLevel(level: AbilityConstant.MemoryLevel): void {
    hilog.info(DOMAIN, TAG, 'system memory level %{public}d', level);
    const latest = emitters.length > 0 ? emitters[emitters.length - 1] : null;
    if (latest === null) {
      return;
    }
    const data: Record<string, Object> = { 'level': level as number };
    latest('level', data);
  }
}

export class MemoryLevelService implements SystemServiceHandler {
  private readonly emitter: SystemServiceEmitter;

  constructor(context: common.UIAbilityContext, emit: SystemServiceEmitter) {
    this.emitter = emit;
    emitters.push(emit);
    if (watching) {
      return;
    }
    try {
      appContext = context.getApplicationContext();
      callbackId = appContext.on('environment', new MemoryLevelWatcher());
      watching = true;
    } catch (error) {
      hilog.warn(DOMAIN, TAG, 'cannot watch the memory level: %{public}s', String(error));
    }
  }

  dispose(): void {
    const index = emitters.lastIndexOf(this.emitter);
    if (index >= 0) {
      emitters.splice(index, 1);
    }
    if (emitters.length === 0 && watching && appContext !== null && callbackId >= 0) {
      const id = callbackId;
      const ctx = appContext;
      watching = false;
      callbackId = -1;
      appContext = null;
      try {
        ctx.off('environment', id).catch((error: Object) => {
          hilog.warn(DOMAIN, TAG, 'cannot unwatch the memory level: %{public}s', String(error));
        });
      } catch (error) {
        hilog.warn(DOMAIN, TAG, 'cannot unwatch the memory level: %{public}s', String(error));
      }
    }
  }

  async handle(method: string, _args: Record<string, Object>): Promise<Object | undefined> {
    throw new Error(`memorylevel has no method ${method}`);
  }
}
