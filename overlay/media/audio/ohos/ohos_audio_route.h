// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MEDIA_AUDIO_OHOS_OHOS_AUDIO_ROUTE_H_
#define MEDIA_AUDIO_OHOS_OHOS_AUDIO_ROUTE_H_

#include <multimedia/native_audio_channel_layout.h>
#include <ohaudio/native_audiostream_base.h>
#include <stdint.h>

#include <memory>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "media/audio/audio_device_name.h"
#include "media/base/channel_layout.h"

namespace media {

// Thread-safe proxy passed as `user_data` to asynchronous OHAudio callbacks so
// in-flight Binder IPC callbacks cannot dereference a destroyed stream.
template <typename Stream>
class OhosAudioCallbackContext {
 public:
  explicit OhosAudioCallbackContext(Stream* stream) : stream_(stream) {}
  OhosAudioCallbackContext(const OhosAudioCallbackContext&) = delete;
  OhosAudioCallbackContext& operator=(const OhosAudioCallbackContext&) = delete;

  template <typename Fn>
  auto WithStream(Fn&& fn) {
    base::AutoLock lock(lock_);
    return fn(stream_.get());
  }

  void Detach() {
    base::AutoLock lock(lock_);
    stream_ = nullptr;
  }

 private:
  base::Lock lock_;
  raw_ptr<Stream> stream_ GUARDED_BY(lock_);
};

template <typename Stream>
void DetachAndRetainOhosCallbackContext(
    std::shared_ptr<OhosAudioCallbackContext<Stream>>& context,
    const scoped_refptr<base::SingleThreadTaskRunner>& task_runner) {
  if (!context) {
    return;
  }
  context->Detach();
  if (task_runner) {
    task_runner->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            [](std::shared_ptr<OhosAudioCallbackContext<Stream>>) {},
            std::move(context)),
        base::Seconds(5));
  } else {
    context.reset();
  }
}

void PreloadOhosAudioThreadQoS();
void ApplyOhosAudioThreadQoS();

// Appends endpoints that can be selected for an individual stream. The caller
// supplies Chromium's default entry, which always follows system routing.
bool IsOhosEnhancedRoutingSupported(bool input);
bool GetSelectableOhosAudioDevices(bool input, AudioDeviceNames* names);
std::string GetDefaultOhosAudioDeviceId(bool input);
bool IsOhosAudioDeviceAvailable(bool input, uint32_t id);
bool SelectOhosAudioInput(uint32_t id, OH_AudioCapturer* capturer);
bool SelectOhosAudioOutput(uint32_t id, OH_AudioRenderer* renderer);
OH_AudioChannelLayout ChannelLayoutToOhos(ChannelLayout layout);

}  // namespace media

#endif  // MEDIA_AUDIO_OHOS_OHOS_AUDIO_ROUTE_H_
