// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/device/usb/ohos/usb_device_handle_ohos.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "services/device/usb/ohos/usb_bridge_ohos.h"
#include "services/device/usb/usb_device.h"
#include "services/device/usb/usb_service.h"

namespace device {

// static
scoped_refptr<UsbDeviceHandleOhos> UsbDeviceHandleOhos::Create(
    scoped_refptr<UsbDevice> device,
    int file_descriptor,
    int pipe_id) {
  // OpenHarmony usb.getFileDescriptor() returns positive error codes (e.g.
  // 88080486/88080488) as well as -1, so verify this is a real open char-dev
  // descriptor before wrapping it in ScopedFD (which CHECKs on close()).
  struct stat st = {};
  if (file_descriptor < 0 || pipe_id <= 0 ||
      fcntl(file_descriptor, F_GETFD) == -1 ||
      fstat(file_descriptor, &st) != 0 || !S_ISCHR(st.st_mode)) {
    return nullptr;
  }
  const int flags = fcntl(file_descriptor, F_GETFD);
  if (flags != -1) {
    fcntl(file_descriptor, F_SETFD, flags | FD_CLOEXEC);
  }
  return base::WrapRefCounted(new UsbDeviceHandleOhos(
      std::move(device), base::ScopedFD(file_descriptor), pipe_id));
}

UsbDeviceHandleOhos::UsbDeviceHandleOhos(scoped_refptr<UsbDevice> device,
                                         base::ScopedFD file_descriptor,
                                         int pipe_id)
    : UsbDeviceHandleUsbfs(std::move(device),
                           std::move(file_descriptor),
                           base::ScopedFD(),
                           std::string(),
                           UsbService::CreateBlockingTaskRunner()),
      pipe_id_(pipe_id) {}

UsbDeviceHandleOhos::~UsbDeviceHandleOhos() = default;

void UsbDeviceHandleOhos::FinishClose() {
  // OpenHarmony's getFileDescriptor() dup'd a caller-owned usbfs FD over
  // Binder; closePipe() only decrements usbd's own refcount. Close our FD first
  // so the kernel immediately aborts all URBs and releases claimed interfaces,
  // then notify usbd asynchronously to decrement its pipe refcount.
  ClosePipeAndReleaseHandle(base::BindOnce(&CloseUsbPipeOhos, pipe_id_,
                                           base::DoNothing()));
}

}  // namespace device
