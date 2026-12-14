// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license in LICENSE.
// Standalone NDK (__h ABI), never linked as Chromium __Cr C++ objects.
#include <IPCKit/ipc_cparcel.h>
#include <arkui/native_interface.h>
#include <arkui/native_node.h>
#include <arkui/native_render.h>
#include <dlfcn.h>
#include <hilog/log.h>
#include <native_buffer/native_buffer.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <uv.h>
#include <cerrno>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include "ohos_overlay_transport.h"
#include "ohos_overlay_host_channel.h"
#include "ohos_rs_overlay_backend.h"

namespace ui::ohos_overlay {
namespace {
// Attach results are bounded startup diagnostics, needed even in release builds
// to distinguish a safe ABI fallback from a video candidate rejection.
template <typename... Args>
void HostLog(const char* format, Args... args) {
  static auto print = reinterpret_cast<decltype(&OH_LOG_Print)>(
      dlsym(RTLD_DEFAULT, "OH_LOG_Print"));
  if (print)
    print(LOG_APP, LOG_WARN, 0xD003F01, "LumieOverlayHost", format, args...);
}
struct Video {
  void* native;
  uint32_t flags;
  void* context;
  void (*release)(void*);
  ~Video() { release(context); }
};
std::mutex mutex;
std::map<uint64_t, std::shared_ptr<Video>> videos;
struct Buffer {
  OH_NativeBuffer* native = nullptr;
  std::shared_ptr<Video> video;
  uint64_t content = 0;
  uint32_t color = 0;
  ~Buffer() {
    if (native)
      OH_NativeBuffer_Unreference(native);
  }
};
struct Host;
std::map<std::string, Host*>
    hosts;  // UI-owned objects; lookup/connect under mutex.
struct Host {
  std::string id;
  void* content_owner = nullptr;
  void (*release_owner)(void*) = nullptr;
  ~Host() {
    if (release_owner)
      release_owner(content_owner);
  }

  ArkUI_NodeContentHandle content = nullptr;
  ArkUI_NodeHandle node = nullptr;
  ArkUI_RenderNodeHandle render = nullptr;
  ArkUI_NativeNodeAPI_1* api = nullptr;
  uv_loop_t* loop = nullptr;
  uv_timer_t timer{};
  struct PollWatcher {
    uv_poll_t handle{};
    Host* host = nullptr;
    int fd = -1;
    bool active = false;
  };
  struct WakeHandle {
    uv_async_t handle{};
    Host* host = nullptr;
  };
  static void WakeCallback(void* context) {
    if (context)
      uv_async_send(&static_cast<WakeHandle*>(context)->handle);
  }
  PollWatcher* poll_watcher = nullptr;
  WakeHandle* wake = nullptr;
  OhosOverlayHost* session = nullptr;
  HostChannel channel;
  uint64_t owner_token = 0;
  uint64_t parent = 0;
  int32_t last_node_width = -1;
  int32_t last_node_height = -1;
  bool detached = false;             // protected by mutex
  bool disconnect_requested = false; // protected by mutex
  bool closing = false;
  bool processed = true;
  uint64_t sequence = 0;
  std::unique_ptr<WireMessage> pending;
  std::shared_ptr<Buffer> pending_buffers[2];
  std::deque<std::unique_ptr<WireMessage>> outgoing;
  std::shared_ptr<Buffer> current[2];
  uint64_t video_token = 0;
  struct Lease {
    Host* host;
    uint64_t sequence;
    unsigned plane;
    std::shared_ptr<Buffer> buffer;
  };
  void Reply(WireOp op, uint64_t seq, unsigned plane = 0, uint32_t result = 0) {
    if (channel.socket() < 0)
      return;
    if (outgoing.size() >= 64) {
      Disconnect();
      return;
    }
    auto msg = std::make_unique<WireMessage>();
    msg->packet.operation = op;
    msg->packet.sequence = seq;
    msg->packet.plane = plane;
    msg->packet.result = result;
    outgoing.push_back(std::move(msg));
  }
  static void Release(void* data) {
    std::unique_ptr<Lease> lease(static_cast<Lease*>(data));
    lease->host->Reply(WireOp::kReleased, lease->sequence, lease->plane);
  }
  void ClosePollWatcher() {
    if (!poll_watcher)
      return;
    auto* watcher = poll_watcher;
    poll_watcher = nullptr;
    watcher->host = nullptr;
    if (watcher->active) {
      uv_poll_stop(&watcher->handle);
      watcher->active = false;
    }
    uv_close(reinterpret_cast<uv_handle_t*>(&watcher->handle),
             [](uv_handle_t* h) {
               delete static_cast<PollWatcher*>(h->data);
             });
  }
  void EnsurePollWatcher() {
    const int fd = channel.socket();
    if (fd < 0 || !loop)
      return;
    if (poll_watcher && poll_watcher->fd == fd)
      return;
    ClosePollWatcher();
    auto* watcher = new PollWatcher{};
    watcher->handle.data = watcher;
    watcher->host = this;
    watcher->fd = fd;
    if (uv_poll_init(loop, &watcher->handle, fd) != 0) {
      delete watcher;
      return;
    }
    if (uv_poll_start(&watcher->handle, UV_READABLE,
                      [](uv_poll_t* h, int, int) {
                        auto* p = static_cast<PollWatcher*>(h->data);
                        if (p && p->host)
                          p->host->Tick();
                      }) != 0) {
      uv_close(reinterpret_cast<uv_handle_t*>(&watcher->handle),
               [](uv_handle_t* h) {
                 delete static_cast<PollWatcher*>(h->data);
               });
      return;
    }
    watcher->active = true;
    poll_watcher = watcher;
  }
  void UpdateTimerRate(bool active) {
    if (active) {
      uv_timer_set_repeat(&timer, 4);
      if (!uv_is_active(reinterpret_cast<const uv_handle_t*>(&timer))) {
        uv_timer_start(
            &timer,
            [](uv_timer_t* t) { static_cast<Host*>(t->data)->Tick(); }, 4, 4);
      }
    } else {
      uv_timer_stop(&timer);
    }
  }
  bool FlushOutgoing() {
    while (!outgoing.empty()) {
      if (!SendWireMessage(channel.socket(), *outgoing.front())) {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
          Disconnect();
        return false;
      }
      outgoing.pop_front();
    }
    return true;
  }
  void Disconnect() {
    ClosePollWatcher();
    channel.Disconnect();
    closing = true;
    outgoing.clear();
    pending.reset();
    pending_buffers[0].reset();
    pending_buffers[1].reset();
    current[0].reset();
    current[1].reset();
    // Close is performed by Tick, outside Session::Poll's lease destructor.
  }
  std::shared_ptr<Buffer> ImportParcel(const WireMessage& msg, bool video) {
    const auto& p = msg.packet;
    const auto& plane = video ? p.video : p.primary;
    const auto& prefix = video ? p.video_prefix : p.prefix;
    const auto& tail = video ? p.video_tail : p.tail;
    const uint32_t count = video ? p.video_fd_count : p.fd_count;
    const uint32_t bytes = video ? p.video_tail_bytes : p.tail_bytes;
    const uint32_t first_fd = video ? p.fd_count : 0;
    const uint32_t color = video ? p.video_color : 1;
    const auto& previous = current[video ? 1 : 0];
    if (plane.reuse)
      return previous && previous->content == plane.content &&
                     previous->color == color ? previous : nullptr;
    using Reader = int32_t (*)(OHIPCParcel*, OH_NativeBuffer**);
    static Reader reader = [] {
      void* library = dlopen("libnative_buffer.so", RTLD_NOW | RTLD_NOLOAD);
      auto fn = library ? reinterpret_cast<Reader>(
                              dlsym(library, "OH_NativeBuffer_ReadFromParcel"))
                        : nullptr;
      if (library)
        dlclose(library);  // The host's direct dependency keeps it loaded.
      return fn;
    }();
    using Parcel =
        std::unique_ptr<OHIPCParcel, decltype(&OH_IPCParcel_Destroy)>;
    Parcel parcel(OH_IPCParcel_Create(), &OH_IPCParcel_Destroy);
    if (!reader || !parcel ||
        OH_IPCParcel_WriteBuffer(
            parcel.get(), reinterpret_cast<const uint8_t*>(prefix.data()),
            56))
      return nullptr;
    for (unsigned i = 0; i < count; ++i)
      if (OH_IPCParcel_WriteFileDescriptor(parcel.get(), msg.fds[first_fd + i]))
        return nullptr;
    if (bytes &&
        OH_IPCParcel_WriteBuffer(parcel.get(), tail.data(), bytes))
      return nullptr;
    auto result = std::make_shared<Buffer>();
    if (reader(parcel.get(), &result->native) || !result->native)
      return nullptr;
    OH_NativeBuffer_Config config{};
    OH_NativeBuffer_GetConfig(result->native, &config);
    if (config.width != static_cast<int>(prefix[4]) ||
        config.height != static_cast<int>(prefix[6]) ||
        config.format != static_cast<int>(prefix[8]) ||
        OH_NativeBuffer_SetColorSpace(result->native, color == 2 ? OH_COLORSPACE_BT709_FULL
                                                    : OH_COLORSPACE_SRGB_FULL))
      return nullptr;
    result->content = plane.content;
    result->color = color;
    return result;
  }
  std::shared_ptr<Buffer> GetVideo(const WirePacket& p) {
    if (p.video.reuse)
      return video_token == p.video_token && current[1] &&
                     current[1]->content == p.video.content
                 ? current[1]
                 : nullptr;
    std::shared_ptr<Video> video;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto it = videos.find(p.video_token);
      if (it != videos.end())
        video = it->second;
    }
    if (!video)
      return nullptr;
    auto buffer = std::make_shared<Buffer>();
    auto* native = static_cast<OH_NativeBuffer*>(video->native);
    if (OH_NativeBuffer_Reference(native))
      return nullptr;
    buffer->native = native;
    buffer->video = std::move(video);
    buffer->content = p.video.content;
    return buffer;
  }
  void Submit() {
    const auto& p = pending->packet;
    if (!pending_buffers[0])
      pending_buffers[0] = ImportParcel(*pending, false);
    if (p.has_video && !pending_buffers[1])
      pending_buffers[1] =
          p.video_color ? ImportParcel(*pending, true) : GetVideo(p);
    auto& primary = pending_buffers[0];
    auto& video = pending_buffers[1];
    OhosOverlayResult result = OHOS_OVERLAY_UNSUPPORTED;
    if (primary && (!p.has_video || video)) {
      OhosOverlayFrame frame{};
      frame.version = OHOS_OVERLAY_BRIDGE_VERSION;
      frame.has_video = frame.primary_has_video_hole = p.has_video;
      auto first = std::make_unique<Lease>(Lease{this, p.sequence, 0, primary});
      auto second =
          video ? std::make_unique<Lease>(Lease{this, p.sequence, 1, video})
                : nullptr;
      unsigned fd = p.fd_count + p.video_fd_count;
      const auto convert = [&](OhosOverlayPlane& dst, const WirePlane& src,
                               Lease* lease) {
        dst.native_buffer = lease->buffer->native;
        dst.acquire_fence = src.has_fence ? pending->fds[fd++] : -1;
        dst.flags = (src.reuse ? OHOS_OVERLAY_REUSE_CONTENT : 0) |
                    (lease->buffer->video ? lease->buffer->video->flags
                                          : OHOS_OVERLAY_SDR_TAGS_PRISTINE);
        dst.source = src.source;
        dst.destination = src.destination;
        dst.lease_context = lease;
        dst.release_lease = &Release;
      };
      convert(frame.primary, p.primary, first.get());
      if (video)
        convert(frame.video, p.video, second.get());
      result = OhosOverlaySubmit(session, &frame);
      if (result == OHOS_OVERLAY_ACCEPTED) {
        // Parent geometry is viewport-relative, never window-global. ArkUI's
        // ContentSlot owns its position, clip, visibility and shell stacking.
        const int32_t width = static_cast<int32_t>(
            p.primary.destination.x + p.primary.destination.width);
        const int32_t height = static_cast<int32_t>(
            p.primary.destination.y + p.primary.destination.height);
        if (width != last_node_width || height != last_node_height) {
          OH_ArkUI_RenderNodeUtils_SetSize(render, width, height);
          last_node_width = width;
          last_node_height = height;
        }
        first.release();
        second.release();
        current[0] = std::move(primary);
        current[1] = std::move(video);
        video_token = p.video_token;
        processed = false;
        Reply(WireOp::kAccepted, p.sequence);
      }
    }
    if (result == OHOS_OVERLAY_BUSY)
      return;  // Retain imported buffers/descriptors; retry after releases.
    if (result != OHOS_OVERLAY_ACCEPTED)
      Reply(WireOp::kRejected, p.sequence, 0, result);
    pending_buffers[0].reset();
    pending_buffers[1].reset();
    pending.reset();
  }
  void Tick() {
    bool should_detach;
    bool should_disconnect;
    {
      std::lock_guard<std::mutex> lock(mutex);
      should_detach = detached;
      should_disconnect = std::exchange(disconnect_requested, false);
    }
    if (should_detach) {
      channel.Stop();
      Disconnect();
    } else if (should_disconnect) {
      Disconnect();
    }
    if (channel.PeerLost())
      Disconnect();
    if (closing) {
      current[0].reset();
      current[1].reset();
      pending_buffers[0].reset();
      pending_buffers[1].reset();
      pending.reset();
      OhosOverlayClose(session);
    }
    OhosOverlayStatus status{};
    OhosOverlayPoll(session, &status);
    if (!processed && status.commands_processed) {
      Reply(WireOp::kProcessed, sequence);
      processed = true;
    }
    if (closing && status.state == 3) {
      ClosePollWatcher();
      channel.Disconnect();
      OhosOverlaySetWakeCallback(session, nullptr, nullptr);
      OhosOverlayDestroy(session);
      session = nullptr;
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (!detached) {
          // All RS releases and fences have completed. Recreate only now;
          // neither new frames nor old callbacks can cross this boundary.
          session = OhosOverlayCreate(OHOS_OVERLAY_BRIDGE_VERSION,
                                      owner_token, parent);
          if (session) {
            OhosOverlaySetWakeCallback(session, &Host::WakeCallback, wake);
            closing = false;
            processed = true;
            sequence = video_token = 0;
            outgoing.clear();
            channel.Activate();
            EnsurePollWatcher();
            if (channel.socket() >= 0 && wake)
              uv_async_send(&wake->handle);
            UpdateTimerRate(false);
            HostLog("GPU channel drained; overlay host ready to reconnect");
            return;
          }
          HostLog("overlay host recreation failed; using webpage composition");
        }
        channel.Stop();
        hosts.erase(id);
      }
      if (wake) {
        wake->host = nullptr;
        uv_close(reinterpret_cast<uv_handle_t*>(&wake->handle),
                 [](uv_handle_t* h) {
                   delete static_cast<WakeHandle*>(h->data);
                 });
        wake = nullptr;
      }
      OH_ArkUI_NodeContent_RemoveNode(content, node);
      OH_ArkUI_RenderNodeUtils_RemoveRenderNode(node, render);
      OH_ArkUI_RenderNodeUtils_DisposeNode(render);
      api->disposeNode(node);
      uv_timer_stop(&timer);
      uv_close(reinterpret_cast<uv_handle_t*>(&timer),
               [](uv_handle_t* h) { delete static_cast<Host*>(h->data); });
      return;
    }
    if (closing) {
      UpdateTimerRate(true);
      return;
    }
    channel.Activate();
    EnsurePollWatcher();
    if (channel.socket() < 0) {
      UpdateTimerRate(false);
      return;
    }
    if (!FlushOutgoing()) {
      UpdateTimerRate(true);
      return;
    }
    if (!processed) {
      UpdateTimerRate(true);
      return;
    }
    if (!pending) {
      auto msg = std::make_unique<WireMessage>();
      if (!ReceiveWireMessage(channel.socket(), msg.get())) {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
          Disconnect();
        UpdateTimerRate(closing || !outgoing.empty() ||
                        status.outstanding_allocations > 0);
        return;
      }
      if (msg->packet.sequence <= sequence) {
        Disconnect();
        UpdateTimerRate(true);
        return;
      }
      sequence = msg->packet.sequence;
      if (msg->packet.operation == WireOp::kClose) {
        Disconnect();
        UpdateTimerRate(true);
        return;
      }
      if (msg->packet.operation != WireOp::kFrame) {
        Disconnect();
        UpdateTimerRate(true);
        return;
      }
      pending = std::move(msg);
    }
    Submit();
    FlushOutgoing();
    UpdateTimerRate(closing || pending || !processed || !outgoing.empty() ||
                    status.outstanding_allocations > 0);
  }
};
}  // namespace
}  // namespace ui::ohos_overlay
using namespace ui::ohos_overlay;
extern "C" int OhosOverlayRegisterVideo(uint64_t token,
                                        void* native,
                                        uint32_t flags,
                                        void* context,
                                        void (*release)(void*)) {
  if (!token || !native || !release ||
      (flags & ~OHOS_OVERLAY_SDR_TAGS_PRISTINE))
    return 0;
  if (!IsEligibleVideoBuffer(native, flags))
    return 0;
  std::lock_guard<std::mutex> lock(mutex);
  if (hosts.empty() || videos.size() >= 64 || videos.count(token))
    return 0;
  auto video =
      std::shared_ptr<Video>(new Video{native, flags, context, release});
  videos.emplace(token, std::move(video));
  return 1;
}
extern "C" void OhosOverlayUnregisterVideo(uint64_t token) {
  std::shared_ptr<Video> retired;
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = videos.find(token);
    if (it == videos.end())
      return;
    retired = std::move(it->second);
    videos.erase(it);
  }
}
extern "C" int OhosOverlayConnect(const char* id) {
  if (!id)
    return -1;
  std::lock_guard<std::mutex> lock(mutex);
  auto it = hosts.find(id);
  if (it == hosts.end() || it->second->detached)
    return -1;
  const int fd = it->second->channel.Connect();
  if (fd >= 0 && it->second->wake)
    uv_async_send(&it->second->wake->handle);
  return fd;
}
extern "C" int OhosOverlayAttachContent(uint32_t version,
                                        const char* id,
                                        void* content,
                                        void* loop,
                                        void* owner,
                                        void (*release_owner)(void*)) {
  if (version != OHOS_OVERLAY_BRIDGE_VERSION || !id || !*id || !content ||
      !loop)
    return 0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (hosts.count(id))
      return 0;
  }
  auto host = std::make_unique<Host>();
  host->id = id;
  host->content = static_cast<ArkUI_NodeContentHandle>(content);
  OH_ArkUI_GetModuleInterface(ARKUI_NATIVE_NODE, ArkUI_NativeNodeAPI_1,
                              host->api);
  if (!host->api)
    return 0;
  host->node = host->api->createNode(ARKUI_NODE_CUSTOM);
  host->render = OH_ArkUI_RenderNodeUtils_CreateNode();
  bool attached = false;
  const auto cleanup = [&] {
    if (attached)
      OH_ArkUI_NodeContent_RemoveNode(host->content, host->node);
    if (host->node && host->render)
      OH_ArkUI_RenderNodeUtils_RemoveRenderNode(host->node, host->render);
    if (host->render)
      OH_ArkUI_RenderNodeUtils_DisposeNode(host->render);
    if (host->node)
      host->api->disposeNode(host->node);
  };
  const int add_render =
      host->node && host->render
          ? OH_ArkUI_RenderNodeUtils_AddRenderNode(host->node, host->render)
          : -1;
  const int add_content =
      !add_render ? OH_ArkUI_NodeContent_AddNode(host->content, host->node)
                  : -1;
  HostLog(
      "attach node=%{public}d render=%{public}d add_render=%{public}d "
      "add_content=%{public}d",
      !!host->node, !!host->render, add_render, add_content);
  if (add_render || add_content) {
    cleanup();
    return 0;
  }
  attached = true;
  ArkUI_NumberValue percent{.f32 = 1.f};
  ArkUI_AttributeItem item{&percent, 1, nullptr, nullptr};
  host->api->setAttribute(host->node, NODE_WIDTH_PERCENT, &item);
  host->api->setAttribute(host->node, NODE_HEIGHT_PERCENT, &item);
  ArkUI_NumberValue clip{.i32 = 1};
  item.value = &clip;
  host->api->setAttribute(host->node, NODE_CLIP, &item);
  OH_ArkUI_RenderNodeUtils_SetClipToBounds(host->render, 1);
  // Establish the polling owner before creating asynchronous RS resources.
  host->loop = static_cast<uv_loop_t*>(loop);
  if (uv_timer_init(host->loop, &host->timer)) {
    cleanup();
    return 0;
  }
  host->timer.data = host.get();
  host->wake = new Host::WakeHandle{};
  host->wake->handle.data = host->wake;
  host->wake->host = host.get();
  if (uv_async_init(host->loop, &host->wake->handle,
                    [](uv_async_t* h) {
                      auto* w = static_cast<Host::WakeHandle*>(h->data);
                      if (w && w->host)
                        w->host->Tick();
                    }) != 0) {
    delete host->wake;
    host->wake = nullptr;
    cleanup();
    uv_close(reinterpret_cast<uv_handle_t*>(&host->timer),
             [](uv_handle_t* h) { delete static_cast<Host*>(h->data); });
    host.release();
    return 0;
  }
  const uint64_t token = (static_cast<uint64_t>(gettid()) << 32) | 1;
  const uint64_t parent = ResolveOwnedRenderNode(token, host->render);
  host->owner_token = token;
  host->parent = parent;
  host->session = parent ? OhosOverlayCreate(version, token, parent) : nullptr;
  if (host->session)
    OhosOverlaySetWakeCallback(host->session, &Host::WakeCallback, host->wake);
  HostLog("attach parent=%{public}llu session=%{public}d",
          static_cast<unsigned long long>(parent), !!host->session);
  if (!host->session) {
    cleanup();
    host->wake->host = nullptr;
    uv_close(reinterpret_cast<uv_handle_t*>(&host->wake->handle),
             [](uv_handle_t* h) {
               delete static_cast<Host::WakeHandle*>(h->data);
             });
    host->wake = nullptr;
    uv_close(reinterpret_cast<uv_handle_t*>(&host->timer),
             [](uv_handle_t* h) { delete static_cast<Host*>(h->data); });
    host.release();
    return 0;
  }
  host->timer.data = host.get();
  uv_timer_start(
      &host->timer, [](uv_timer_t* t) { static_cast<Host*>(t->data)->Tick(); },
      0, 50);
  {
    std::lock_guard<std::mutex> lock(mutex);
    hosts.emplace(id, host.get());
  }
  host->content_owner = owner;
  host->release_owner = release_owner;
  host.release();
  return 1;
}
extern "C" void OhosOverlayDetachContent(const char* id) {
  if (!id)
    return;
  std::lock_guard<std::mutex> lock(mutex);
  auto it = hosts.find(id);
  if (it != hosts.end()) {
    it->second->detached = true;
    if (it->second->wake)
      uv_async_send(&it->second->wake->handle);
  }
}
extern "C" void OhosOverlayDisconnectContent(const char* id) {
  if (!id)
    return;
  std::lock_guard<std::mutex> lock(mutex);
  auto it = hosts.find(id);
  if (it != hosts.end()) {
    it->second->disconnect_requested = true;
    if (it->second->wake)
      uv_async_send(&it->second->wake->handle);
  }
}
