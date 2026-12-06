// XAM debug HLE (initial implementation, based on 2.0.17489.0 disassembly).
// Included at the end of xam_info.cc, INSIDE xe::kernel::xam.
// The export registrations require this translation unit's xam_private.h.
//
// Original functions studied:
//   XamDbgPrint          0x81742148  xam!0x1E0
//   XamDbgSetOutputLevel 0x81742260  xam!0x1E1
//   XamDbgSetBreakLevel  0x817422B0  xam!0x1E2
//   XDebugWarning        0x81801210  xam!0x3F3
//   RtlpDebugPrint       0x818002C0  (internal)
//
// Deliberate limitations:
// - No XS task scheduler emulation, so XamDbgPrint uses context 0xFE (XAM).
// - No guest debug trap for the RTL backend; see LogRtlDebugMessage.
// - Guest format_core is reused instead of interpreting host variadic args.

namespace {

constexpr unsigned kXamDebugContextXam = 0xFE;
constexpr unsigned kXamDebugContextMax = 0xFF;
constexpr unsigned kXamDebugContextMin = 0xEF;
constexpr std::array<const char*, 17> kXamContextNames = {
    "HUD", "XAM", "UVB", "LIV", "XGI", "XMP", "TST", "CRT", "MSGR",
    "IPTV", "XIME", "PART", "AVSY", "AVCR", "LRC", "PLYT", "DCA"};
constexpr std::array<const char*, 6> kDebugLevelNames = {
    "!!!", "ERR", "WRN", "TRC", "ENT", "EXT"};

// On actual XAM, the XS task ID (or process-type fallback) determines this.
// XeniOS currently doesn't HLE XS::GetCurrentTask, so use the XAM context.
uint32_t GetXamDebugContext() { return kXamDebugContextXam; }

// Return the XAM module's per-emulated-system state, rather than a global
// static that would persist across in-process relaunches.
XamModule::DebugLoggingState* GetXamDebugState() {
  auto module = kernel_state()->GetKernelModule<XamModule>("xam.xex");
  return module ? &module->debug_logging() : nullptr;
}

// The guest code allocates 260 bytes with _vsnprintf(..., 260, ...), then
// forces buffer[259] = NUL. Xenia's formatter returns an std::string;
// explicitly apply the same visible truncation before sending to the logger.
std::string FormatGuestDebugString(lpstring_t format, const ppc_context_t& ctx,
                                   int first_vararg_index) {
  if (!format) {
    return "<null format>";
  }
  xboxkrnl::StackArgList args(ctx, first_vararg_index);
  xboxkrnl::StringFormatData output(
      reinterpret_cast<const uint8_t*>(format.host_address()));
  const int32_t count = xboxkrnl::format_core(ctx, output, args, false);
  if (count < 0) {
    return "<guest format error>";
  }
  std::string message = output.str();
  if (message.size() > 259) {
    message.resize(259);
  }
  return message;
}

void WriteXamDebugLine(unsigned level, const char* module,
                       const std::string& message) {
  // Preserve original XAM prefix, but use XeniOS's native log sink instead
  // of requiring a running XBDM session or xbWatson.
  // XamDbgPrint specifically uses ??? for levels >= 5, even though the
  // neighboring table contains EXT at index 5.
  const char* name = level < 5 ? kDebugLevelNames[level] : "???";
  const auto cleaned = string_util::rtrim(message);
  if (level <= 1) {
    XELOGE("{}[{}]: {}", name, module, cleaned);
  } else if (level == 2) {
    XELOGW("{}[{}]: {}", name, module, cleaned);
  } else {
    // INFO ensures --xam_debug_force_output isn't defeated by XELOGD's
    // separate host-side debug log filter.
    XELOGI("{}[{}]: {}", name, module, cleaned);
  }
}

void SetXamDebugThreshold(uint32_t context, uint32_t level, bool is_break) {
  // The retail function traps on invalid contexts. Don't crash the emulator
  // for invalid guest input in this initial HLE.
  if (context < kXamDebugContextMin || context > kXamDebugContextMax) {
    XELOGW("XamDbgSet{}Level: invalid context {:02X}",
           is_break ? "Break" : "Output", context);
    return;
  }
  auto* state = GetXamDebugState();
  if (!state) {
    return;
  }
  const uint32_t idx = kXamDebugContextMax - context;
  std::lock_guard<std::mutex> lock(state->mutex);
  auto& value = state->settings[idx];
  if (is_break) {
    value = (value & ~0xF0u) | ((level & 0xFu) << 4);
  } else {
    value = (value & ~0xFu) | (level & 0xFu);
  }
  // 17489 stores the *raw* r4 value for the RTL path when the selected
  // context is XAM, even though only the low nibble is retained above.
  if (context == kXamDebugContextXam) {
    (is_break ? state->rtl_break_level : state->rtl_output_level) = level;
  }
}

void LogRtlDebugMessage(uint32_t level, const char* module,
                        lpstring_t format, const ppc_context_t& ctx) {
  uint32_t output_level = 2;
  uint32_t break_level = 1;
  if (auto* state = GetXamDebugState()) {
    std::lock_guard<std::mutex> lock(state->mutex);
    output_level = state->rtl_output_level;
    break_level = state->rtl_break_level;
  }
  if (level > output_level && !cvars::xam_debug_force_output) {
    return;
  }
  const std::string message = FormatGuestDebugString(format, ctx, 2);
  // RtlpDebugPrint accepts six severity names (0..5).
  const char* severity = level <= 5 ? kDebugLevelNames[level] : "???";
  XELOGI("{}[{}]: {}", severity, module ? module : "?",
         string_util::rtrim(message));
  if (level <= output_level && level <= break_level &&
      cvars::xam_debug_log_break_requests) {
    XELOGW("RtlpDebugPrint: guest trap requested (level {}, module {}) "
           "but not raised by HLE", level, module ? module : "?");
  }
  // Real RtlpDebugPrint has a PPC twui trap after printing for messages
  // at/below break_level. We intentionally suppress it in the emulator.
}

}  // namespace

// BOOL XamDbgPrint(DWORD severity, const char* format, ...)
// The guest's first variadic arg is argument index 2 = r5.
dword_result_t XamDbgPrint_entry(dword_t level, lpstring_t format,
                                 const ppc_context_t& ctx) {
  const uint32_t severity = level;
  const uint32_t context = GetXamDebugContext();
  const uint32_t index = kXamDebugContextMax - context;
  uint32_t settings = 0x112;
  if (auto* state = GetXamDebugState()) {
    std::lock_guard<std::mutex> lock(state->mutex);
    settings = state->settings[index];
  }

  if (severity <= (settings & 0xFu) || cvars::xam_debug_force_output) {
    const auto message = FormatGuestDebugString(format, ctx, 2);
    WriteXamDebugLine(severity, kXamContextNames[index], message);
  }
  // This is a boolean break *request* for the caller, not an NTSTATUS.
  // Preserved even when force-output is enabled.
  return severity <= ((settings >> 4) & 0xFu) ? 1 : 0;
}
DECLARE_XAM_EXPORT1(XamDbgPrint, kNone, kImplemented);

void XamDbgSetOutputLevel_entry(dword_t context, dword_t level) {
  SetXamDebugThreshold(context, level, false);
}
DECLARE_XAM_EXPORT1(XamDbgSetOutputLevel, kNone, kImplemented);

void XamDbgSetBreakLevel_entry(dword_t context, dword_t level) {
  SetXamDebugThreshold(context, level, true);
}
DECLARE_XAM_EXPORT1(XamDbgSetBreakLevel, kNone, kImplemented);

// void XDebugWarning(const char* module, const char* format, ...)
// Verified: 17489 wrapper passes level=2 to RtlpDebugPrint.
void XDebugWarning_entry(lpstring_t module, lpstring_t format,
                         const ppc_context_t& ctx) {
  const std::string module_name = module ? module.value() : "?";
  LogRtlDebugMessage(2, module_name.c_str(), format, ctx);
}
DECLARE_XAM_EXPORT1(XDebugWarning, kNone, kImplemented);
