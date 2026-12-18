/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/system_manifest.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/memory.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

namespace xe {
namespace kernel {
namespace xam {

constexpr size_t kSystemVersionOffset = 0x14C;

constexpr char LowerAscii(char c) {
  return c >= 'A' && c <= 'Z' ? char(c | 0x20) : c;
}

std::optional<uint32_t> GetSystemManifestVersion(
    std::span<const uint8_t> manifest) {
  if (manifest.size() < kSystemVersionOffset + sizeof(uint32_t) ||
      std::memcmp(manifest.data(), "XMNP", 4) != 0) {
    return std::nullopt;
  }
  return xe::load_and_swap<uint32_t>(&manifest[kSystemVersionOffset]);
}

std::optional<uint32_t> FindSystemManifestFile(
    std::span<const uint8_t> manifest, std::string_view name) {
  if (name.empty() || !GetSystemManifestVersion(manifest)) {
    return std::nullopt;
  }
  // The first copy of a file's name, a big-endian length that counts the
  // terminator and then the string, is followed by its version. It compares
  // bytes rather than decoding UTF-8, as the scan also meets binary data.
  const size_t name_size = name.size() + 1;
  for (size_t i = 0; i + 2 + name_size + 4 <= manifest.size(); ++i) {
    if (xe::load_and_swap<uint16_t>(&manifest[i]) != name_size ||
        manifest[i + 2 + name.size()]) {
      continue;
    }
    const std::string_view listed(
        reinterpret_cast<const char*>(&manifest[i + 2]), name.size());
    if (std::ranges::equal(listed, name, [](char a, char b) {
          return LowerAscii(a) == LowerAscii(b);
        })) {
      return xe::load_and_swap<uint32_t>(&manifest[i + 2 + name_size]);
    }
  }
  return std::nullopt;
}

// XMNP manifests have a 0x138-byte signed prefix. Package records start at
// offset 0x168, each 0x60 bytes, with the count at 0x164. Manifest pointers
// are offsets relative to the 0x138-byte prefix. The index table pointer is
// at package+0x5C, and contains a BE32 count followed by BE32 string offsets.
// Verified against the 17489 sysext and online manifests.
std::optional<IndexedSystemPackage> FindIndexedSystemPackage(
    std::span<const uint8_t> manifest, std::string_view indexed_name) {
  constexpr size_t kPointerBase = 0x138;
  constexpr size_t kCountAt = 0x164;
  constexpr size_t kFirstRecord = 0x168;
  constexpr size_t kRecordSize = 0x60;
  if (indexed_name.empty() ||
      manifest.size() < kFirstRecord ||
      std::memcmp(manifest.data(), "XMNP", 4) != 0) {
    return std::nullopt;
  }

  auto read32 = [&](size_t offset) -> uint32_t {
    return xe::load_and_swap<uint32_t>(manifest.data() + offset);
  };
  auto read16 = [&](size_t offset) -> uint16_t {
    return xe::load_and_swap<uint16_t>(manifest.data() + offset);
  };
  auto ptr = [&](uint32_t relative, size_t required) -> std::optional<size_t> {
    if (!relative || relative > manifest.size() - kPointerBase ||
        required > manifest.size() - (kPointerBase + relative)) {
      return std::nullopt;
    }
    return kPointerBase + relative;
  };
  auto read_name = [&](uint32_t relative) -> std::optional<std::string_view> {
    const auto offset = ptr(relative, 2);
    if (!offset) return std::nullopt;
    const uint16_t length = read16(*offset);
    if (!length || length > 1024 ||
        size_t(length) > manifest.size() - *offset - 2 ||
        manifest[*offset + 2 + length - 1] != 0) {
      return std::nullopt;
    }
    return std::string_view(
        reinterpret_cast<const char*>(manifest.data() + *offset + 2),
        length - 1);
  };

  const uint32_t package_count = read32(kCountAt);
  if (package_count > (manifest.size() - kFirstRecord) / kRecordSize) {
    return std::nullopt;
  }
  for (size_t i = 0; i < package_count; ++i) {
    const size_t record = kFirstRecord + i * kRecordSize;
    if (read32(record + 0x18) != 2) continue;  // Content package.
    const auto index = ptr(read32(record + 0x5C), 4);
    if (!index) continue;
    const uint32_t count = read32(*index);
    if (count > (manifest.size() - *index - 4) / 4) continue;
    for (size_t j = 0; j < count; ++j) {
      const auto indexed_file = read_name(read32(*index + 4 + j * 4));
      if (!indexed_file || indexed_file->size() != indexed_name.size() ||
          !std::ranges::equal(*indexed_file, indexed_name,
              [](char a, char b) { return LowerAscii(a) == LowerAscii(b); })) {
        continue;
      }
      const auto version_ptr = ptr(read32(record + 0x0C), 4);
      if (!version_ptr) return std::nullopt;
      const uint32_t version = read32(*version_ptr);
      const uint32_t title_id = read32(record + 0x50);
      const uint32_t content_type = read32(record + 0x4C);
      const auto content_name = read_name(read32(record + 0x20));
      if (!content_name || !title_id || !content_type) return std::nullopt;
      // The zero high/low content ID pair selects the package name rather
      // than a numeric content ID in native BuildXContentPackagePath.
      const uint64_t content_id =
          (uint64_t(read32(record + 0x54)) << 32) | read32(record + 0x58);
      const std::string package_file = content_id
          ? fmt::format("{:016X}", content_id)
          : std::string(*content_name);
      return IndexedSystemPackage{
          fmt::format("{}\\Content\\0000000000000000\\{:08X}\\{:08X}\\{}",
                      kSystemExtPartition, title_id, content_type,
                      package_file),
          version};
    }
  }
  return std::nullopt;
}

std::string SystemExtFolderName(uint32_t version) {
  return fmt::format("{:08x}", version);
}

std::string FindSystemExtFile(std::string_view name) {
  auto entry = kernel_state()->file_system()->ResolvePath(
      fmt::format("{}\\{}", kSystemExtPartition, kSystemManifestName));
  if (!entry) {
    return {};
  }
  vfs::File* file = nullptr;
  if (XFAILED(entry->Open(vfs::FileAccess::kFileReadData, &file))) {
    return {};
  }
  std::vector<uint8_t> manifest(entry->size());
  size_t bytes_read = 0;
  const X_STATUS status = file->ReadSync(manifest, 0, &bytes_read);
  file->Destroy();
  if (XFAILED(status) || bytes_read != manifest.size()) {
    return {};
  }
  const auto version = FindSystemManifestFile(manifest, name);
  if (!version) {
    return {};
  }
  return fmt::format("{}\\{}\\{}", kSystemExtPartition,
                     SystemExtFolderName(*version), name);
}

}  // namespace xam
}  // namespace kernel
}  // namespace xe
