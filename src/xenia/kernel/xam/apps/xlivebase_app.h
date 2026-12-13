/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2015 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_APPS_XLIVEBASE_APP_H_
#define XENIA_KERNEL_XAM_APPS_XLIVEBASE_APP_H_

#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xam/app_manager.h"

namespace xe {
namespace kernel {
namespace xam {
namespace apps {

class XLiveBaseApp : public App {
 public:
  explicit XLiveBaseApp(KernelState* kernel_state);

  X_HRESULT DispatchMessageSync(uint32_t message, uint32_t buffer_ptr,
                                uint32_t buffer_length) override;
  std::optional<X_HRESULT> StartRequest(uint32_t message, uint32_t buffer_ptr,
                                        uint32_t buffer_length,
                                        uint32_t overlapped_ptr) override;
  void FinishRequest(uint32_t message, uint32_t buffer_ptr,
                     uint32_t buffer_length) override;

 private:
  // The address of argument |index| of an in-process call: of its value, or
  // of the buffer it names. 0 when the call has fewer arguments.
  uint32_t Argument(uint32_t args_ptr, uint32_t index) const;
  uint32_t ArgumentValue(uint32_t args_ptr, uint32_t index) const;

  // Live requests by their tasks.
  X_HRESULT XStringVerify(uint32_t task_ptr);
  X_HRESULT XStorageEnumerate(uint32_t task_ptr);
  X_HRESULT XInviteSend(uint32_t task_ptr);
  // Frees the task once done, since it finishes by itself.
  X_HRESULT XUserFindUsers(uint32_t task_ptr, uint32_t overlapped_ptr);

  X_HRESULT XInviteGetAcceptedInfo(uint32_t args_ptr);
  X_HRESULT XFriendsCreateEnumerator(uint32_t args_ptr);
  X_HRESULT XPresenceCreateEnumerator(uint32_t args_ptr);
  X_HRESULT XPresenceGetState(uint32_t args_ptr);
  X_HRESULT DispatchAsyncTask(uint32_t message, uint32_t buffer_ptr,
                              uint32_t task_ptr);
  X_HRESULT XStringVerify(uint32_t buffer_ptr);
  X_HRESULT XInviteSend(uint32_t task_ptr);
  X_HRESULT XInviteGetAcceptedInfo(uint32_t args_ptr);
};

}  // namespace apps
}  // namespace xam
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XAM_APPS_XLIVEBASE_APP_H_
