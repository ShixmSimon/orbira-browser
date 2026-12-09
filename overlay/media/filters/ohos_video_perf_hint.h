// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_FILTERS_OHOS_VIDEO_PERF_HINT_H_
#define MEDIA_FILTERS_OHOS_VIDEO_PERF_HINT_H_

#include <dlfcn.h>

#include <cstdint>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"

namespace media {

// Scene-level HarmonyOS FASTKit performance hint for high-spec software video
// decoding (>= 1440p VP9/AV1). Resolved dynamically via dlopen so API < 26
// devices degrade cleanly with zero load-time dependency.
//
// Per HarmonyOS scheduling_optimization.h:
// - Never call SetTids() on threads managed by OH_QoS_SetThreadQoS(), because
//   ending either side resets QoS for that thread.
// - HMS_FAST_LONG (3) lasts up to 60s and requires an interval > 180s.
class ScopedOhosSoftwareDecodePerfHint {
 public:
  ScopedOhosSoftwareDecodePerfHint() = default;
  ScopedOhosSoftwareDecodePerfHint(const ScopedOhosSoftwareDecodePerfHint&) =
      delete;
  ScopedOhosSoftwareDecodePerfHint& operator=(
      const ScopedOhosSoftwareDecodePerfHint&) = delete;

  ~ScopedOhosSoftwareDecodePerfHint() { SetActive(false); }

  void SetActive(bool active) {
    if (active_ == active) {
      return;
    }
    active_ = active;
    if (active_) {
      Controller::Get().Acquire();
    } else {
      Controller::Get().Release();
    }
  }

  void MaybeRefresh() {
    if (!active_) {
      return;
    }
    const base::TimeTicks now = base::TimeTicks::Now();
    constexpr base::TimeDelta kRefreshPollInterval = base::Seconds(5);
    if (!last_refresh_check_.is_null() &&
        now - last_refresh_check_ < kRefreshPollInterval) {
      return;
    }
    last_refresh_check_ = now;
    Controller::Get().MaybeRefresh();
  }

 private:
  class Controller {
   public:
    static Controller& Get() {
      static base::NoDestructor<Controller> instance;
      return *instance;
    }

    void Acquire() {
      base::AutoLock lock(lock_);
      ++active_count_;
      MaybeSendLocked(/*begin=*/true);
    }

    void MaybeRefresh() {
      base::AutoLock lock(lock_);
      if (active_count_ > 0) {
        MaybeSendLocked(/*begin=*/true);
      }
    }

    void Release() {
      base::AutoLock lock(lock_);
      if (active_count_ == 0) {
        return;
      }
      --active_count_;
      if (active_count_ == 0 && hinted_) {
        SendLocked(/*begin=*/false);
        hinted_ = false;
      }
    }

   private:
    friend class base::NoDestructor<Controller>;

    struct Api {
      using BuilderCreateFn = int (*)(void**);
      using BuilderDestroyFn = void (*)(void*);
      using SetEnumFn = int (*)(void*, int);
      using BuildFn = int (*)(void*, void**);
      using ConfigDestroyFn = void (*)(void*);
      using PerfHintFn = int (*)(const void*);

      BuilderCreateFn create = nullptr;
      BuilderDestroyFn destroy_builder = nullptr;
      SetEnumFn set_scene_type = nullptr;
      SetEnumFn set_scene_state = nullptr;
      SetEnumFn set_duration_type = nullptr;
      BuildFn build = nullptr;
      ConfigDestroyFn destroy_config = nullptr;
      PerfHintFn perf_hint = nullptr;

      bool available() const {
        return create && destroy_builder && set_scene_type && set_scene_state &&
               set_duration_type && build && destroy_config && perf_hint;
      }
    };

    Controller() {
      void* handle =
          dlopen("libscheduling_optimization.z.so", RTLD_LAZY | RTLD_LOCAL);
      if (!handle) {
        return;
      }
      api_.create = reinterpret_cast<Api::BuilderCreateFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_Create"));
      api_.destroy_builder = reinterpret_cast<Api::BuilderDestroyFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_Destroy"));
      api_.set_scene_type = reinterpret_cast<Api::SetEnumFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_SetSceneType"));
      api_.set_scene_state = reinterpret_cast<Api::SetEnumFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_SetSceneState"));
      api_.set_duration_type = reinterpret_cast<Api::SetEnumFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_SetDurationType"));
      api_.build = reinterpret_cast<Api::BuildFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfigBuilder_Build"));
      api_.destroy_config = reinterpret_cast<Api::ConfigDestroyFn>(
          dlsym(handle, "HMS_FAST_PerfHintConfig_Destroy"));
      api_.perf_hint = reinterpret_cast<Api::PerfHintFn>(
          dlsym(handle, "HMS_FAST_SchedulingOptimization_PerfHint"));
    }

    void MaybeSendLocked(bool begin) EXCLUSIVE_LOCKS_REQUIRED(lock_) {
      if (!api_.available()) {
        return;
      }
      const base::TimeTicks now = base::TimeTicks::Now();
      constexpr base::TimeDelta kLongHintMinInterval = base::Seconds(185);
      constexpr base::TimeDelta kFailureBackoff = base::Seconds(30);
      if (begin) {
        if (!last_begin_.is_null() && now - last_begin_ < kLongHintMinInterval) {
          return;
        }
        if (!last_attempt_.is_null() && now - last_attempt_ < kFailureBackoff) {
          return;
        }
        last_attempt_ = now;
      }
      if (SendLocked(begin) && begin) {
        last_begin_ = now;
        hinted_ = true;
      }
    }

    bool SendLocked(bool begin) EXCLUSIVE_LOCKS_REQUIRED(lock_) {
      if (!api_.available()) {
        return false;
      }
      constexpr int kSceneMediaEncodingAndDecoding = 9;
      constexpr int kStateEnd = 0;
      constexpr int kStateBegin = 1;
      constexpr int kDurationLong = 3;

      void* builder = nullptr;
      void* config = nullptr;
      if (api_.create(&builder) != 0 || !builder) {
        return false;
      }
      const bool built =
          api_.set_scene_type(builder, kSceneMediaEncodingAndDecoding) == 0 &&
          api_.set_scene_state(builder, begin ? kStateBegin : kStateEnd) == 0 &&
          api_.set_duration_type(builder, kDurationLong) == 0 &&
          api_.build(builder, &config) == 0 && config != nullptr;
      bool ok = false;
      if (built) {
        ok = api_.perf_hint(config) == 0;
      }
      if (config) {
        api_.destroy_config(config);
      }
      api_.destroy_builder(builder);
      return ok;
    }

    base::Lock lock_;
    Api api_;
    int active_count_ GUARDED_BY(lock_) = 0;
    bool hinted_ GUARDED_BY(lock_) = false;
    base::TimeTicks last_begin_ GUARDED_BY(lock_);
    base::TimeTicks last_attempt_ GUARDED_BY(lock_);
  };

  bool active_ = false;
  base::TimeTicks last_refresh_check_;
};

}  // namespace media

#endif  // MEDIA_FILTERS_OHOS_VIDEO_PERF_HINT_H_
