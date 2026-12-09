/*
 * Copyright (c) 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

// The audio-playback continuous task, held while a page's media session is
// active so playback survives the app leaving the foreground. Without it
// HarmonyOS mutes the app and then freezes it.
//
// Methods (see components/system_media_controls/ohos/system_media_controls_ohos.cc):
//   start -> {}   idempotent
//   stop  -> {}   idempotent
//
// The shell's ability must declare "backgroundModes": ["audioPlayback"]
// (docs/SHELL_CONTRACT.md); KEEP_BACKGROUND_RUNNING comes from this HAR.

import { common, wantAgent, WantAgent } from '@kit.AbilityKit';
import { backgroundTaskManager } from '@kit.BackgroundTasksKit';
import { SystemServiceEmitter, SystemServiceHandler } from './SystemServiceBridge';

class BackgroundAudioController {
  private running: boolean = false;
  private desired: boolean = false;
  private activeContext: common.UIAbilityContext | undefined = undefined;
  private chain: Promise<void> = Promise.resolve();
  private emitters: Set<SystemServiceEmitter> = new Set();
  private cancelListenerRegistered: boolean = false;

  addEmitter(emit: SystemServiceEmitter): void {
    this.emitters.add(emit);
    this.ensureCancelListener();
  }

  enqueue(context: common.UIAbilityContext, targetRunning: boolean): Promise<void> {
    this.ensureCancelListener();
    this.desired = targetRunning;
    const next = this.chain.then((): Promise<void> => this.reconcile(context));
    this.chain = next.catch((): void => {});
    return next;
  }

  private ensureCancelListener(): void {
    if (this.cancelListenerRegistered) {
      return;
    }
    this.cancelListenerRegistered = true;
    try {
      backgroundTaskManager.on('continuousTaskCancel',
        (info: backgroundTaskManager.ContinuousTaskCancelInfo): void => {
          this.running = false;
          this.desired = false;
          this.activeContext = undefined;
          const payload: Record<string, Object> = { 'reason': Number(info.reason) };
          this.emitters.forEach((emit: SystemServiceEmitter): void => {
            emit('cancelled', payload);
          });
        });
    } catch (_error) {
      this.cancelListenerRegistered = false;
    }
  }

  private async reconcile(context: common.UIAbilityContext): Promise<void> {
    if (this.desired && !this.running) {
      try {
        await backgroundTaskManager.startBackgroundRunning(
          context,
          backgroundTaskManager.BackgroundMode.AUDIO_PLAYBACK,
          await BackgroundAudioController.returnAgent(context));
        this.running = true;
        this.activeContext = context;
      } catch (error) {
        if (!this.running) {
          this.desired = false;
        }
        throw error as Error;
      }
    }
    if (!this.desired && this.running) {
      const stopContext = this.activeContext ?? context;
      this.running = false;
      this.activeContext = undefined;
      await backgroundTaskManager.stopBackgroundRunning(stopContext);
    }
  }

  // Tapping the task's notification brings the browser back.
  private static returnAgent(context: common.UIAbilityContext): Promise<WantAgent> {
    const info: wantAgent.WantAgentInfo = {
      wants: [{
        bundleName: context.abilityInfo.bundleName,
        abilityName: context.abilityInfo.name
      }],
      actionType: wantAgent.OperationType.START_ABILITY,
      requestCode: 0,
      actionFlags: [wantAgent.WantAgentFlags.UPDATE_PRESENT_FLAG]
    };
    return wantAgent.getWantAgent(info);
  }
}

const sharedController = new BackgroundAudioController();

export class BackgroundAudioService implements SystemServiceHandler {
  private readonly context: common.UIAbilityContext;

  constructor(context: common.UIAbilityContext, emit: SystemServiceEmitter) {
    this.context = context;
    sharedController.addEmitter(emit);
  }

  async handle(method: string, _args: Record<string, Object>): Promise<Object | undefined> {
    if (method === 'start') {
      await sharedController.enqueue(this.context, true);
      return undefined;
    }
    if (method === 'stop') {
      await sharedController.enqueue(this.context, false);
      return undefined;
    }
    throw new Error(`backgroundaudio has no method ${method}`);
  }
}
