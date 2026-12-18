/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Xenia Canary. All rights reserved.
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xbdm/xbdm_misc.h"
#include "xenia/base/logging.h"
#include "xenia/base/string_util.h"
#include "xenia/cpu/processor.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xbdm/xbdm_private.h"
#include "xenia/kernel/xbdm/fdfx_fatx.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_memory.h"
#include "xenia/kernel/xthread.h"
#include "xenia/xbox.h"
#include "xenia/vfs/devices/host_path_device.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "xenia/kernel/xboxkrnl/xshell_probe.h"

DECLARE_bool(debug);

DEFINE_bool(xshell_probe_force_enabled, true,
            "Experiment: report the fitted XDK-GB bank enabled to XShell only.",
            "Kernel");

DEFINE_int32(
    console_type, -1,
    "Console Type Identifier: -1 - Retail, 0 - Development Kit, 1 - Test Kit",
    "Kernel");
UPDATE_from_int32(console_type, 2026, 11, 3, 14, 0);

DEFINE_uint32(
    console_debug_memory_state, 0,
    "Console debug memory configuration: 0 = none, 1 = disabled, 2 = enabled",
    "Kernel");

namespace xe {
namespace kernel {
namespace xbdm {

dword_result_t DmAllocatePool_entry(dword_t bytes) {
  return kernel_memory()->SystemHeapAlloc(bytes);
};
DECLARE_XBDM_EXPORT1(DmAllocatePool, kDebug, kImplemented);

dword_result_t DmFreePool_entry(lpvoid_t data_ptr) {
  kernel_state()->memory()->SystemHeapFree(data_ptr.guest_address());

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmFreePool, kDebug, kImplemented);

dword_result_t DmGetXboxName_entry(lpstring_t name_ptr,
                                   lpdword_t max_name_size_ptr) {
  if (!name_ptr || !max_name_size_ptr) {
    return X_E_INVALIDARG;
  }

  const size_t xbox_name_size =
      xe::string_util::size_in_bytes(DmXboxName, true);

  if (xbox_name_size > *max_name_size_ptr) {
    return XBDM_BUFFER_TOO_SMALL;
  }

  xe::string_util::copy_truncating(name_ptr, DmXboxName, xbox_name_size);

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetXboxName, kDebug, kImplemented)

dword_result_t DmGetConsoleType_entry(lpdword_t console_type_out) {
  if (!console_type_out) {
    return X_E_INVALIDARG;
  }

  *console_type_out = static_cast<uint32_t>(cvars::console_type);

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetConsoleType, kDebug, kImplemented);

dword_result_t DmIsDebuggerPresent_entry() {
  return static_cast<uint32_t>(cvars::debug);
}
DECLARE_XBDM_EXPORT1(DmIsDebuggerPresent, kDebug, kStub);

dword_result_t DmSendNotificationString_entry(lpstring_t notify_string_ptr) {
  if (!notify_string_ptr) {
    return X_E_INVALIDARG;
  }

  XELOGI("(DmSendNotificationString) {}", notify_string_ptr.value());

  if (cpu::DebugListener* listener =
          kernel_state()->processor()->debug_listener()) {
    listener->OnDebugPrint(notify_string_ptr.value());
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmSendNotificationString, kDebug, kStub);

uint32_t DmRegisterCommandProcessorEx(char* cmd_handler_name_ptr,
                                      xe::be<uint32_t>* handler_fn,
                                      uint32_t thread) {
  if (!cmd_handler_name_ptr) {
    return X_E_INVALIDARG;
  }

  return XBDM_SUCCESSFUL;
}

dword_result_t DmRegisterCommandProcessor_entry(lpstring_t cmd_handler_name_ptr,
                                                lpdword_t handler_fn) {
  // Return success to prevent some games from crashing
  return DmRegisterCommandProcessorEx(cmd_handler_name_ptr, handler_fn, 0);
}
DECLARE_XBDM_EXPORT1(DmRegisterCommandProcessor, kDebug, kStub);

dword_result_t DmRegisterCommandProcessorEx_entry(
    lpstring_t cmd_handler_name_ptr, lpdword_t handler_fn, dword_t thread) {
  // Return success to prevent some games from stalling
  return DmRegisterCommandProcessorEx(cmd_handler_name_ptr, handler_fn, thread);
}
DECLARE_XBDM_EXPORT1(DmRegisterCommandProcessorEx, kDebug, kStub);

dword_result_t DmCaptureStackBackTrace_entry(dword_t frames_to_capture,
                                             lpvoid_t backtrace_ptr) {
  auto trace_ptr =
      kernel_state()->memory()->TranslateVirtual<xe::be<uint32_t>*>(
          backtrace_ptr);

  if (frames_to_capture > MAX_FRAMES_TO_CAPTURE) {
    return X_E_INVALIDARG;
  }

  std::fill_n(trace_ptr, frames_to_capture, 0);

  std::vector stack_frames =
      std::vector(trace_ptr, trace_ptr + frames_to_capture);

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT2(DmCaptureStackBackTrace, kDebug, kStub, kHighFrequency);

dword_result_t DmWalkLoadedModules_entry(
    lpdword_t walk_modules_ptr, pointer_t<DMN_MODULE_LOAD> module_load_ptr) {
  if (!walk_modules_ptr || !module_load_ptr) {
    return X_E_INVALIDARG;
  }

  module_load_ptr.Zero();

  // Some games will loop forever unless this code is returned
  return XBDM_ENDOFLIST;
}
DECLARE_XBDM_EXPORT1(DmWalkLoadedModules, kDebug, kStub);

dword_result_t DmCloseLoadedModules_entry(lpdword_t walk_modules_ptr) {
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmCloseLoadedModules, kDebug, kStub);

// Experimental FDFX: extract FATX to a read-only HostPathDevice.
// This intentionally does not emulate an IRP block device.
dword_result_t DmMountFdfxVolume_entry(
    pointer_t<X_ANSI_STRING> image_path,
    pointer_t<X_ANSI_STRING> device_path, qword_t partition_length) {
  constexpr uint32_t kStatusInvalidParameter = 0xC000000D;
  constexpr uint32_t kStatusNameCollision = 0xC0000035;
  constexpr uint32_t kStatusUnsuccessful = 0xC0000001;
  if (!image_path || !device_path) return kStatusInvalidParameter;

  const std::string image_name(
      util::TranslateAnsiString(kernel_memory(), image_path));
  const std::string device_name(
      util::TranslateAnsiString(kernel_memory(), device_path));
  const uint64_t logical_length = uint64_t(partition_length);
  XELOGI("DmMountFdfxVolume: image='{}', device='{}', length=0x{:X}",
         image_name, device_name, logical_length);
  if (image_name.empty() || device_name.empty() ||
      logical_length < 0x3000 || (logical_length & 0x1ff) ||
      logical_length > 0x10000000ull) {
    return kStatusInvalidParameter;
  }

  auto* fs = kernel_state()->file_system();
  if (fs->GetDevice(device_name)) {
    XELOGW("FDFX device '{}' is already mounted", device_name);
    return kStatusNameCollision;
  }
  auto* source = fs->ResolvePath(image_name);
  if (!source || (source->attributes() & xe::vfs::kFileAttributeDirectory)) {
    XELOGE("FDFX source not found: {}", image_name);
    return kStatusUnsuccessful;
  }

  xe::vfs::File* raw_file = nullptr;
  const X_STATUS open_status =
      source->Open(xe::filesystem::FileAccess::kGenericRead, &raw_file);
  if (open_status != X_STATUS_SUCCESS || !raw_file) {
    XELOGE("FDFX source open failed, status 0x{:08X}", uint32_t(open_status));
    return kStatusUnsuccessful;
  }
  struct FileDestroyer {
    void operator()(xe::vfs::File* file) const {
      if (file) file->Destroy();
    }
  };
  std::unique_ptr<xe::vfs::File, FileDestroyer> file(raw_file);

  const size_t image_bytes = size_t(
      std::min<uint64_t>(source->size(), logical_length));
  std::vector<uint8_t> image(image_bytes);
  for (size_t offset = 0; offset < image_bytes;) {
    const size_t chunk = std::min<size_t>(0x10000, image_bytes - offset);
    size_t got = 0;
    X_STATUS status = file->ReadSync(
        std::span<uint8_t>(image.data() + offset, chunk), offset, &got);
    if (status != X_STATUS_SUCCESS || got != chunk) {
      XELOGE("FDFX read failed at 0x{:X}: status=0x{:08X} got={}",
             offset, uint32_t(status), got);
      return kStatusUnsuccessful;
    }
    offset += got;
  }
  file.reset();

  std::error_code ec;
  const auto cache = std::filesystem::temp_directory_path(ec) /
                     "xenios_fdfx_1888" / "LauncherData";
  if (ec) {
    XELOGE("FDFX temp directory unavailable: {}", ec.message());
    return kStatusUnsuccessful;
  }
  // Do not overwrite an active mount; checked above.
  std::filesystem::remove_all(cache, ec);
  if (ec) {
    XELOGE("FDFX cache cleanup failed: {}", ec.message());
    return kStatusUnsuccessful;
  }
  fdfx::ExtractResult result;
  fdfx::FatxExtractor extractor(image, logical_length, cache);
  if (!extractor.Extract(&result)) {
    XELOGE("FDFX FATX extraction failed: {}", result.error);
    return kStatusUnsuccessful;
  }
  XELOGI("FDFX extracted {} files, {} dirs, {} bytes", result.files,
         result.directories, result.extracted_bytes);

  auto device = std::make_unique<xe::vfs::HostPathDevice>(
      device_name, cache, true, false, "FATX");
  if (!device->Initialize()) {
    XELOGE("FDFX HostPathDevice initialization failed");
    return kStatusUnsuccessful;
  }
  if (!fs->RegisterDevice(std::move(device))) {
    XELOGE("FDFX RegisterDevice failed");
    return kStatusUnsuccessful;
  }
  XELOGI("FDFX mounted {} -> {}", image_name, device_name);
  return 0;  // Native DmMountFdfxVolume returns NTSTATUS, not XBDM_SUCCESSFUL.
}
DECLARE_XBDM_EXPORT1(DmMountFdfxVolume, kDebug, kImplemented);

dword_result_t DmMapDevkitDrive_entry(const ppc_context_t& ctx) {
  return kernel_state()->emulator()->MountDevkitDrive() ? 0 : XBDM_UNSUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmMapDevkitDrive, kDebug, kImplemented);

dword_result_t DmFindPdbSignature_entry(
    lpvoid_t base_address, pointer_t<DM_PDB_SIGNATURE> pdb_signature_ptr) {
  if (!base_address || !pdb_signature_ptr) {
    return X_E_INVALIDARG;
  }

  pdb_signature_ptr.Zero();

  return X_ERROR_INVALID_PARAMETER;
}
DECLARE_XBDM_EXPORT1(DmFindPdbSignature, kDebug, kStub);

dword_result_t DmGetXbeInfo_entry(lpstring_t name,
                                  pointer_t<DM_XBE> xbe_info_ptr) {
  if (!xbe_info_ptr) {
    return X_E_INVALIDARG;
  }

  xbe_info_ptr.Zero();

  // TODO(gibbed): 4D5307DC appears to expect this as success?
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetXbeInfo, kDebug, kStub);

static uint32_t ReportedMemoryState() {
  return xshell_probe::Report(kernel_state()->title_id(), cvars::console_type,
                              cvars::console_debug_memory_state,
                              cvars::xshell_probe_force_enabled);
}

dword_result_t DmGetConsoleDebugMemoryStatus_entry(
    lpdword_t memory_config_ptr) {
  if (!memory_config_ptr) {
    return XBDM_INVALIDARG;
  }

  const uint32_t state = ReportedMemoryState();

  if (state > DM_CONSOLEMEMCONFIG_ADDITIONALMEMENABLED) {
    return XBDM_INVALIDARG;
  }

  XELOGI("[GB] DmGetConsoleDebugMemoryStatus state={}", state);
  *memory_config_ptr = state;
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(
    DmGetConsoleDebugMemoryStatus, kDebug, kStub);
dword_result_t DmGetConsoleFeatures_entry(
    lpdword_t features_ptr) {
  if (!features_ptr) {
    return XBDM_INVALIDARG;
  }

  const uint32_t state = ReportedMemoryState();

  if (state > DM_CONSOLEMEMCONFIG_ADDITIONALMEMENABLED) {
    return XBDM_INVALIDARG;
  }

  uint32_t features = 0;

  // DEBUGGING
  if (cvars::console_type >= 0) {
    features |= 0x1;
  }

  // 1GB_RAM — hardware capability, not enabled state.
  if (state != DM_CONSOLEMEMCONFIG_NOADDITIONALMEM) {
    features |= 0x4;
  }

  // SECONDARY_NIC (0x2) deliberately not advertised.

  XELOGI("[GB] DmGetConsoleFeatures title={:08X} type={} runtime={} "
         "reported={} mask=0x{:08X}", kernel_state()->title_id(),
         cvars::console_type, cvars::console_debug_memory_state, state, features);
  *features_ptr = features;
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(
    DmGetConsoleFeatures, kDebug, kStub);

dword_result_t DmGetSystemInfo_entry(pointer_t<XBDM_SYSTEM_INFO> info) {
  if (!info) {
    return X_E_INVALIDARG;
  }

  info->base_kernel_version.major = info->kernel_version.major = 2;
  info->base_kernel_version.minor = info->kernel_version.minor = 0;
  const KernelVersion* current = kernel_state()->GetKernelVersion();
  const bool development = cvars::console_type >= 0;

info->base_kernel_version.qfe =
    development ? static_cast<uint16_t>(current->qfe) : uint16_t(0);

info->kernel_version.qfe = current->qfe;

info->base_kernel_version.build =
    development ? static_cast<uint16_t>(current->build)
                : static_cast<uint16_t>(kBaseKernelBuildVersion);

info->kernel_version.build = current->build;

  // The rest was left as the caller had it. The Silverlight CLR (xcoreclr.dll
  // 0x84F0B55C) tests flags bit 0x02000000 and only uses its code cache
  // modules, through XexReserveCodeBuffer, when it is clear; a devkit's real
  // values are not known here.
  info->xdk_version.major = info->xdk_version.minor = 0;
  info->xdk_version.qfe = info->xdk_version.build = 0;
  info->flags = 0;

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetSystemInfo, kDebug, kStub);

dword_result_t DmSetMemory_entry(lpvoid_t dest_ptr, dword_t buf_size,
                                 lpvoid_t src_ptr, lpdword_t bytes_written) {
  if (!dest_ptr || !src_ptr || !buf_size) {
    return X_E_INVALIDARG;
  }

  if (bytes_written) {
    *bytes_written = 0;
  }

  const uint32_t dest_guest_address = dest_ptr.guest_address();
  const uint32_t dest_guest_high_address = dest_guest_address + buf_size;

  memory::PageAccess access = memory::PageAccess::kNoAccess;
  BaseHeap* dest_heap_ptr =
      kernel_state()->memory()->LookupHeap(dest_guest_address);

  if (!dest_heap_ptr) {
    return XBDM_UNSUCCESSFUL;
  }

  access = dest_heap_ptr->QueryRangeAccess(dest_guest_address,
                                           dest_guest_high_address);

  if (access == memory::PageAccess::kReadWrite) {
    memcpy(dest_ptr, src_ptr, buf_size);

    if (bytes_written) {
      *bytes_written = static_cast<uint32_t>(buf_size);
    }
  } else {
    XELOGE("DmSetMemory failed with page access {}",
           static_cast<uint32_t>(access));

    return XBDM_UNSUCCESSFUL;
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmSetMemory, kDebug, kImplemented);

dword_result_t DmGetMemory_entry(lpvoid_t src_ptr, dword_t buf_size,
                                 lpvoid_t dest_ptr, lpdword_t bytes_written) {
  if (!dest_ptr || !src_ptr || !buf_size) {
    return X_E_INVALIDARG;
  }

  if (bytes_written) {
    *bytes_written = 0;
  }

  const uint32_t dest_guest_address = dest_ptr.guest_address();
  const uint32_t dest_guest_high_address = dest_guest_address + buf_size;

  memory::PageAccess access = memory::PageAccess::kNoAccess;
  BaseHeap* dest_heap_ptr =
      kernel_state()->memory()->LookupHeap(dest_guest_address);

  if (!dest_heap_ptr) {
    return XBDM_UNSUCCESSFUL;
  }

  access = dest_heap_ptr->QueryRangeAccess(dest_guest_address,
                                           dest_guest_high_address);

  if (access == memory::PageAccess::kReadWrite) {
    memcpy(dest_ptr, src_ptr, buf_size);

    if (bytes_written) {
      *bytes_written = static_cast<uint32_t>(buf_size);
    }
  } else {
    XELOGE("DmGetMemory failed with page access {}",
           static_cast<uint32_t>(access));

    return XBDM_UNSUCCESSFUL;
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetMemory, kDebug, kImplemented);

dword_result_t DmGetThreadInfoEx_entry(
    dword_t thread_id, pointer_t<DM_THREAD_INFO_EX> thread_info) {
  if (!thread_info) {
    return X_E_INVALIDARG;
  }

  thread_info.Zero();

  auto thread = kernel_state()->GetThreadByID(thread_id);

  if (!thread) {
    return XBDM_UNSUCCESSFUL;
  }

  const uint32_t page_size =
      kernel_state()->memory()->GetPhysicalHeap()->page_size();
  uint32_t thread_info_address =
      kernel_state()->memory()->SystemHeapAlloc(page_size);

  const uint32_t thread_name_size = static_cast<uint32_t>(
      xe::string_util::size_in_bytes(thread->name(), true));

  char* thread_name_ptr =
      kernel_state()->memory()->TranslateVirtual<char*>(thread_info_address);

  xe::string_util::copy_truncating(thread_name_ptr, thread->name().data(),
                                   thread_name_size);

  uint32_t tls_base_address = thread_info_address + thread_name_size;
  uint32_t start_address = tls_base_address + sizeof(uint32_t);
  uint32_t stack_base_address = start_address + sizeof(uint32_t);
  uint32_t stack_limit_address = stack_base_address + sizeof(uint32_t);

  *kernel_state()->memory()->TranslateVirtual<xe::be<uint32_t>*>(
      tls_base_address) = thread->pcr_ptr();
  *kernel_state()->memory()->TranslateVirtual<xe::be<uint32_t>*>(
      start_address) = thread->start_address();
  *kernel_state()->memory()->TranslateVirtual<xe::be<uint32_t>*>(
      stack_base_address) = thread->stack_base();
  *kernel_state()->memory()->TranslateVirtual<xe::be<uint32_t>*>(
      stack_limit_address) = thread->stack_limit();

  thread_info->size = sizeof(DM_THREAD_INFO_EX);
  thread_info->suspend_count = thread->suspend_count();
  thread_info->priority = thread->priority();
  thread_info->tls_base_ptr = tls_base_address;
  thread_info->start_ptr = start_address;
  thread_info->stack_base_ptr = stack_base_address;
  thread_info->stack_limit_ptr = stack_limit_address;
  thread_info->create_time = thread->creation_time();
  thread_info->stack_slack_space = 0;
  thread_info->thread_name_ptr = thread_info_address;
  thread_info->thread_name_length = thread_name_size;
  thread_info->current_processor = 0;

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetThreadInfoEx, kDebug, kSketchy);

dword_result_t DmGetThreadList_entry(lpdword_t thread_ids_ptr,
                                     lpdword_t thread_ids_size_ptr) {
  if (!thread_ids_ptr || !thread_ids_size_ptr) {
    return X_E_INVALIDARG;
  }

  const uint32_t array_entries = *thread_ids_size_ptr;
  uint32_t array_size = sizeof(uint32_t) * array_entries;

  auto thread_ids = kernel_state()->GetAllThreadIDs();
  uint32_t thread_ids_count = static_cast<uint32_t>(thread_ids.size());

  if (thread_ids_count > array_entries) {
    return XBDM_BUFFER_TOO_SMALL;
  }

  if (thread_ids_count > MAX_FRAMES_TO_CAPTURE) {
    return XBDM_UNSUCCESSFUL;
  }

  std::memset(thread_ids_ptr, 0, array_size);

  for (uint32_t i = 0; const auto thread_id : thread_ids) {
    thread_ids_ptr[i] = thread_id;
    i++;
  }

  *thread_ids_size_ptr = thread_ids_count;

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetThreadList, kDebug, kImplemented);

dword_result_t DmSuspendThread_entry(dword_t thread_id) {
  auto thread = kernel_state()->GetThreadByID(thread_id);

  if (!thread) {
    return XBDM_UNSUCCESSFUL;
  }

  X_STATUS result = thread->Suspend();

  if (XFAILED(result)) {
    return XBDM_UNSUCCESSFUL;
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmSuspendThread, kDebug, kImplemented);

dword_result_t DmResumeThread_entry(dword_t thread_id) {
  auto thread = kernel_state()->GetThreadByID(thread_id);

  if (!thread) {
    return XBDM_UNSUCCESSFUL;
  }

  X_STATUS result = thread->Resume();

  if (XFAILED(result)) {
    return XBDM_UNSUCCESSFUL;
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmResumeThread, kDebug, kImplemented);

dword_result_t DmOpenNotificationSession_entry(dword_t flags,
                                               lpvoid_t dmn_session_ptr) {
  if (!dmn_session_ptr) {
    return X_E_INVALIDARG;
  }

  *dmn_session_ptr = 0;

  // Prevents 555308C2 from crashing
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmOpenNotificationSession, kDebug, kStub);

dword_result_t DmNotify_entry(lpvoid_t dmn_session_ptr, dword_t notification,
                              lpvoid_t callback_ptr) {
  if (!dmn_session_ptr) {
    return X_E_INVALIDARG;
  }

  // Prevents 555308C2 from crashing
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmNotify, kDebug, kStub);

dword_result_t DmStartProfiling_entry(lpstring_t log_file_name_ptr,
                                      dword_t buffer_size) {
  if (!log_file_name_ptr) {
    return X_E_INVALIDARG;
  }

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmStartProfiling, kDebug, kStub);

dword_result_t DmStopProfiling_entry() { return XBDM_SUCCESSFUL; }
DECLARE_XBDM_EXPORT1(DmStopProfiling, kDebug, kStub);

dword_result_t DmSetProfilingOptions_entry(dword_t flags) {
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmSetProfilingOptions, kDebug, kStub);

dword_result_t DmSetDumpMode_entry(dword_t dump_mode) {
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmSetDumpMode, kDebug, kStub);

dword_result_t DmGetDumpMode_entry(lpdword_t dump_mode_ptr) {
  if (!dump_mode_ptr) {
    return 0x82DA0017u;
  }

  *dump_mode_ptr = 0;

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetDumpMode, kDebug, kStub);

struct DM_DUMP_SETTINGS_RAW {
  uint8_t data[0x108];
};
static_assert_size(DM_DUMP_SETTINGS_RAW, 0x108);

dword_result_t DmGetDumpSettings_entry(
    pointer_t<DM_DUMP_SETTINGS_RAW> settings_ptr) {
  if (!settings_ptr) {
    return 0x82DA0017u;
  }

  settings_ptr.Zero();

  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmGetDumpSettings, kDebug, kStub);


struct X_DM_QUERY_MEMORY_STATISTICS_RESULT {
  xe::be<uint32_t> size;
  xe::be<uint32_t> total_pages;
  xe::be<uint32_t> available_pages;
  xe::be<uint32_t> stack_pages;
  xe::be<uint32_t> virtual_page_table_pages;
  xe::be<uint32_t> system_page_table_pages;
  xe::be<uint32_t> pool_pages;
  xe::be<uint32_t> virtual_mapped_pages;
  xe::be<uint32_t> image_pages;
  xe::be<uint32_t> file_cache_pages;
  xe::be<uint32_t> contiguous_pages;
  xe::be<uint32_t> debugger_pages;
};
static_assert_size(X_DM_QUERY_MEMORY_STATISTICS_RESULT, 48);

dword_result_t DmQueryTitleMemoryStatistics_entry(
    pointer_t<X_DM_QUERY_MEMORY_STATISTICS_RESULT> stats_ptr) {
  if (stats_ptr->size != sizeof(X_DM_QUERY_MEMORY_STATISTICS_RESULT)) {
    return X_E_INVALIDARG;
  }

  xe::kernel::xboxkrnl::X_MM_QUERY_STATISTICS_RESULT stats;
  stats.size = sizeof(xe::kernel::xboxkrnl::X_MM_QUERY_STATISTICS_RESULT);
  dword_result_t result = xe::kernel::xboxkrnl::xeMmQueryStatistics(&stats);
  if (result < 0) {
    return X_HRESULT_FROM_NT(result);
  }

  stats_ptr->available_pages = stats.title.available_pages;
  stats_ptr->stack_pages = stats.title.stack_pages;
  stats_ptr->virtual_page_table_pages = stats.title.page_table_pages;
  stats_ptr->system_page_table_pages = 0;
  stats_ptr->pool_pages = stats.title.pool_pages;
  stats_ptr->virtual_mapped_pages =
      stats.title.heap_pages + stats.title.virtual_pages;
  stats_ptr->image_pages = stats.title.image_pages;
  stats_ptr->file_cache_pages = stats.title.cache_pages;
  stats_ptr->contiguous_pages = stats.title.physical_pages;
  stats_ptr->debugger_pages = 0;
  stats_ptr->total_pages =
      stats_ptr->available_pages + stats_ptr->stack_pages +
      stats_ptr->virtual_page_table_pages + stats_ptr->pool_pages +
      stats_ptr->virtual_mapped_pages + stats_ptr->image_pages +
      stats_ptr->file_cache_pages + stats_ptr->contiguous_pages;
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmQueryTitleMemoryStatistics, kDebug, kStub);

dword_result_t DmIsFastCAPEnabled_entry() { return XBDM_UNSUCCESSFUL; }
DECLARE_XBDM_EXPORT1(DmIsFastCAPEnabled, kDebug, kStub);

dword_result_t DmPMCInstallAndStart_entry(dword_t group_setup) {
  // Not initialized, so let's initialize it
  if (kernel_state()->xbdm_counters_address[0] == 0) {
    kernel_state()->InitializeXbdmCpuCounters();
  }
  return XBDM_SUCCESSFUL;
}
DECLARE_XBDM_EXPORT1(DmPMCInstallAndStart, kDebug, kSketchy);

dword_result_t DmPMCGetCounterName_entry(dword_t counter_id) {
  // This returns pointer to already preallocated string with counter names.
  // We should make allocation somewhere during xbdm initialization once
  return kernel_state()->xbdm_counters_address
      [counter_id < 0x10 ? static_cast<uint32_t>(counter_id) : 0x10];
}
DECLARE_XBDM_EXPORT1(DmPMCGetCounterName, kDebug, kSketchy);

void __CAP_Start_Profiling_entry(dword_t a1, dword_t a2) {}

DECLARE_XBDM_EXPORT1(__CAP_Start_Profiling, kDebug, kStub);

void __CAP_End_Profiling_entry() {}

DECLARE_XBDM_EXPORT1(__CAP_End_Profiling, kDebug, kStub);

void __CAP_Enter_Function_entry() {}

DECLARE_XBDM_EXPORT1(__CAP_Enter_Function, kDebug, kStub);

void __CAP_Exit_Function_entry() {}

DECLARE_XBDM_EXPORT1(__CAP_Exit_Function, kDebug, kStub);

}  // namespace xbdm
}  // namespace kernel
}  // namespace xe

DECLARE_XBDM_EMPTY_REGISTER_EXPORTS(Misc);
