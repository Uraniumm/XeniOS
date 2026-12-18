/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XBOXKRNL_RAW_FLASH_H_
#define XENIA_KERNEL_XBOXKRNL_RAW_FLASH_H_

#include <cstdint>
#include <string_view>

#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/xbox.h"

namespace xe {
namespace kernel {
namespace xboxkrnl {

// Read-only experimental device, restricted by the caller to XShell.
bool IsProbeFlashFile(const vfs::File* file);
bool IsRawFlashPath(std::string_view path);

X_STATUS OpenRawFlash(vfs::FileDisposition disposition,
                      uint32_t state, uint32_t desired_access, vfs::File** out_file,
                      vfs::FileAction* out_action);

}  // namespace xboxkrnl
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XBOXKRNL_RAW_FLASH_H_
