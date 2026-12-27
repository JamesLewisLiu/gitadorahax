#include "native_error.hpp"
#include "buildconfig.hpp"
#include "debug_panel.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>

#include "3rd_party/MinHook.h"

#include "log.hpp"

namespace native_error {
namespace {
using Byte   = std::uint8_t;
using Lookup = const void* (*)(int, int);

const Byte* game;
Lookup original;

// Both M32-007 images use the same native error table and STEP history.
constexpr size_t lookup_rva   = 0x1a6a10;
constexpr size_t fallback_rva = 0x5da960;
constexpr size_t step_count   = 0x2f7519c;
constexpr size_t step_next    = 0x2f4d224;
constexpr size_t step_ring    = 0x35f2460;

// The regular log opens with "w" on startup. Replace this one-record file
// only after a complete new error record has reached disk.
bool save_last_error(const std::string& line) {
    const auto dir =
        std::filesystem::path(config.logfile.value_or("gitadorahax.log")).parent_path();
    const auto path = dir / L"gitadorahax-last-error.log";
    const auto temp = dir / fmt::format(L"gitadorahax-last-error.{}.{}.tmp", GetCurrentProcessId(),
                                GetCurrentThreadId());
    const HANDLE file = CreateFileW(
        temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    const bool complete =
        WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) &&
        written == line.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (complete &&
        MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temp.c_str());
    return false;
}

void format_frame(fmt::memory_buffer& out, const void* pc) {
    MEMORY_BASIC_INFORMATION info{};
    char name[MAX_PATH]{};
    if (VirtualQuery(pc, &info, sizeof(info)) && info.Type == MEM_IMAGE) {
        const auto length =
            GetModuleFileNameA(static_cast<HMODULE>(info.AllocationBase), name, MAX_PATH);
        if (length && length < MAX_PATH) {
            const char* slash = std::strrchr(name, '\\');
            const auto offset = uintptr_t(pc) - uintptr_t(info.AllocationBase);
            fmt::format_to(std::back_inserter(out), "{}+{:#x}", slash ? slash + 1 : name, offset);
            return;
        }
    }
    fmt::format_to(std::back_inserter(out), "unknown");
}

void log_fallback(int code, int subcode, const void* caller) {
    const auto count = std::min(
        uint32_t(*reinterpret_cast<const volatile uint32_t*>(game + step_count)), uint32_t{4});
    const auto next  = *reinterpret_cast<const volatile uint32_t*>(game + step_next);
    const auto* ring = reinterpret_cast<const volatile uint32_t*>(game + step_ring);
    fmt::memory_buffer steps;
    for (uint32_t i = 0; i < count; ++i) {
        fmt::format_to(
            std::back_inserter(steps), "{}{:x}", i ? ":" : "", uint32_t(ring[(next - 1 - i) & 31]));
    }

    fmt::memory_buffer frames;
    format_frame(frames, caller);
    // The immediate caller is usually the native error presenter. Include its
    // callers to distinguish reports from different game scenes and modules.
    void* stack[12];
    const unsigned depth = CaptureStackBackTrace(0, 12, stack, nullptr);
    bool found_caller    = false;
    for (unsigned i = 0; i < depth; ++i) {
        if (found_caller) {
            fmt::format_to(std::back_inserter(frames), " <- ");
            format_frame(frames, stack[i]);
        }
        found_caller |= stack[i] == caller;
    }
    SYSTEMTIME now{};
    GetSystemTime(&now);
    auto message     = fmt::format("M32-007 error 1699 raw_code={} sub_code={} STEP={} stack={} "
                                   "UTC={:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
        code, subcode, count ? fmt::to_string(steps) : "none", fmt::to_string(frames), now.wYear,
        now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    if (g_build_config.debug_panel)
        message += g_build_config.debug_panel->ea3_fault();
    const bool saved = save_last_error(message + "\r\n");
    log_warning("{}", message);
    if (!saved)
        log_warning("Could not replace gitadorahax-last-error.log");
    if (g_build_config.debug_panel)
        g_build_config.debug_panel->report(message);
}

__declspec(noinline) const void* observe(int code, int subcode) {
    const void* record = original(code, subcode);
    if (record == game + fallback_rva) {
        const DWORD saved_error = GetLastError();
        try {
            log_fallback(code, subcode, __builtin_return_address(0));
        } catch (...) {
            // Diagnostics must never interrupt presentation of the native error.
        }
        SetLastError(saved_error);
    }
    return record;
}
} // namespace

void install() {
    auto* base = reinterpret_cast<Byte*>(GetModuleHandleW(L"gdxg.dll"));
    if (!base)
        return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->FileHeader.TimeDateStamp != 0x69435e80 || nt->OptionalHeader.SizeOfImage != 0x35b68000)
        return;
    // Verify lookup prologue, branch to the 1699 record, and source of the native STEP ring.
    constexpr Byte prologue[] = {
        0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xfa};
    constexpr Byte fallback[] = {0x41, 0x83, 0xf8, 0x32, 0x75, 0x46, 0x45, 0x85, 0xc9, 0x79, 0x12,
        0x48, 0x8d, 0x05, 0xab, 0x3e, 0x43, 0};
    constexpr Byte count_check[] = {0x41, 0xb9, 4, 0, 0, 0, 0x44, 0x39, 0x0d, 0x1a, 0xf6, 0xdc, 2};
    constexpr Byte ring_read[] = {0x44, 0x8b, 0x15, 0x79, 0x76, 0xda, 2, 0x4c, 0x8d, 5, 0x9e, 0xa0,
        0x80, 0x30, 0x4c, 0x8d, 0x1d, 0xa7, 0xc8, 0x44, 3};
    if (std::memcmp(base + lookup_rva, prologue, sizeof(prologue)) ||
        std::memcmp(base + 0x1a6aa3, fallback, sizeof(fallback)) ||
        std::memcmp(base + 0x1a5b75, count_check, sizeof(count_check)) ||
        std::memcmp(base + 0x1a5ba4, ring_read, sizeof(ring_read)) ||
        *reinterpret_cast<const int*>(base + fallback_rva + 8) != 1699)
        return;
    if (MH_CreateHook(base + lookup_rva, reinterpret_cast<void*>(&observe),
            reinterpret_cast<void**>(&original)) == MH_OK) {
        game = base;
        log_info("M32-007 native error 1699 diagnostics registered");
    }
}
} // namespace native_error
