// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/time_zone_monitor/time_zone_monitor.h"

#include <BasicServicesKit/oh_commonevent.h>
#include <BasicServicesKit/oh_commonevent_support.h>
#include <BasicServicesKit/time_service.h>

#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/ptr_util.h"
#include "base/memory/ref_counted.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/thread_annotations.h"
#include "third_party/icu/source/common/unicode/unistr.h"
#include "third_party/icu/source/i18n/unicode/timezone.h"

namespace device {

namespace {

std::string QueryOhosTimeZone() {
  char zone[256] = {};
  const TimeService_ErrCode result =
      OH_TimeService_GetTimeZone(zone, sizeof(zone));
  if (result != TIMESERVICE_ERR_OK || zone[0] == '\0') {
    LOG(WARNING) << "OH_TimeService_GetTimeZone failed: " << result;
    return std::string();
  }
  return std::string(zone);
}

class TimeZoneRelay : public base::RefCountedThreadSafe<TimeZoneRelay> {
 public:
  explicit TimeZoneRelay(base::RepeatingCallback<void(std::string)> callback)
      : callback_(std::move(callback)) {}

  void Notify(std::string zone_id) {
    base::AutoLock lock(lock_);
    if (active_) {
      callback_.Run(std::move(zone_id));
    }
  }

  void Deactivate() {
    base::AutoLock lock(lock_);
    active_ = false;
  }

 private:
  friend class base::RefCountedThreadSafe<TimeZoneRelay>;
  ~TimeZoneRelay() = default;

  base::Lock lock_;
  base::RepeatingCallback<void(std::string)> callback_;
  bool active_ GUARDED_BY(lock_) = true;
};

struct TimeZoneRelayRegistry {
  base::Lock lock;
  scoped_refptr<TimeZoneRelay> relay GUARDED_BY(lock);
};

TimeZoneRelayRegistry& GetRelayRegistry() {
  static base::NoDestructor<TimeZoneRelayRegistry> registry;
  return *registry;
}

void OnTimeZoneEvent(const CommonEvent_RcvData* event_data) {
  if (!event_data) {
    return;
  }
  const char* event_name = OH_CommonEvent_GetEventFromRcvData(event_data);
  if (!event_name ||
      std::strcmp(event_name, COMMON_EVENT_TIMEZONE_CHANGED) != 0) {
    return;
  }

  std::string zone_id = QueryOhosTimeZone();
  if (zone_id.empty()) {
    return;
  }

  scoped_refptr<TimeZoneRelay> relay;
  {
    base::AutoLock lock(GetRelayRegistry().lock);
    relay = GetRelayRegistry().relay;
  }
  if (relay) {
    relay->Notify(std::move(zone_id));
  }
}

class TimeZoneMonitorOhos final : public TimeZoneMonitor {
 public:
  TimeZoneMonitorOhos() { StartListening(); }

  TimeZoneMonitorOhos(const TimeZoneMonitorOhos&) = delete;
  TimeZoneMonitorOhos& operator=(const TimeZoneMonitorOhos&) = delete;

  ~TimeZoneMonitorOhos() override { StopListening(); }

 private:
  void StartListening() {
    const char* events[] = {COMMON_EVENT_TIMEZONE_CHANGED};
    CommonEvent_SubscribeInfo* subscribe_info =
        OH_CommonEvent_CreateSubscribeInfo(events, std::size(events));
    if (!subscribe_info) {
      LOG(ERROR) << "OHOS timezone monitor failed to create subscribe info";
      return;
    }

    CommonEvent_Subscriber* subscriber =
        OH_CommonEvent_CreateSubscriber(subscribe_info, OnTimeZoneEvent);
    if (!subscriber) {
      LOG(ERROR) << "OHOS timezone monitor failed to create subscriber";
      OH_CommonEvent_DestroySubscribeInfo(subscribe_info);
      return;
    }

    relay_ = base::MakeRefCounted<TimeZoneRelay>(base::BindPostTask(
        base::SequencedTaskRunner::GetCurrentDefault(),
        base::BindRepeating(&TimeZoneMonitorOhos::OnTimeZoneChanged,
                            weak_factory_.GetWeakPtr())));
    {
      base::AutoLock lock(GetRelayRegistry().lock);
      if (GetRelayRegistry().relay) {
        LOG(WARNING) << "OHOS timezone relay registry already occupied";
        relay_->Deactivate();
        relay_.reset();
        OH_CommonEvent_DestroySubscriber(subscriber);
        OH_CommonEvent_DestroySubscribeInfo(subscribe_info);
        return;
      }
      GetRelayRegistry().relay = relay_;
    }

    const CommonEvent_ErrCode result = OH_CommonEvent_Subscribe(subscriber);
    if (result != COMMONEVENT_ERR_OK) {
      LOG(ERROR) << "OHOS timezone monitor subscribe failed: " << result;
      ClearRelay();
      relay_->Deactivate();
      relay_.reset();
      OH_CommonEvent_DestroySubscriber(subscriber);
      OH_CommonEvent_DestroySubscribeInfo(subscribe_info);
      return;
    }

    subscribe_info_ = subscribe_info;
    subscriber_ = subscriber;
    listening_ = true;
  }

  void StopListening() {
    if (!listening_) {
      return;
    }
    ClearRelay();
    if (relay_) {
      relay_->Deactivate();
      relay_.reset();
    }
    const CommonEvent_ErrCode result = OH_CommonEvent_UnSubscribe(subscriber_);
    if (result != COMMONEVENT_ERR_OK) {
      LOG(ERROR) << "OHOS timezone monitor unsubscribe failed: " << result;
    }
    OH_CommonEvent_DestroySubscriber(subscriber_);
    OH_CommonEvent_DestroySubscribeInfo(subscribe_info_);
    subscriber_ = nullptr;
    subscribe_info_ = nullptr;
    listening_ = false;
  }

  void ClearRelay() {
    base::AutoLock lock(GetRelayRegistry().lock);
    if (GetRelayRegistry().relay == relay_) {
      GetRelayRegistry().relay.reset();
    }
  }

  void OnTimeZoneChanged(std::string zone_id) {
    if (zone_id.empty()) {
      return;
    }
    UpdateIcuAndNotifyClients(base::WrapUnique(
        icu::TimeZone::createTimeZone(icu::UnicodeString::fromUTF8(zone_id))));
  }

  scoped_refptr<TimeZoneRelay> relay_;
  CommonEvent_SubscribeInfo* subscribe_info_ = nullptr;
  CommonEvent_Subscriber* subscriber_ = nullptr;
  bool listening_ = false;
  base::WeakPtrFactory<TimeZoneMonitorOhos> weak_factory_{this};
};

}  // namespace

// static
std::unique_ptr<TimeZoneMonitor> TimeZoneMonitor::Create(
    scoped_refptr<base::SequencedTaskRunner> file_task_runner) {
  return std::make_unique<TimeZoneMonitorOhos>();
}

}  // namespace device
