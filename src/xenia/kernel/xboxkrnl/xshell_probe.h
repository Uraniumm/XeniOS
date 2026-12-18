// Experimental XShell probe. No guest memory is added or remapped.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace xe::kernel::xshell_probe {
constexpr uint32_t kTitle = 0xFFFE07FFu;

constexpr bool Selected(uint32_t title, int32_t type, uint32_t state) {
  return title == kTitle && type == 0 && (state == 1 || state == 2);
}

constexpr uint32_t Report(uint32_t title, int32_t type, uint32_t state,
                          bool force_enabled) {
  if (type < 0) return 0;
  return force_enabled && Selected(title, type, state) ? 2u : state;
}

// The only verified read is a big-endian halfword at offset six.
// Bit 0 of the first byte is the active-low additional memory flag.
inline bool ReadFlags(std::span<uint8_t> dst, size_t offset, uint32_t state) {
  if (offset != 6 || dst.size() != 2 || (state != 1 && state != 2)) {
    return false;
  }
  dst[0] = state == 1 ? 1 : 0;
  dst[1] = 0;
  return true;
}
}  // namespace xe::kernel::xshell_probe
