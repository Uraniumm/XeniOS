/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xboxkrnl/raw_flash.h"

#include <string>

#include "xenia/base/logging.h"
#include "xenia/base/utf8.h"
#include "xenia/kernel/xboxkrnl/xshell_probe.h"
#include "xenia/vfs/device.h"

namespace xe {
namespace kernel {
namespace xboxkrnl {

namespace {

constexpr std::string_view kRawFlashPath = "\\Device\\Flash";

// Only the range [6,8) is backed. No synthetic NAND contents or geometry.
constexpr size_t kHeaderSize = 8;

class RawFlashEntry final : public vfs::Entry {
 public:
  explicit RawFlashEntry(vfs::Device* device) : Entry(device, nullptr, "") {
    attributes_ = vfs::kFileAttributeNormal;
    size_ = kHeaderSize;
    allocation_size_ = kHeaderSize;
  }

  X_STATUS Open(uint32_t, vfs::File**) override {
    return X_STATUS_ACCESS_DENIED;
  }

 private:
  bool DeleteEntryInternal(vfs::Entry* entry) override { return false; }
};

class RawFlashDevice final : public vfs::Device {
 public:
  RawFlashDevice() : Device(kRawFlashPath), root_(this) {}

  bool Initialize() override { return true; }
  void Dump(StringBuffer* string_buffer) override {}
  vfs::Entry* ResolvePath(const std::string_view path) override {
    return path.empty() ? &root_ : nullptr;
  }

  bool is_read_only() const override { return true; }
  const std::string& name() const override { return name_; }
  uint32_t attributes() const override { return 0; }
  uint32_t component_name_max_length() const override { return 40; }
  uint32_t total_allocation_units() const override { return 0; }
  uint32_t available_allocation_units() const override { return 0; }
  uint32_t sectors_per_allocation_unit() const override { return 1; }
  uint32_t bytes_per_sector() const override { return 0x200; }

  RawFlashEntry* root() { return &root_; }

 private:
  std::string name_ = "XShellFlashProbe";
  RawFlashEntry root_;
};

// Immutable device metadata only. Each handle snapshots its own state.
RawFlashDevice& raw_flash() {
  static RawFlashDevice device;
  return device;
}

class RawFlashFile final : public vfs::File {
 public:
  RawFlashFile(uint32_t access, uint32_t state)
      : File(access, raw_flash().root()), state_(state) {}
  void Destroy() override { delete this; }

  X_STATUS ReadSync(std::span<uint8_t> buffer, size_t offset,
                    size_t* count) override {
    *count = 0;
    if (!xshell_probe::ReadFlags(buffer, offset, state_)) {
      XELOGI("[GB] unsupported flash read offset={} length={}", offset,
             buffer.size());
      return X_STATUS_INVALID_PARAMETER;
    }
    *count = 2;
    XELOGI("[GB] flash read offset=6 length=2 flags=0x{:04X} reported={}",
           uint32_t(buffer[0]) << 8, state_);
    return X_STATUS_SUCCESS;
  }

  X_STATUS WriteSync(std::span<const uint8_t>, size_t, size_t* count) override {
    *count = 0;
    XELOGI("[GB] refused flash write (display probe)");
    return X_STATUS_ACCESS_DENIED;
  }

 private:
  const uint32_t state_;
};

}  // namespace

bool IsProbeFlashFile(const vfs::File* file) {
  return dynamic_cast<const RawFlashFile*>(file) != nullptr;
}

bool IsRawFlashPath(std::string_view path) {
  // A trailing separator names the root folder of the flash file system.
  if (path.empty() || path.back() == '\\') {
    return false;
  }
  return xe::utf8::equal_case(xe::utf8::canonicalize_guest_path(path),
                              kRawFlashPath);
}

X_STATUS OpenRawFlash(vfs::FileDisposition disposition,
                      uint32_t state, uint32_t desired_access, vfs::File** out_file,
                      vfs::FileAction* out_action) {
  switch (disposition) {
    case vfs::FileDisposition::kOpen:
    case vfs::FileDisposition::kOpenIf:
      break;
    case vfs::FileDisposition::kCreate:
      *out_action = vfs::FileAction::kExists;
      return X_STATUS_OBJECT_NAME_COLLISION;
    default:
      // Superseding or overwriting would erase the NAND.
      *out_action = vfs::FileAction::kDoesNotExist;
      return X_STATUS_ACCESS_DENIED;
  }

  if (!(desired_access & (vfs::FileAccess::kGenericRead |
                          vfs::FileAccess::kGenericAll |
                          vfs::FileAccess::kFileReadData))) {
    return X_STATUS_ACCESS_DENIED;
  }
  // XShell asks for generic read and write even for its initial read.
  *out_file = new RawFlashFile(vfs::FileAccess::kFileReadData, state);
  *out_action = vfs::FileAction::kOpened;
  return X_STATUS_SUCCESS;
}

}  // namespace xboxkrnl
}  // namespace kernel
}  // namespace xe
