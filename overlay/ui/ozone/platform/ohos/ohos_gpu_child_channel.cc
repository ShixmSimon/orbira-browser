// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/ozone/platform/ohos/ohos_gpu_child_channel.h"

#include <dlfcn.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <memory>

#include <hilog/log.h>

#include <algorithm>

#include "AbilityKit/native_child_process.h"
#include "IPCKit/ipc_kit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/process/fork_server_ohos.h"
#include "base/process/launch_ohos.h"
#include "base/process/process_handle.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "native_window/external_window.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/ozone/platform/ohos/ohos_phone_gpu_channel.h"
#include "ui/ozone/platform/ohos/ohos_output_color_config.h"
#include "vulkan/vulkan_core.h"

namespace ui {
namespace {

// The library the system loads in the child. It exports
// NativeChildProcess_OnConnect and NativeChildProcess_MainProc, which hand
// over to CreateOhosGpuChildStub and the child main in libweb_engine.so.
constexpr char kGpuChildLibrary[] = "libnweb_render.so";
constexpr char kStubDescriptor[] = "chromium.ohos.GpuChild";

// Request codes, browser to GPU process.
constexpr uint32_t kBootstrap = 1;
constexpr uint32_t kWidgetState = 2;
// GPU to browser, on the callback stub sent with its bootstrap.
constexpr uint32_t kOutputCapabilities = 1;

// What a request callback may return besides success is limited to the user
// range; anything else comes back to the sender as a generic error.
constexpr int kBadRequest = OH_IPC_USER_ERROR_CODE_MIN;

// Long enough for a cold start of a child on a loaded device; the browser's
// launcher thread is what waits.
constexpr base::TimeDelta kStartTimeout = base::Seconds(10);
constexpr base::TimeDelta kBootstrapTimeout = base::Seconds(30);

OH_IPC_MessageOption SyncOption() {
  return {.mode = OH_IPC_REQUEST_MODE_SYNC, .timeout = 0, .reserved = nullptr};
}

struct ParcelDeleter {
  void operator()(OHIPCParcel* parcel) const { OH_IPCParcel_Destroy(parcel); }
};
using ScopedParcel = std::unique_ptr<OHIPCParcel, ParcelDeleter>;

bool SameState(const OhosGpuChildWidgetState& a,
               const OhosGpuChildWidgetState& b) {
  return a.window == b.window && a.bounds == b.bounds &&
         a.density == b.density && a.anchored == b.anchored &&
         a.expected == b.expected && a.application_window_id ==
                                         b.application_window_id;
}

// --- Browser process. -----------------------------------------------------

struct BrowserSide {
  // Serializes IPC sends and proxy teardown so ForwardOhosSurfacesToGpuChild
  // never holds `lock` across blocking Binder calls.
  base::Lock ipc_lock;
  std::map<gfx::AcceleratedWidget, OhosGpuChildWidgetState> sent
      GUARDED_BY(ipc_lock);
  uint64_t sent_generation GUARDED_BY(ipc_lock) = 0;

  base::Lock lock;
  uint64_t output_generation GUARDED_BY(lock) = 0;
  bool output_failed GUARDED_BY(lock) = false;
  OHIPCDeathRecipient* death_recipient GUARDED_BY(lock) = nullptr;
  // The GPU child most recently started. Replaced when the GPU process is
  // restarted; a request to a dead one fails and is ignored.
  OHIPCRemoteProxy* proxy GUARDED_BY(lock) = nullptr;
  uint64_t proxy_generation GUARDED_BY(lock) = 0;

  // The start callback has no user data, so the one start in flight lives
  // here. GPU processes are started one at a time.
  base::Lock start_lock;
  base::WaitableEvent started{base::WaitableEvent::ResetPolicy::MANUAL,
                              base::WaitableEvent::InitialState::NOT_SIGNALED};
  bool awaiting_start GUARDED_BY(start_lock) = false;
  int start_error GUARDED_BY(start_lock) = 0;
  OHIPCRemoteProxy* start_proxy GUARDED_BY(start_lock) = nullptr;
};

BrowserSide& Browser() {
  static base::NoDestructor<BrowserSide> side;
  return *side;
}

int OnOutputCapabilities(uint32_t code, const OHIPCParcel* data,
                         OHIPCParcel*, void*) {
  int64_t generation = 0, widget = 0;
  int32_t hdr = 0, p3 = 0;
  if (code != kOutputCapabilities ||
      OH_IPCParcel_ReadInt64(data, &generation) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt64(data, &widget) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &hdr) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &p3) != OH_IPC_SUCCESS ||
      (hdr != 0 && hdr != 1) || (p3 != 0 && p3 != 1))
    return kBadRequest;
  auto& side = Browser();
  base::AutoLock lock(side.lock);
  if (generation <= 0 || static_cast<uint64_t>(generation) != side.output_generation)
    return kBadRequest;
  if (widget == 0 && !hdr && !p3) {
    side.output_failed = true;
    ResetOhosVerifiedWsiOutputs();
    return OH_IPC_SUCCESS;
  }
  const auto key = static_cast<gfx::AcceleratedWidget>(widget);
  if ((hdr || p3) && (side.output_failed || !side.death_recipient ||
                      !GetOhosNativeSurface(key) || IsOhosAnchoredWindow(key)))
    return kBadRequest;
  SetOhosVerifiedWsiOutput(key, hdr != 0, p3 != 0);
  return OH_IPC_SUCCESS;
}
OHIPCRemoteStub* OutputCapabilityReceiver() {
  static OHIPCRemoteStub* receiver = OH_IPCRemoteStub_Create(
      "chromium.ohos.OutputCapabilities", &OnOutputCapabilities, nullptr, nullptr);
  return receiver;
}
void OnGpuOutputDied(void* context) {
  const uint64_t generation = *static_cast<uint64_t*>(context);
  auto& side = Browser();
  base::AutoLock lock(side.lock);
  if (generation == side.output_generation) {
    ++side.output_generation;
    side.output_failed = true;
    ResetOhosVerifiedWsiOutputs();
  }
}
void DestroyGpuOutputContext(void* context) {
  delete static_cast<uint64_t*>(context);
}

void OnGpuChildStarted(int error, OHIPCRemoteProxy* proxy) {
  BrowserSide& side = Browser();
  bool orphaned = false;
  {
    base::AutoLock lock(side.start_lock);
    if (!side.awaiting_start) {
      orphaned = true;
    } else {
      side.awaiting_start = false;
      side.start_error = error;
      side.start_proxy = proxy;
    }
  }
  if (orphaned) {
    if (proxy) {
      OH_IPCRemoteProxy_Destroy(proxy);
    }
    return;
  }
  side.started.Signal();
}

// Writes one widget's state. The window itself goes only when it changed:
// every parcel read in the GPU process makes a new OHNativeWindow there, and
// a new pointer is what the surface code reads as "the surface was
// replaced" -- so resending an unchanged window would rebuild the EGL surface
// on every resize.
bool WriteWidgetState(OHIPCParcel* parcel,
                      const OhosGpuChildWidgetState& state,
                      bool present,
                      bool window_changed) {
  const bool send_window = present && window_changed && state.window;
  // Int64 rather than Uint64: the SDK this is built against has only the
  // signed pair. Both values are opaque here.
  return OH_IPCParcel_WriteInt64(parcel,
                                 static_cast<int64_t>(state.widget)) ==
             OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, present) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt64(
             parcel, static_cast<int64_t>(
                         reinterpret_cast<uintptr_t>(state.window))) ==
             OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.bounds.x()) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.bounds.y()) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.bounds.width()) ==
             OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.bounds.height()) ==
             OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteFloat(parcel, state.density) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.anchored) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.expected) == OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, state.application_window_id) ==
             OH_IPC_SUCCESS &&
         OH_IPCParcel_WriteInt32(parcel, send_window) == OH_IPC_SUCCESS &&
         (!send_window ||
          OH_NativeWindow_WriteToParcel(
              static_cast<OHNativeWindow*>(state.window), parcel) == 0);
}

bool SendWidgetState(OHIPCRemoteProxy* proxy,
                     const OhosGpuChildWidgetState& state,
                     bool present,
                     bool window_changed) {
  ScopedParcel data(OH_IPCParcel_Create());
  ScopedParcel reply(OH_IPCParcel_Create());
  if (!data || !reply ||
      !WriteWidgetState(data.get(), state, present, window_changed)) {
    LOG(ERROR) << "OHOS GPU child: could not write widget " << state.widget;
    return false;
  }
  const OH_IPC_MessageOption option = SyncOption();
  const int result = OH_IPCRemoteProxy_SendRequest(
      proxy, kWidgetState, data.get(), reply.get(), &option);
  if (result != OH_IPC_SUCCESS) {
    LOG(ERROR) << "OHOS GPU child: widget " << state.widget
               << " not delivered, error " << result;
    return false;
  }
  return true;
}

void ForwardOhosSurfacesLocked(BrowserSide& side)
    EXCLUSIVE_LOCKS_REQUIRED(side.ipc_lock) {
  side.ipc_lock.AssertAcquired();
  OHIPCRemoteProxy* proxy = nullptr;
  uint64_t generation = 0;
  {
    base::AutoLock lock(side.lock);
    proxy = side.proxy;
    generation = side.proxy_generation;
  }
  if (!proxy) {
    return;
  }
  if (side.sent_generation != generation) {
    side.sent.clear();
    side.sent_generation = generation;
  }
  const std::vector<OhosGpuChildWidgetState> states =
      SnapshotOhosSurfacesForGpuChild();
  base::ScopedClosureRunner release_windows(base::BindOnce(
      [](std::vector<OhosGpuChildWidgetState> captured) {
        for (const OhosGpuChildWidgetState& state : captured) {
          if (state.window) {
            OH_NativeWindow_NativeObjectUnreference(
                static_cast<OHNativeWindow*>(state.window));
          }
        }
      },
      states));
  std::map<gfx::AcceleratedWidget, OhosGpuChildWidgetState> present_now;
  for (const OhosGpuChildWidgetState& state : states) {
    present_now[state.widget] = state;
    auto sent = side.sent.find(state.widget);
    const bool is_new = sent == side.sent.end();
    if (!is_new && SameState(sent->second, state)) {
      continue;
    }
    if (SendWidgetState(proxy, state, /*present=*/true,
                        is_new || sent->second.window != state.window)) {
      side.sent[state.widget] = state;
    }
  }
  for (auto it = side.sent.begin(); it != side.sent.end();) {
    if (present_now.contains(it->first)) {
      ++it;
      continue;
    }
    if (SendWidgetState(proxy, it->second, /*present=*/false,
                        /*window_changed=*/false)) {
      it = side.sent.erase(it);
    } else {
      ++it;
    }
  }
}

// Whether the GPU child works is noted on disk for the next launch, which
// keeps the GPU in the browser process once when it did not (see
// ohos_chrome_main_runner.cc) and removes the note, so the launch after
// that tries again.
//
// A child that cannot be started is only half of it. The other half is a
// child that starts and then dies -- the GPU crashing on initialisation --
// which Chromium answers by starting another, several times, and then one
// with --use-gl=disabled that survives and draws nothing. None of those
// launches fails. So the note is written whenever a child is started and
// taken back only when that child has been up for kGpuChildSettled with no
// other launch after it, and never once Chromium has fallen back to
// running without GL.
constexpr base::TimeDelta kGpuChildSettled = base::Seconds(10);

base::FilePath GpuChildFailedMarker() {
  const base::FilePath user_data_dir =
      base::CommandLine::ForCurrentProcess()->GetSwitchValuePath(
          "user-data-dir");
  return user_data_dir.empty()
             ? base::FilePath()
             : user_data_dir.Append(kOhosGpuChildFailedMarker);
}

struct LaunchHistory {
  // Serialize marker writes and deletion with generation changes.
  base::Lock marker_lock;
  // A start that failed outright: not tried again in this run. Chromium
  // retries a failed launch many times, and each retry here was a new
  // native child -- the system counted fifty.
  bool start_failed = false;
  // Chromium has given up on GL in the child for this run. Read from the
  // thread the settling check runs on, as is the generation.
  std::atomic<bool> fell_back{false};
  std::atomic<uint64_t> generation{0};
};

LaunchHistory& History() {
  static base::NoDestructor<LaunchHistory> history;
  return *history;
}

void NoteGpuChildInDoubt() {
  const base::FilePath marker = GpuChildFailedMarker();
  if (!marker.empty() && !base::WriteFile(marker, "")) {
    LOG(ERROR) << "OHOS GPU child: could not note the attempt for next launch";
  }
}

void ClearGpuChildDoubtIfSettled(uint64_t generation) {
  auto& history = History();
  base::AutoLock lock(history.marker_lock);
  // A stale generation only means a later launch took over. Do not delete its
  // marker, even if this check was already queued when that launch began.
  if (history.generation.load() != generation || history.fell_back.load() ||
      history.start_failed) {
    return;
  }
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          base::internal::kOhosPhoneFork) &&
      !OhosPhoneGpuHasPresented()) {
    // Starting in the background can delay the first frame beyond ten seconds.
    // Keep the failure guard until a frame arrives, but retry: a one-shot check
    // would leave a healthy GPU marked failed for the next app launch.
    base::ThreadPool::PostDelayedTask(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(&ClearGpuChildDoubtIfSettled, generation),
        base::Seconds(1));
    return;
  }
  const base::FilePath marker = GpuChildFailedMarker();
  if (!marker.empty()) {
    base::DeleteFile(marker);
  }
  LOG(WARNING) << "OHOS GPU child: settled";
}

base::ProcessId StartGpuChild(const std::string& encoded_params,
                              const std::vector<std::pair<int, int>>& fds) {
  BrowserSide& side = Browser();
  uint64_t output_generation;
  {
    base::AutoLock lock(side.lock);
    output_generation = ++side.output_generation;
    side.output_failed = false;
    ResetOhosVerifiedWsiOutputs();
  }
  OHIPCRemoteProxy* proxy = nullptr;
  {
    base::AutoLock start_lock(side.start_lock);
    if (side.start_proxy) {
      OH_IPCRemoteProxy_Destroy(side.start_proxy);
      side.start_proxy = nullptr;
    }
    side.started.Reset();
    side.awaiting_start = true;
    side.start_error = 0;
    const int result =
        OH_Ability_CreateNativeChildProcess(kGpuChildLibrary,
                                            &OnGpuChildStarted);
    if (result != NCP_NO_ERROR) {
      side.awaiting_start = false;
      LOG(ERROR) << "OHOS GPU child: start refused, error " << result;
      return base::kNullProcessId;
    }
  }
  if (!side.started.TimedWait(kStartTimeout)) {
    OHIPCRemoteProxy* timed_out_proxy = nullptr;
    {
      base::AutoLock start_lock(side.start_lock);
      side.awaiting_start = false;
      timed_out_proxy = std::exchange(side.start_proxy, nullptr);
    }
    if (timed_out_proxy) {
      OH_IPCRemoteProxy_Destroy(timed_out_proxy);
    }
    LOG(ERROR) << "OHOS GPU child: no answer from the system";
    return base::kNullProcessId;
  }
  {
    base::AutoLock start_lock(side.start_lock);
    proxy = std::exchange(side.start_proxy, nullptr);
    if (side.start_error != NCP_NO_ERROR || !proxy) {
      LOG(ERROR) << "OHOS GPU child: start failed, error "
                 << side.start_error;
      if (proxy) {
        OH_IPCRemoteProxy_Destroy(proxy);
      }
      return base::kNullProcessId;
    }
  }

  // The command line and descriptors the other kind of child receives from
  // OH_Ability_StartNativeChildProcess, here sent after the fact. The reply
  // carries the child's pid, which the start callback does not.
  ScopedParcel data(OH_IPCParcel_Create());
  ScopedParcel reply(OH_IPCParcel_Create());
  bool written = data && reply &&
                 OH_IPCParcel_WriteString(data.get(), encoded_params.c_str()) ==
                     OH_IPC_SUCCESS &&
                 OH_IPCParcel_WriteInt32(data.get(),
                                         static_cast<int32_t>(fds.size())) ==
                     OH_IPC_SUCCESS;
  for (const auto& [source_fd, destination_fd] : fds) {
    written = written &&
              OH_IPCParcel_WriteInt32(data.get(), destination_fd) ==
                  OH_IPC_SUCCESS &&
              OH_IPCParcel_WriteFileDescriptor(data.get(), source_fd) ==
                  OH_IPC_SUCCESS;
  }
  // Whether Skia was asked to use Vulkan, which the GPU process's own
  // command line does not say: Chromium carries it in the encoded
  // --gpu-preferences, not as --use-vulkan. The child reads this to decide
  // whether to probe Vulkan before starting.
  const bool wants_vulkan =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "use-vulkan") == "native";
  const bool wants_output_caps =
      wants_vulkan ||
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "use-angle") == "vulkan";
  written = written &&
            OH_IPCParcel_WriteInt32(data.get(), wants_vulkan) == OH_IPC_SUCCESS &&
            OH_IPCParcel_WriteInt32(data.get(), wants_output_caps) ==
                OH_IPC_SUCCESS;
  if (wants_output_caps) {
    auto* receiver = OutputCapabilityReceiver();
    written = written && receiver &&
              OH_IPCParcel_WriteInt64(data.get(), static_cast<int64_t>(output_generation)) == OH_IPC_SUCCESS &&
              OH_IPCParcel_WriteRemoteStub(data.get(), receiver) == OH_IPC_SUCCESS;
  }

  OHIPCDeathRecipient* recipient = nullptr;
  if (wants_output_caps) {
    auto* context = new uint64_t(output_generation);
    recipient = OH_IPCDeathRecipient_Create(
        &OnGpuOutputDied, &DestroyGpuOutputContext, context);
    if (!recipient) {
      delete context;
    } else if (OH_IPCRemoteProxy_AddDeathRecipient(proxy, recipient) !=
               OH_IPC_SUCCESS) {
      OH_IPCDeathRecipient_Destroy(recipient);
      recipient = nullptr;
    }
  }
  if (wants_output_caps && !recipient)
    LOG(ERROR) << "OHOS WSI: no death observer; browser capabilities remain SDR";

  base::AutoLock ipc_lock(side.ipc_lock);
  OHIPCRemoteProxy* old_proxy = nullptr;
  OHIPCDeathRecipient* old_recipient = nullptr;
  {
    base::AutoLock lock(side.lock);
    old_proxy = side.proxy;
    old_recipient = side.death_recipient;
    side.proxy = proxy;
    side.death_recipient = recipient;
    ++side.proxy_generation;
  }
  side.sent.clear();
  if (old_proxy) {
    if (old_recipient) {
      OH_IPCRemoteProxy_RemoveDeathRecipient(old_proxy, old_recipient);
      OH_IPCDeathRecipient_Destroy(old_recipient);
    }
    OH_IPCRemoteProxy_Destroy(old_proxy);
  }

  const OH_IPC_MessageOption option = SyncOption();
  int32_t pid = 0;
  if (!written ||
      OH_IPCRemoteProxy_SendRequest(proxy, kBootstrap, data.get(), reply.get(),
                                    &option) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(reply.get(), &pid) != OH_IPC_SUCCESS ||
      pid <= 0) {
    LOG(ERROR) << "OHOS GPU child: bootstrap not delivered";
    {
      base::AutoLock lock(side.lock);
      if (side.proxy == proxy) {
        side.proxy = nullptr;
        side.death_recipient = nullptr;
        ++side.proxy_generation;
      }
      if (side.output_generation == output_generation) {
        ++side.output_generation;
        side.output_failed = true;
      }
    }
    if (recipient) {
      OH_IPCRemoteProxy_RemoveDeathRecipient(proxy, recipient);
      OH_IPCDeathRecipient_Destroy(recipient);
    }
    OH_IPCRemoteProxy_Destroy(proxy);
    return base::kNullProcessId;
  }
  LOG(WARNING) << "OHOS GPU child: started pid=" << pid;
  ForwardOhosSurfacesLocked(side);
  return pid;
}

// Registered with base as the way to start --type=gpu-process.
base::ProcessId LaunchGpuChild(const std::string& encoded_params,
                               const std::vector<std::pair<int, int>>& fds) {
  LaunchHistory& history = History();
  uint64_t generation;
  {
    base::AutoLock lock(history.marker_lock);
    if (history.start_failed) {
      return base::kNullProcessId;
    }
    // The launch after the last GL mode has failed. It is still a child worth
    // starting, but it must not clear the failure guard for the next app run.
    if (encoded_params.find("--use-gl=disabled") != std::string::npos) {
      history.fell_back = true;
    }
    generation = ++history.generation;
    NoteGpuChildInDoubt();
  }
  const bool phone_fork = base::CommandLine::ForCurrentProcess()->HasSwitch(
      base::internal::kOhosPhoneFork);
  const base::ProcessId pid = phone_fork
                                  ? LaunchOhosPhoneGpuChild(encoded_params, fds)
                                  : StartGpuChild(encoded_params, fds);
  if (pid == base::kNullProcessId) {
    base::AutoLock lock(history.marker_lock);
    history.start_failed = true;
    return pid;
  }
  base::ThreadPool::PostDelayedTask(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(&ClearGpuChildDoubtIfSettled, generation),
      kGpuChildSettled);
  return pid;
}

// --- GPU process. ---------------------------------------------------------

struct MirrorRecord {
  OhosNativeSurface surface;
  // The browser's pointer for the window this one was read from, to tell a
  // new window from the same one sent again.
  uint64_t browser_window = 0;
  bool anchored = false;
  bool expected = false;
  int32_t application_window_id = 0;
};

struct ChildSide {
  base::Lock lock;
  base::ConditionVariable changed{&lock};
  bool is_child GUARDED_BY(lock) = false;
  bool bootstrapped GUARDED_BY(lock) = false;
  bool wants_vulkan GUARDED_BY(lock) = false;
  OHIPCRemoteProxy* output_receiver GUARDED_BY(lock) = nullptr;
  uint64_t output_generation GUARDED_BY(lock) = 0;
  std::string encoded_params GUARDED_BY(lock);
  std::vector<std::pair<int, int>> fds GUARDED_BY(lock);
  std::map<gfx::AcceleratedWidget, MirrorRecord> mirror GUARDED_BY(lock);
};

ChildSide& Child() {
  static base::NoDestructor<ChildSide> side;
  return *side;
}

int HandleBootstrap(const OHIPCParcel* data, OHIPCParcel* reply) {
  const char* params = OH_IPCParcel_ReadString(data);
  int32_t count = 0;
  if (!params || OH_IPCParcel_ReadInt32(data, &count) != OH_IPC_SUCCESS ||
      count < 0 || count > 16) {
    return kBadRequest;
  }
  std::vector<std::pair<int, base::ScopedFD>> owned_fds;
  owned_fds.reserve(count);
  for (int32_t index = 0; index < count; ++index) {
    int32_t destination_fd = -1;
    int32_t fd = -1;
    if (OH_IPCParcel_ReadInt32(data, &destination_fd) != OH_IPC_SUCCESS ||
        OH_IPCParcel_ReadFileDescriptor(data, &fd) != OH_IPC_SUCCESS || fd < 0) {
      if (fd >= 0) {
        close(fd);
      }
      return kBadRequest;
    }
    owned_fds.emplace_back(destination_fd, base::ScopedFD(fd));
  }
  int32_t wants_vulkan = 0;
  int32_t has_output_receiver = 0;
  int64_t output_generation = 0;
  if (OH_IPCParcel_ReadInt32(data, &wants_vulkan) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &has_output_receiver) != OH_IPC_SUCCESS) {
    return kBadRequest;
  }
  OHIPCRemoteProxy* receiver = nullptr;
  if (has_output_receiver) {
    if (OH_IPCParcel_ReadInt64(data, &output_generation) != OH_IPC_SUCCESS ||
        output_generation <= 0) {
      return kBadRequest;
    }
    receiver = OH_IPCParcel_ReadRemoteProxy(data);
    if (!receiver) {
      return kBadRequest;
    }
  }
  ChildSide& side = Child();
  {
    base::AutoLock lock(side.lock);
    if (side.bootstrapped) {
      if (receiver)
        OH_IPCRemoteProxy_Destroy(receiver);
      return kBadRequest;
    }
    side.output_receiver = receiver;
    side.output_generation = static_cast<uint64_t>(output_generation);
    side.wants_vulkan = wants_vulkan != 0;
    side.encoded_params = params;
    side.fds.reserve(owned_fds.size());
    for (auto& [destination_fd, scoped_fd] : owned_fds) {
      side.fds.emplace_back(destination_fd, scoped_fd.release());
    }
    side.bootstrapped = true;
    side.changed.Broadcast();
  }
  return OH_IPCParcel_WriteInt32(reply, getpid());
}

int HandleWidgetState(const OHIPCParcel* data) {
  int64_t widget = 0;
  int32_t present = 0;
  int64_t browser_window = 0;
  int32_t x = 0, y = 0, width = 0, height = 0;
  float density = 1.0f;
  int32_t anchored = 0, expected = 0, application_window_id = 0;
  int32_t has_window = 0;
  if (OH_IPCParcel_ReadInt64(data, &widget) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &present) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt64(data, &browser_window) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &x) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &y) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &width) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &height) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadFloat(data, &density) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &anchored) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &expected) != OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &application_window_id) !=
          OH_IPC_SUCCESS ||
      OH_IPCParcel_ReadInt32(data, &has_window) != OH_IPC_SUCCESS) {
    return kBadRequest;
  }
  OHNativeWindow* window = nullptr;
  if (has_window && (OH_NativeWindow_ReadFromParcel(
                         const_cast<OHIPCParcel*>(data), &window) != 0 ||
                     !window)) {
    LOG(ERROR) << "OHOS GPU child: widget " << widget
               << " arrived without a readable window";
    window = nullptr;
  }

  OHNativeWindow* unref_replaced = nullptr;
  OHNativeWindow* unref_unused = nullptr;
  {
    ChildSide& side = Child();
    base::AutoLock lock(side.lock);
    const auto key = static_cast<gfx::AcceleratedWidget>(widget);
    if (!present) {
      unref_unused = window;
      auto it = side.mirror.find(key);
      if (it != side.mirror.end()) {
        unref_replaced = static_cast<OHNativeWindow*>(it->second.surface.window);
        side.mirror.erase(it);
      }
      side.changed.Broadcast();
    } else {
      MirrorRecord& record = side.mirror[key];
      if (!browser_window) {
        unref_unused = window;
        unref_replaced = static_cast<OHNativeWindow*>(record.surface.window);
        record.surface.window = nullptr;
      } else if (window) {
        if (record.surface.window != window) {
          unref_replaced = static_cast<OHNativeWindow*>(record.surface.window);
          record.surface.window = window;
        } else {
          unref_unused = window;
        }
      }
      record.browser_window = static_cast<uint64_t>(browser_window);
      record.surface.bounds = gfx::Rect(x, y, width, height);
      record.surface.density = density;
      record.anchored = anchored;
      record.expected = expected;
      record.application_window_id = application_window_id;
      side.changed.Broadcast();
    }
  }
  if (unref_unused) {
    OH_NativeWindow_NativeObjectUnreference(unref_unused);
  }
  if (unref_replaced) {
    OH_NativeWindow_NativeObjectUnreference(unref_replaced);
  }
  return OH_IPC_SUCCESS;
}

int OnRemoteRequest(uint32_t code,
                    const OHIPCParcel* data,
                    OHIPCParcel* reply,
                    void*) {
  switch (code) {
    case kBootstrap:
      return HandleBootstrap(data, reply);
    case kWidgetState:
      return HandleWidgetState(data);
    default:
      return kBadRequest;
  }
}

}  // namespace

bool ReportOhosWsiOutputCapabilities(gfx::AcceleratedWidget widget,
                                    bool hdr, bool p3) {
  if (IsOhosPhoneGpuChild())
    return false;
  if (!IsOhosGpuChildProcess()) {
    if (widget == gfx::kNullAcceleratedWidget)
      ResetOhosVerifiedWsiOutputs();
    else
      SetOhosVerifiedWsiOutput(widget, hdr, p3);
    return true;
  }
  OHIPCRemoteProxy* receiver;
  uint64_t generation;
  {
    auto& side = Child();
    base::AutoLock lock(side.lock);
    receiver = side.output_receiver;
    generation = side.output_generation;
  }
  // Bootstrap is immutable. Do not hold Child::lock during reverse IPC:
  // the browser may be forwarding a window update in the other direction.
  ScopedParcel data(OH_IPCParcel_Create());
  ScopedParcel reply(OH_IPCParcel_Create());
  if (!receiver || !data || !reply ||
      OH_IPCParcel_WriteInt64(data.get(), static_cast<int64_t>(generation)) != OH_IPC_SUCCESS ||
      OH_IPCParcel_WriteInt64(data.get(), static_cast<int64_t>(widget)) != OH_IPC_SUCCESS ||
      OH_IPCParcel_WriteInt32(data.get(), hdr) != OH_IPC_SUCCESS ||
      OH_IPCParcel_WriteInt32(data.get(), p3) != OH_IPC_SUCCESS)
    return false;
  const auto option = SyncOption();
  return OH_IPCRemoteProxy_SendRequest(receiver, kOutputCapabilities, data.get(),
                                        reply.get(), &option) == OH_IPC_SUCCESS;
}

void InstallOhosGpuChildLauncher() {
  base::internal::SetOhosGpuChildLauncher(&LaunchGpuChild);
}

void ForwardOhosSurfacesToGpuChild() {
  BrowserSide& side = Browser();
  base::AutoLock ipc_lock(side.ipc_lock);
  ForwardOhosSurfacesLocked(side);
}

void NotifyOhosPhoneGpuFirstFramePresented() {
  const uint64_t generation = History().generation.load();
  if (generation == 0) {
    return;
  }
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(&ClearGpuChildDoubtIfSettled, generation));
}

namespace {

bool ForwardGpuChildLogToHilog(int severity,
                               const char*,
                               int,
                               size_t,
                               const std::string& message) {
  LogLevel level = LOG_INFO;
  if (severity >= logging::LOGGING_FATAL) {
    level = LOG_FATAL;
  } else if (severity >= logging::LOGGING_ERROR) {
    level = LOG_ERROR;
  } else if (severity >= logging::LOGGING_WARNING) {
    level = LOG_WARN;
  }
  OH_LOG_Print(LOG_APP, level, 0xc233, "ChromiumGpu", "%{public}s",
               message.c_str());
  // Let Chromium's own destinations have it too, whatever they are.
  return false;
}

}  // namespace

void AttachOhosGpuChildLogging() {
  // GpuMain has already installed its deferred log handler before Ozone GPU
  // initialization. Keep it in a phone fork child: direct hilog writes from
  // this child can disappear, whereas Viz later relays the queued messages
  // through the browser. Replacing it here loses all GL/Dawn startup logs.
  if (IsOhosPhoneGpuChild() && logging::GetLogMessageHandler()) {
    LOG(WARNING) << "OHOS phone GPU: retaining deferred startup logging";
    return;
  }
  logging::SetLogMessageHandler(&ForwardGpuChildLogToHilog);
  logging::SetMinLogLevel(
      std::min(logging::GetMinLogLevel(), logging::LOGGING_WARNING));
  LOG(WARNING) << "OHOS GPU child: logging reattached";
}

bool IsOhosGpuChildProcess() {
  if (IsOhosPhoneGpuChild())
    return true;
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  return side.is_child;
}

std::optional<OhosNativeSurface> GetOhosGpuChildSurface(
    gfx::AcceleratedWidget widget) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  auto it = side.mirror.find(widget);
  if (it == side.mirror.end()) {
    return std::nullopt;
  }
  return it->second.surface;
}

std::optional<OhosNativeSurface> AcquireOhosGpuChildSurface(
    gfx::AcceleratedWidget widget) {
  auto& side = Child();
  base::AutoLock lock(side.lock);
  const auto it = side.mirror.find(widget);
  if (it == side.mirror.end() || !it->second.surface.window)
    return std::nullopt;
  OH_NativeWindow_NativeObjectReference(it->second.surface.window);
  return it->second.surface;
}

bool IsOhosGpuChildSurfaceExpected(gfx::AcceleratedWidget widget) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  auto it = side.mirror.find(widget);
  return it != side.mirror.end() && it->second.expected;
}

bool IsOhosGpuChildAnchored(gfx::AcceleratedWidget widget) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  auto it = side.mirror.find(widget);
  return it != side.mirror.end() && it->second.anchored;
}

std::optional<OhosNativeSurface> WaitForOhosGpuChildSurface(
    gfx::AcceleratedWidget widget,
    base::TimeDelta timeout) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  const base::TimeTicks deadline = base::TimeTicks::Now() + timeout;
  while (true) {
    auto it = side.mirror.find(widget);
    if (it == side.mirror.end() || !it->second.expected) {
      return std::nullopt;
    }
    if (it->second.surface.window) {
      return it->second.surface;
    }
    const base::TimeDelta remaining = deadline - base::TimeTicks::Now();
    if (remaining <= base::TimeDelta()) {
      return std::nullopt;
    }
    side.changed.TimedWait(remaining);
  }
}

std::optional<OhosNativeSurface> WaitAndAcquireOhosGpuChildSurface(
    gfx::AcceleratedWidget widget,
    base::TimeDelta timeout) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  const base::TimeTicks deadline = base::TimeTicks::Now() + timeout;
  while (true) {
    auto it = side.mirror.find(widget);
    if (it == side.mirror.end() || !it->second.expected) {
      return std::nullopt;
    }
    if (it->second.surface.window) {
      OH_NativeWindow_NativeObjectReference(it->second.surface.window);
      return it->second.surface;
    }
    const base::TimeDelta remaining = deadline - base::TimeTicks::Now();
    if (remaining <= base::TimeDelta()) {
      return std::nullopt;
    }
    side.changed.TimedWait(remaining);
  }
}

int32_t GetOhosGpuChildApplicationWindowId(gfx::AcceleratedWidget widget) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  auto it = side.mirror.find(widget);
  return it == side.mirror.end() ? 0 : it->second.application_window_id;
}

void* CreateOhosGpuChildStub() {
  ChildSide& side = Child();
  {
    base::AutoLock lock(side.lock);
    side.is_child = true;
  }
  return OH_IPCRemoteStub_Create(kStubDescriptor, &OnRemoteRequest,
                                 /*destroyCallback=*/nullptr,
                                 /*userData=*/nullptr);
}

void ProbeOhosGpuChildEgl() {
  // Which process this is to the system: a GPU denied by the sandbox shows
  // up here, not as an EGL error.
  std::string security_context;
  base::ReadFileToString(base::FilePath("/proc/self/attr/current"),
                         &security_context);
  LOG(WARNING) << "OHOS GPU child probe: uid=" << getuid()
               << " context=" << security_context;

  // By dlopen, as ANGLE's FunctionsEGLDL loads them, so nothing here links
  // against the system's GL and nothing clashes with ANGLE's own libraries.
  void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
  void* gles = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
  LOG(WARNING) << "OHOS GPU child probe: libEGL=" << (egl ? "ok" : dlerror())
               << " libGLESv3=" << (gles ? "ok" : "missing");
  if (!egl || !gles) {
    return;
  }
  using GetDisplay = void* (*)(void*);
  using Initialize = unsigned (*)(void*, int*, int*);
  using GetError = int (*)();
  using ChooseConfig = unsigned (*)(void*, const int*, void**, int, int*);
  using CreatePbuffer = void* (*)(void*, void*, const int*);
  using CreateContext = void* (*)(void*, void*, void*, const int*);
  using MakeCurrent = unsigned (*)(void*, void*, void*, void*);
  using DestroySurface = unsigned (*)(void*, void*);
  using DestroyContext = unsigned (*)(void*, void*);
  using GetString = const unsigned char* (*)(unsigned);
  auto get_display = reinterpret_cast<GetDisplay>(dlsym(egl, "eglGetDisplay"));
  auto initialize = reinterpret_cast<Initialize>(dlsym(egl, "eglInitialize"));
  auto get_error = reinterpret_cast<GetError>(dlsym(egl, "eglGetError"));
  auto choose_config =
      reinterpret_cast<ChooseConfig>(dlsym(egl, "eglChooseConfig"));
  auto create_pbuffer =
      reinterpret_cast<CreatePbuffer>(dlsym(egl, "eglCreatePbufferSurface"));
  auto create_context =
      reinterpret_cast<CreateContext>(dlsym(egl, "eglCreateContext"));
  auto make_current =
      reinterpret_cast<MakeCurrent>(dlsym(egl, "eglMakeCurrent"));
  auto destroy_surface =
      reinterpret_cast<DestroySurface>(dlsym(egl, "eglDestroySurface"));
  auto destroy_context =
      reinterpret_cast<DestroyContext>(dlsym(egl, "eglDestroyContext"));
  auto get_string = reinterpret_cast<GetString>(dlsym(gles, "glGetString"));
  if (!get_display || !initialize || !get_error || !choose_config ||
      !create_pbuffer || !create_context || !make_current || !get_string) {
    LOG(WARNING) << "OHOS GPU child probe: an EGL or GLES entry is missing";
    return;
  }

  // Where each entry point lives, reached the way this probe reaches it and
  // the way ANGLE did: through eglGetProcAddress. A different library for
  // the same name is a dispatch that bypasses the wrapper.
  using GetProcAddress = void* (*)(const char*);
  auto get_proc_address =
      reinterpret_cast<GetProcAddress>(dlsym(egl, "eglGetProcAddress"));
  auto where = [](void* function) {
    Dl_info info = {};
    return function && dladdr(function, &info) && info.dli_fname
               ? std::string(info.dli_fname)
               : std::string(function ? "?" : "null");
  };
  for (const char* name : {"eglMakeCurrent", "glGetString"}) {
    void* exported = dlsym(strncmp(name, "egl", 3) == 0 ? egl : gles, name);
    void* resolved = get_proc_address ? get_proc_address(name) : nullptr;
    LOG(WARNING) << "OHOS GPU child probe: " << name
                 << " exported=" << where(exported)
                 << " via_getprocaddress=" << where(resolved)
                 << " same=" << (exported == resolved);
  }

  constexpr int kNone = 0x3038;               // EGL_NONE
  constexpr int kSurfaceType = 0x3033;        // EGL_SURFACE_TYPE
  constexpr int kPbufferBit = 0x0001;         // EGL_PBUFFER_BIT
  constexpr int kRenderableType = 0x3040;     // EGL_RENDERABLE_TYPE
  constexpr int kOpenGLES3Bit = 0x0040;       // EGL_OPENGL_ES3_BIT
  constexpr int kWidth = 0x3057;              // EGL_WIDTH
  constexpr int kHeight = 0x3056;             // EGL_HEIGHT
  constexpr int kClientVersion = 0x3098;      // EGL_CONTEXT_CLIENT_VERSION
  constexpr unsigned kVendor = 0x1F00;        // GL_VENDOR
  constexpr unsigned kRenderer = 0x1F01;      // GL_RENDERER
  constexpr unsigned kVersion = 0x1F02;       // GL_VERSION

  void* display = get_display(nullptr);
  int major = 0;
  int minor = 0;
  const unsigned initialized =
      display ? initialize(display, &major, &minor) : 0;
  LOG(WARNING) << "OHOS GPU child probe: display=" << (display ? "ok" : "none")
               << " initialize=" << initialized << " version=" << major << "."
               << minor << " error=0x" << std::hex << get_error();
  if (!initialized) {
    return;
  }
  const int config_attributes[] = {kSurfaceType, kPbufferBit, kRenderableType,
                                   kOpenGLES3Bit, kNone};
  void* config = nullptr;
  int config_count = 0;
  const unsigned chosen =
      choose_config(display, config_attributes, &config, 1, &config_count);
  const int pbuffer_attributes[] = {kWidth, 1, kHeight, 1, kNone};
  void* surface =
      chosen && config_count ? create_pbuffer(display, config,
                                              pbuffer_attributes)
                             : nullptr;
  const int context_attributes[] = {kClientVersion, 3, kNone};
  void* context = chosen && config_count
                      ? create_context(display, config, nullptr,
                                       context_attributes)
                      : nullptr;
  const unsigned current =
      surface && context ? make_current(display, surface, surface, context)
                         : 0;
  LOG(WARNING) << "OHOS GPU child probe: configs=" << config_count
               << " pbuffer=" << (surface ? "ok" : "none")
               << " context=" << (context ? "ok" : "none")
               << " current=" << current << " error=0x" << std::hex
               << get_error();
  if (current) {
    auto text = [&](unsigned name) {
      const unsigned char* value = get_string(name);
      return value ? std::string(reinterpret_cast<const char*>(value))
                   : std::string("(null)");
    };
    LOG(WARNING) << "OHOS GPU child probe: vendor=" << text(kVendor)
                 << " renderer=" << text(kRenderer)
                 << " version=" << text(kVersion);
    make_current(display, nullptr, nullptr, nullptr);
  }
  if (surface && destroy_surface) {
    destroy_surface(display, surface);
  }
  if (context && destroy_context) {
    destroy_context(display, context);
  }
}

bool OhosGpuChildWantsVulkan() {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  return side.wants_vulkan;
}

void ProbeOhosGpuChildVulkan() {
  void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!loader) {
    LOG(WARNING) << "OHOS GPU child Vulkan probe: no libvulkan.so: "
                 << dlerror();
    return;
  }
  auto get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      dlsym(loader, "vkGetInstanceProcAddr"));
  if (!get_instance_proc) {
    LOG(WARNING) << "OHOS GPU child Vulkan probe: no vkGetInstanceProcAddr";
    return;
  }
  auto enumerate_instance_extensions =
      reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
          get_instance_proc(nullptr,
                            "vkEnumerateInstanceExtensionProperties"));
  auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
      get_instance_proc(nullptr, "vkCreateInstance"));
  if (!enumerate_instance_extensions || !create_instance) {
    LOG(WARNING) << "OHOS GPU child Vulkan probe: loader entry points missing";
    return;
  }

  uint32_t extension_count = 0;
  enumerate_instance_extensions(nullptr, &extension_count, nullptr);
  std::vector<VkExtensionProperties> extensions(extension_count);
  enumerate_instance_extensions(nullptr, &extension_count, extensions.data());
  bool has_surface = false;
  bool has_ohos_surface = false;
  for (const VkExtensionProperties& extension : extensions) {
    has_surface |= strcmp(extension.extensionName, "VK_KHR_surface") == 0;
    has_ohos_surface |=
        strcmp(extension.extensionName, "VK_OHOS_surface") == 0;
  }
  LOG(WARNING) << "OHOS GPU child Vulkan probe: instance extensions="
               << extension_count << " VK_KHR_surface=" << has_surface
               << " VK_OHOS_surface=" << has_ohos_surface;
  if (!has_surface || !has_ohos_surface) {
    return;
  }

  const char* const instance_extensions[] = {"VK_KHR_surface",
                                             "VK_OHOS_surface"};
  VkApplicationInfo application = {};
  application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo instance_info = {};
  instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_info.pApplicationInfo = &application;
  instance_info.enabledExtensionCount = 2;
  instance_info.ppEnabledExtensionNames = instance_extensions;
  VkInstance instance = VK_NULL_HANDLE;
  const VkResult created = create_instance(&instance_info, nullptr, &instance);
  LOG(WARNING) << "OHOS GPU child Vulkan probe: vkCreateInstance=" << created;
  if (created != VK_SUCCESS) {
    return;
  }

  auto enumerate_devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
      get_instance_proc(instance, "vkEnumeratePhysicalDevices"));
  auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      get_instance_proc(instance, "vkGetPhysicalDeviceProperties"));
  auto enumerate_device_extensions =
      reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
          get_instance_proc(instance, "vkEnumerateDeviceExtensionProperties"));
  auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
      get_instance_proc(instance, "vkDestroyInstance"));
  uint32_t device_count = 0;
  if (enumerate_devices) {
    enumerate_devices(instance, &device_count, nullptr);
  }
  std::vector<VkPhysicalDevice> devices(device_count);
  if (device_count) {
    enumerate_devices(instance, &device_count, devices.data());
  }
  LOG(WARNING) << "OHOS GPU child Vulkan probe: physical devices="
               << device_count;
  for (VkPhysicalDevice device : devices) {
    VkPhysicalDeviceProperties properties = {};
    if (get_properties) {
      get_properties(device, &properties);
    }
    uint32_t count = 0;
    bool has_swapchain = false;
    if (enumerate_device_extensions) {
      enumerate_device_extensions(device, nullptr, &count, nullptr);
      std::vector<VkExtensionProperties> device_extensions(count);
      enumerate_device_extensions(device, nullptr, &count,
                                  device_extensions.data());
      for (const VkExtensionProperties& extension : device_extensions) {
        has_swapchain |=
            strcmp(extension.extensionName, "VK_KHR_swapchain") == 0;
      }
    }
    LOG(WARNING) << "OHOS GPU child Vulkan probe: device="
                 << properties.deviceName << " api="
                 << VK_API_VERSION_MAJOR(properties.apiVersion) << "."
                 << VK_API_VERSION_MINOR(properties.apiVersion) << "."
                 << VK_API_VERSION_PATCH(properties.apiVersion)
                 << " driver=0x" << std::hex << properties.driverVersion
                 << std::dec << " type=" << properties.deviceType
                 << " VK_KHR_swapchain=" << has_swapchain;
  }
  if (destroy_instance) {
    destroy_instance(instance, nullptr);
  }
}

bool WaitForOhosGpuChildBootstrap(std::string* encoded_params,
                                  std::vector<std::pair<int, int>>* fds) {
  ChildSide& side = Child();
  base::AutoLock lock(side.lock);
  const base::TimeTicks deadline = base::TimeTicks::Now() + kBootstrapTimeout;
  while (!side.bootstrapped) {
    const base::TimeDelta remaining = deadline - base::TimeTicks::Now();
    if (remaining <= base::TimeDelta()) {
      return false;
    }
    side.changed.TimedWait(remaining);
  }
  *encoded_params = side.encoded_params;
  *fds = std::move(side.fds);
  side.fds.clear();
  return true;
}

}  // namespace ui
