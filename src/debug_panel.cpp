#include "debug_panel.hpp"
#include "song_search.hpp"
#include "log.hpp"
#include <windows.h>
#include <dbghelp.h>
#include <atomic>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>

namespace {
namespace fs = std::filesystem;
HMODULE instance;
fs::path directory;
std::atomic_bool auto_started{}, manual_busy{}, show_error_panel{};
std::mutex writer, status_lock;
std::wstring status = L"Ready. Minidumps are saved in the gitadorahax-debug folder.";
void display(std::wstring value) {
    std::lock_guard lock(status_lock);
    status = std::move(value);
}

struct Request {
    std::string message;
    DWORD thread;
    CONTEXT context{};
    bool automatic;
};

DWORD write_dump(Request& request) {
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) return ec.value();
    static HMODULE library = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return ERROR_MOD_NOT_FOUND;
    static auto dump = reinterpret_cast<decltype(&MiniDumpWriteDump)>(GetProcAddress(library, "MiniDumpWriteDump"));
    if (!dump) return ERROR_PROC_NOT_FOUND;
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    const auto name = fmt::format(L"{}-{:08x}{:08x}-{}.dmp", request.automatic ? L"1699" : L"manual",
                                  time.dwHighDateTime, time.dwLowDateTime, GetCurrentProcessId());
    const auto path = directory / name;
    const auto temp = path.wstring() + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    // The game reports an application error without raising a Windows exception.
    // This synthetic record lets .ecxr select the original reporting thread.
    EXCEPTION_RECORD record{};
    record.ExceptionCode = 0xe0001699;
    record.ExceptionAddress = reinterpret_cast<void*>(request.context.Rip);
    EXCEPTION_POINTERS pointers{&record, &request.context};
    MINIDUMP_EXCEPTION_INFORMATION exception{request.thread, &pointers, FALSE};
    MINIDUMP_USER_STREAM comment{CommentStreamA, static_cast<ULONG>(request.message.size()+1), request.message.data()};
    MINIDUMP_USER_STREAM_INFORMATION streams{1, &comment};
    const BOOL ok = dump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpWithThreadInfo,
                         request.automatic ? &exception : nullptr, &streams, nullptr);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (!FlushFileBuffers(file) && !error) error = GetLastError();
    CloseHandle(file);
    if (!error && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) error = GetLastError();
    if (error) DeleteFileW(temp.c_str());
    else {
        display(L"Saved: " + name);
        log_info("gitadorahax Debug dump saved: {}", path.string());
    }
    return error;
}

DWORD WINAPI capture(void* arg) {
    std::unique_ptr<Request> request(static_cast<Request*>(arg));
    DWORD error = ERROR_GEN_FAILURE;
    try {
        std::lock_guard lock(writer); // DbgHelp is single-threaded.
        error = write_dump(*request);
        if (error) {
            display(fmt::format(L"Dump failed (Windows error {:#x}).", error));
            log_warning("gitadorahax Debug dump failed: {:#x}", error);
        }
    } catch (...) { log_warning("gitadorahax Debug dump failed while preparing the file"); }
    if (!request->automatic || error)
        (request->automatic ? auto_started : manual_busy).store(false);
    return error;
}

void submit(bool automatic, const std::string& message) {
    if (directory.empty()) return;
    auto& busy = automatic ? auto_started : manual_busy;
    if (busy.load()) return;
    auto request = std::make_unique<Request>();
    request->automatic = automatic;
    request->thread = GetCurrentThreadId();
    request->message = message;
    if (automatic) RtlCaptureContext(&request->context);
    if (busy.exchange(true)) return;
    if (automatic) show_error_panel = true;
    auto raw = request.release();
    HANDLE worker = CreateThread(nullptr, 0, capture, raw, 0, nullptr);
    if (!worker) {
        auto error = GetLastError();
        delete raw;
        busy = false;
        log_warning("gitadorahax Debug worker creation failed: {}", error);
        return;
    }
    // Keep the reporting stack live while collecting it, with a bounded wait.
    if (automatic) WaitForSingleObject(worker, 4000);
    CloseHandle(worker);
}

constexpr int manual_button = 101;
LRESULT CALLBACK panel(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        auto add = [&](const wchar_t* type, const wchar_t* text, int id, int top, int width, int height, DWORD style = 0) {
            HWND control = CreateWindowW(type, text, WS_VISIBLE | WS_CHILD | style, 16, top, width, height,
                                         window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
            return control != nullptr;
        };
        if (!add(L"STATIC", L"Save a snapshot of the running game to investigate freezes, display issues, or other problems.\r\n"
                             L"Press 0 in the game to show or hide this window.", 103, 14, 506, 50) ||
            !add(L"STATIC", L"", 102, 68, 506, 34) ||
            !add(L"BUTTON", L"Save minidump", manual_button, 108, 148, 30, WS_TABSTOP))
            return -1;
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == manual_button && HIWORD(wp) == BN_CLICKED) {
            try { submit(false, "Manual gitadorahax snapshot"); } catch (...) { log_warning("gitadorahax Debug snapshot unavailable"); }
        }
        return 0;
    case WM_TIMER: {
        static bool held;
        bool down = (GetAsyncKeyState('0') & 0x8000) != 0;
        DWORD pid = 0;
        const HWND foreground = GetForegroundWindow();
        GetWindowThreadProcessId(foreground, &pid);
        if (down && !held && pid == GetCurrentProcessId() && !song_search::visible()) {
            ShowWindow(window, IsWindowVisible(window) ? SW_HIDE : SW_SHOWNOACTIVATE);
            log_info("gitadorahax Debug panel {} via top-row 0", IsWindowVisible(window) ? "shown" : "hidden");
        }
        if (show_error_panel.exchange(false))
            ShowWindow(window, SW_SHOWNOACTIVATE);
        held = down;
        if (IsWindowVisible(window)) {
            std::lock_guard lock(status_lock);
            static std::wstring shown;
            if (shown != status) {
                SetDlgItemTextW(window, 102, status.c_str());
                shown = status;
            }
        }
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(window, SW_HIDE);
        return 0;
    default: return DefWindowProcW(window, msg, wp, lp);
    }
}

DWORD WINAPI run_panel(void*) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = panel;
    cls.hInstance = instance;
    cls.lpszClassName = L"GitadorahaxDebug";
    cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    if (!RegisterClassW(&cls)) { log_warning("gitadorahax Debug window registration failed: {}", GetLastError()); return 1; }
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, cls.lpszClassName, L"gitadorahax Debug",
        WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT, 560, 194, nullptr, nullptr, instance, nullptr);
    if (!window || !SetTimer(window, 1, 16, nullptr)) { log_warning("gitadorahax Debug window unavailable: {}", GetLastError()); return 1; }
    log_info("gitadorahax Debug panel ready (PID {}): top-row 0 toggles the window", GetCurrentProcessId());
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void start() {
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&instance), &instance)) {
        log_warning("gitadorahax Debug startup failed to pin the hook DLL: {}", GetLastError());
        return;
    }
    std::error_code ec;
    const auto log = fs::absolute(fs::path(config.logfile.value_or("gitadorahax.log")), ec);
    if (ec) { log_warning("gitadorahax Debug output directory unavailable: {}", ec.value()); return; }
    directory = log.parent_path() / L"gitadorahax-debug";
    HANDLE ui = CreateThread(nullptr, 0, run_panel, nullptr, 0, nullptr);
    if (ui) CloseHandle(ui);
    else log_warning("gitadorahax Debug panel thread unavailable: {}", GetLastError());
    log_info("gitadorahax Debug build; dump directory={}", directory);
}
void report(const std::string& message) { submit(true, message); }

std::string ea3_fault() {
    auto* module = GetModuleHandleW(L"avs2-ea3.dll");
    if (!module) return " EA3=fault record unavailable";
    auto* base = reinterpret_cast<const unsigned char*>(module);
    // M32-007 EA3 2.17.4 r8528. Both the status reader and first-fault
    // writer reference this packed record. Other builds are left unidentified.
    auto read = [&](const void* address, auto& out) {
        SIZE_T bytes{};
        return ReadProcessMemory(GetCurrentProcess(), address, &out, sizeof(out), &bytes) && bytes == sizeof(out);
    };
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 pe{};
    if (!read(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 65536 ||
        !read(base + dos.e_lfanew, pe) || pe.Signature != IMAGE_NT_SIGNATURE ||
        pe.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || pe.FileHeader.TimeDateStamp != 0x5fa876e9 ||
        pe.OptionalHeader.SizeOfImage != 0x85000)
        return " EA3=unrecognized build";
    auto matches = [&](unsigned rva, auto signature) {
        decltype(signature) actual{};
        return read(base + rva, actual) && actual == signature;
    };
    if (!matches(0x1bf53, std::to_array<unsigned char>({0x48,0x8b,0x05,0xde,0x12,0x06,0x00,0x66,0x85,0xc0})) ||
        !matches(0x1c2cc, std::to_array<unsigned char>({0xf0,0x4c,0x0f,0xb1,0x15,0x63,0x0f,0x06,0x00})))
        return " EA3=unrecognized fault layout";
    std::uint64_t packed{};
    if (!read(base + 0x7d238, packed)) return " EA3=fault record unavailable";
    return fmt::format(" EA3_latched={} EA3_main={} EA3_sub={}", packed & 0xffff,
                       (packed >> 16) & 0xffff, packed >> 32);
}
} // namespace

const DebugPanel gitadorahax_debug{start, ea3_fault, report};
