// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license in LICENSE.
#ifndef GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_OHOS_NATIVE_VIDEO_RETIREMENT_H_
#define GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_OHOS_NATIVE_VIDEO_RETIREMENT_H_
#include <errno.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <memory>
#include <utility>
#include <vector>
#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/logging.h"
#include "base/message_loop/message_pump_type.h"
#include "base/no_destructor.h"
#include "base/posix/eintr_wrapper.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/threading/thread.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/trace_event/trace_event.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "ui/gfx/gpu_fence_handle.h"
#include "ui/gfx/native_pixmap.h"
namespace gpu {
namespace ohos_native_video {

// A decoder queue slot must not be reused if a completion fence was lost.
inline void Quarantine(scoped_refptr<gfx::NativePixmap> pixmap,
                       scoped_refptr<SharedContextState> context) {
  struct Leases {
    base::Lock lock;
    std::vector<scoped_refptr<gfx::NativePixmap>> pixmaps;
  };
  static base::NoDestructor<Leases> leases;
  {
    base::AutoLock lock(leases->lock);
    leases->pixmaps.push_back(std::move(pixmap));
  }
  if (context && !context->context_lost())
    context->MarkContextLost();
  LOG(ERROR) << "OHOS native video: completion unknown; decoder lease retained";
}

inline void RetireWithDeadline(scoped_refptr<gfx::NativePixmap> pixmap,
                               scoped_refptr<SharedContextState> context,
                               gfx::GpuFenceHandle fence,
                               base::TimeTicks deadline,
                               base::OnceClosure on_completed = {}) {
  if (fence.is_null()) {
    if (on_completed && (!context || !context->context_lost()))
      std::move(on_completed).Run();
    return;
  }
  pollfd descriptor{fence.Peek(), POLLIN, 0};
  const int result = HANDLE_EINTR(poll(&descriptor, 1, 0));
  if (result > 0 && (descriptor.revents & POLLIN) &&
      !(descriptor.revents & (POLLERR | POLLNVAL | POLLHUP))) {
    if (on_completed && (!context || !context->context_lost()))
      std::move(on_completed).Run();
    TRACE_EVENT_INSTANT("gpu", "OhosNativeVideoLeaseCompleted");
    return;
  }
  if ((context && context->context_lost()) ||
      result < 0 ||
      (descriptor.revents & (POLLERR | POLLNVAL | POLLHUP)) ||
      base::TimeTicks::Now() >= deadline ||
      !base::SingleThreadTaskRunner::HasCurrentDefault()) {
    Quarantine(std::move(pixmap), std::move(context));
    return;
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&RetireWithDeadline, std::move(pixmap), std::move(context),
                     std::move(fence), deadline, std::move(on_completed)),
      base::Milliseconds(4));
}

inline scoped_refptr<base::SingleThreadTaskRunner> GetRetireIoTaskRunner() {
  struct ThreadHolder {
    ThreadHolder() : thread("OhosVideoRetire") {
      base::Thread::Options options(base::MessagePumpType::IO, 0);
      started = thread.StartWithOptions(std::move(options));
    }
    base::Thread thread;
    bool started = false;
  };
  static base::NoDestructor<ThreadHolder> holder;
  return holder->started ? holder->thread.task_runner() : nullptr;
}

class PendingFenceWatch {
 public:
  PendingFenceWatch(scoped_refptr<gfx::NativePixmap> pixmap,
                    scoped_refptr<SharedContextState> context,
                    gfx::GpuFenceHandle fence,
                    scoped_refptr<base::SingleThreadTaskRunner> gpu_runner,
                    base::TimeDelta timeout,
                    base::OnceClosure on_completed = {})
      : pixmap_(std::move(pixmap)),
        context_(std::move(context)),
        fence_(std::move(fence)),
        gpu_runner_(std::move(gpu_runner)),
        timeout_(timeout),
        on_completed_(std::move(on_completed)) {}

  void Start() {
    pollfd descriptor{fence_.Peek(), POLLIN, 0};
    const int result = HANDLE_EINTR(poll(&descriptor, 1, 0));
    if (result > 0 && (descriptor.revents & POLLIN) &&
        !(descriptor.revents & (POLLERR | POLLNVAL | POLLHUP))) {
      Finish(true);
      return;
    }
    if (result < 0 || (descriptor.revents & (POLLERR | POLLNVAL | POLLHUP))) {
      Finish(false);
      return;
    }
    watch_ = base::FileDescriptorWatcher::WatchReadable(
        fence_.Peek(),
        base::BindRepeating(&PendingFenceWatch::OnReadable,
                            base::Unretained(this)));
    if (!watch_) {
      Finish(false);
      return;
    }
    timer_.Start(FROM_HERE, timeout_, this, &PendingFenceWatch::OnTimeout);
  }

 private:
  void OnReadable() {
    pollfd descriptor{fence_.Peek(), POLLIN, 0};
    const int result = HANDLE_EINTR(poll(&descriptor, 1, 0));
    if (result == 0)
      return;
    const bool ok = result > 0 && (descriptor.revents & POLLIN) &&
                    !(descriptor.revents & (POLLERR | POLLNVAL | POLLHUP));
    Finish(ok);
  }

  void OnTimeout() { Finish(false); }

  void Finish(bool completed) {
    if (finished_)
      return;
    finished_ = true;
    timer_.Stop();
    watch_.reset();
    fence_ = gfx::GpuFenceHandle();
    gpu_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](scoped_refptr<gfx::NativePixmap> pixmap,
               scoped_refptr<SharedContextState> context,
               base::OnceClosure on_completed, bool ok) {
              if (ok && (!context || !context->context_lost())) {
                if (on_completed)
                  std::move(on_completed).Run();
                TRACE_EVENT_INSTANT("gpu", "OhosNativeVideoLeaseCompleted");
                return;
              }
              Quarantine(std::move(pixmap), std::move(context));
            },
            std::move(pixmap_), std::move(context_),
            std::move(on_completed_), completed));
    delete this;
  }

  scoped_refptr<gfx::NativePixmap> pixmap_;
  scoped_refptr<SharedContextState> context_;
  gfx::GpuFenceHandle fence_;
  scoped_refptr<base::SingleThreadTaskRunner> gpu_runner_;
  base::TimeDelta timeout_;
  base::OnceClosure on_completed_;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> watch_;
  base::OneShotTimer timer_;
  bool finished_ = false;
};

// Read-lock sync tokens order command submission. Retain the actual decoder
// lease separately until Dawn's GPU completion fence signals, without waiting
// on the GPU main thread or polling with timers.
inline void Retire(scoped_refptr<gfx::NativePixmap> pixmap,
                   scoped_refptr<SharedContextState> context,
                   gfx::GpuFenceHandle fence,
                   base::OnceClosure on_completed = {}) {
  if (fence.is_null()) {
    if (on_completed && (!context || !context->context_lost()))
      std::move(on_completed).Run();
    return;
  }
  pollfd descriptor{fence.Peek(), POLLIN, 0};
  const int result = HANDLE_EINTR(poll(&descriptor, 1, 0));
  if (result > 0 && (descriptor.revents & POLLIN) &&
      !(descriptor.revents & (POLLERR | POLLNVAL | POLLHUP))) {
    if (on_completed && (!context || !context->context_lost()))
      std::move(on_completed).Run();
    TRACE_EVENT_INSTANT("gpu", "OhosNativeVideoLeaseCompleted");
    return;
  }
  if ((context && context->context_lost()) ||
      result < 0 ||
      (descriptor.revents & (POLLERR | POLLNVAL | POLLHUP)) ||
      !base::SingleThreadTaskRunner::HasCurrentDefault()) {
    Quarantine(std::move(pixmap), std::move(context));
    return;
  }
  auto io_runner = GetRetireIoTaskRunner();
  if (!io_runner) {
    RetireWithDeadline(std::move(pixmap), std::move(context), std::move(fence),
                       base::TimeTicks::Now() + base::Seconds(10),
                       std::move(on_completed));
    return;
  }
  auto* watch = new PendingFenceWatch(
      std::move(pixmap), std::move(context), std::move(fence),
      base::SingleThreadTaskRunner::GetCurrentDefault(), base::Seconds(10),
      std::move(on_completed));
  io_runner->PostTask(FROM_HERE, base::BindOnce(&PendingFenceWatch::Start,
                                                base::Unretained(watch)));
}

inline bool Merge(base::ScopedFD& merged, int fd) {
  if (fd == -1)
    return true;  // An already-signaled sync-file fence.
  if (fd < -1)
    return false;
  if (!merged.is_valid()) {
    merged.reset(HANDLE_EINTR(fcntl(fd, F_DUPFD_CLOEXEC, 0)));
    return merged.is_valid();
  }
  sync_merge_data data{};
  data.fd2 = fd;
  if (HANDLE_EINTR(ioctl(merged.get(), SYNC_IOC_MERGE, &data)) != 0)
    return false;
  if (data.fence >= 0)
    HANDLE_EINTR(fcntl(data.fence, F_SETFD, FD_CLOEXEC));
  merged.reset(data.fence);
  return merged.is_valid();
}

inline void RetireMerged(scoped_refptr<gfx::NativePixmap> pixmap,
                         scoped_refptr<SharedContextState> context,
                         std::vector<gfx::GpuFenceHandle> fences,
                         base::OnceClosure on_completed = {}) {
  base::ScopedFD merged;
  for (const auto& fence : fences) {
    if (fence.is_null())
      continue;
    if (!Merge(merged, fence.Peek())) {
      Quarantine(std::move(pixmap), std::move(context));
      return;
    }
  }
  gfx::GpuFenceHandle handle;
  if (merged.is_valid())
    handle.Adopt(std::move(merged));
  Retire(std::move(pixmap), std::move(context), std::move(handle),
         std::move(on_completed));
}

}  // namespace ohos_native_video
}  // namespace gpu
#endif
