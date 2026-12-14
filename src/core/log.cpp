#include "core/log.h"

#include <windows.h>
#include <dbghelp.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <mutex>
#include <string>
#include <vector>

#include "core/package_identity.h"
#include "core/portable.h"
#include "core/settings.h"
#include "core/storage.h"

namespace pellic {

namespace {

std::mutex g_logMutex;
std::wstring g_dirOverride;
uint64_t g_maxBytesOverride = 0;
wchar_t g_role[24] = L"pellic";
std::atomic<bool> g_inCrashHandler{false};

std::wstring JoinPathLocal(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) {
        return name;
    }
    if (dir.back() == L'\\' || dir.back() == L'/') {
        return dir + name;
    }
    return dir + L"\\" + name;
}

bool EnsureDirectoryTree(const std::wstring& dir) {
    if (dir.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        EnsureDirectoryTree(dir.substr(0, slash));
    }
    return ::CreateDirectoryW(dir.c_str(), nullptr) != FALSE || ::GetLastError() == ERROR_ALREADY_EXISTS;
}

std::wstring LocalAppDataDir() {
    PWSTR path = nullptr;
    std::wstring result;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)) && path) {
        result = path;
    }
    if (path) {
        ::CoTaskMemFree(path);
    }
    if (result.empty()) {
        wchar_t buf[MAX_PATH * 2]{};
        const DWORD len = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
        if (len > 0 && len < std::size(buf)) {
            result = buf;
        }
    }
    return result;
}

std::wstring ResolveLogDir() {
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (!g_dirOverride.empty()) {
            return g_dirOverride;
        }
    }
    if (IsStorageDirOverridden()) {
        return JoinPathLocal(GetPicturesPellicDir(), L"logs");
    }
    const std::wstring portable = GetPortableDataDir();
    if (!portable.empty()) {
        return JoinPathLocal(portable, L"logs");
    }
    const std::wstring localAppData = LocalAppDataDir();
    if (localAppData.empty()) {
        return {};
    }
    if (IsPackagedApp()) {
        // %LOCALAPPDATA% writes of a packaged app land in its LocalCache\Local copy; use that real
        // folder directly so "open the log folder" shows the files to Explorer too.
        const std::wstring family = GetPackageFamilyName();
        if (!family.empty()) {
            return JoinPathLocal(
                JoinPathLocal(JoinPathLocal(JoinPathLocal(localAppData, L"Packages\\" + family), L"LocalCache\\Local"),
                              ProfileFolderName()),
                L"logs");
        }
    }
    return JoinPathLocal(JoinPathLocal(localAppData, ProfileFolderName()), L"logs");
}

std::string ToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int len = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), len, nullptr, nullptr);
    return out;
}

const wchar_t* LevelName(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Warning:
        return L"WARN ";
    case LogLevel::Error:
        return L"ERROR";
    default:
        return L"INFO ";
    }
}

HANDLE OpenForAppend(const std::wstring& path) {
    return ::CreateFileW(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
}

std::wstring TimestampForFileName() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    wchar_t buf[32]{};
    std::swprintf(
        buf,
        std::size(buf),
        L"%04u%02u%02u-%02u%02u%02u",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond));
    return buf;
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* exception) {
    bool expected = false;
    if (g_inCrashHandler.compare_exchange_strong(expected, true)) {
        WriteCrashDump(exception, nullptr);
    }
    return EXCEPTION_CONTINUE_SEARCH;  // Windows Error Reporting still records the crash
}

}  // namespace

void SetLogProcessRole(const wchar_t* role) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    ::wcsncpy_s(g_role, role ? role : L"pellic", _TRUNCATE);
}

std::wstring FormatErrorCode(uint32_t code) {
    wchar_t buf[48]{};
    std::swprintf(buf, std::size(buf), L"error %lu (0x%08lX)", static_cast<unsigned long>(code), static_cast<unsigned long>(code));
    return buf;
}

std::wstring LogFileNameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring GetLogDir() {
    const std::wstring dir = ResolveLogDir();
    if (dir.empty() || !EnsureDirectoryTree(dir)) {
        return {};
    }
    return dir;
}

std::wstring GetLogFilePath() {
    const std::wstring dir = GetLogDir();
    return dir.empty() ? std::wstring{} : JoinPathLocal(dir, L"pellic.log");
}

void LogWrite(LogLevel level, const wchar_t* component, const std::wstring& message) {
    const DWORD savedError = ::GetLastError();  // callers often log right before reading it
    const std::wstring path = GetLogFilePath();
    if (path.empty()) {
        ::SetLastError(savedError);
        return;
    }

    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    std::wstring role;
    uint64_t maxBytes = kMaxLogFileBytes;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        role = g_role;
        if (g_maxBytesOverride != 0) {
            maxBytes = g_maxBytesOverride;
        }
    }
    wchar_t head[96]{};
    std::swprintf(
        head,
        std::size(head),
        L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%ls %lu] %ls ",
        static_cast<unsigned>(st.wYear),
        static_cast<unsigned>(st.wMonth),
        static_cast<unsigned>(st.wDay),
        static_cast<unsigned>(st.wHour),
        static_cast<unsigned>(st.wMinute),
        static_cast<unsigned>(st.wSecond),
        static_cast<unsigned>(st.wMilliseconds),
        role.c_str(),
        static_cast<unsigned long>(::GetCurrentProcessId()),
        LevelName(level));
    std::wstring line = head;
    line += component ? component : L"app";
    line += L": ";
    for (const wchar_t ch : message) {
        line += (ch == L'\r' || ch == L'\n') ? L' ' : ch;
    }
    line += L"\r\n";
    const std::string bytes = ToUtf8(line);

    std::lock_guard<std::mutex> lock(g_logMutex);
    HANDLE file = OpenForAppend(path);
    if (file == INVALID_HANDLE_VALUE) {
        ::SetLastError(savedError);
        return;
    }
    LARGE_INTEGER size{};
    if (::GetFileSizeEx(file, &size) && static_cast<uint64_t>(size.QuadPart) + bytes.size() > maxBytes &&
        size.QuadPart > 0) {
        ::CloseHandle(file);
        const std::wstring previous = path.substr(0, path.size() - 4) + L".1.log";
        ::MoveFileExW(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING);
        file = OpenForAppend(path);
        if (file == INVALID_HANDLE_VALUE) {
            ::SetLastError(savedError);
            return;
        }
    }
    DWORD written = 0;
    ::WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    ::CloseHandle(file);
    ::SetLastError(savedError);
}

void PruneCrashDumps(const std::wstring& dir, size_t keep) {
    if (dir.empty()) {
        return;
    }
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd{};
    HANDLE find = ::FindFirstFileW(JoinPathLocal(dir, L"crash-*.dmp").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            names.emplace_back(fd.cFileName);
        }
    } while (::FindNextFileW(find, &fd));
    ::FindClose(find);
    if (names.size() <= keep) {
        return;
    }
    // Names start with the local time (crash-YYYYMMDD-HHMMSS-pid), so they sort oldest first.
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + keep < names.size(); ++i) {
        ::DeleteFileW(JoinPathLocal(dir, names[i]).c_str());
    }
}

bool WriteCrashDump(EXCEPTION_POINTERS* exception, std::wstring* outPath) {
    const std::wstring dir = GetLogDir();
    if (dir.empty()) {
        return false;
    }
    PruneCrashDumps(dir, kMaxCrashDumps > 0 ? kMaxCrashDumps - 1 : 0);

    std::wstring name = L"crash-" + TimestampForFileName() + L"-" + std::to_wstring(::GetCurrentProcessId()) + L".dmp";
    const std::wstring path = JoinPathLocal(dir, name);

    // Which module faulted, as module+offset (matches the WER event and maps with Pellic.pdb).
    std::wstring where = L"unknown address";
    DWORD code = 0;
    if (exception && exception->ExceptionRecord) {
        code = exception->ExceptionRecord->ExceptionCode;
        const auto address = reinterpret_cast<uintptr_t>(exception->ExceptionRecord->ExceptionAddress);
        HMODULE module = nullptr;
        if (::GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(address),
                &module) &&
            module) {
            wchar_t modulePath[MAX_PATH]{};
            ::GetModuleFileNameW(module, modulePath, MAX_PATH);
            wchar_t buf[64]{};
            std::swprintf(buf, std::size(buf), L"+0x%llx", static_cast<unsigned long long>(address - reinterpret_cast<uintptr_t>(module)));
            where = LogFileNameOf(modulePath) + buf;
        }
    }

    bool ok = false;
    HMODULE dbghelp = ::LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dbghelp) {
        using MiniDumpWriteDumpFn = BOOL(WINAPI*)(
            HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION,
            PMINIDUMP_CALLBACK_INFORMATION);
        const auto writeDump = reinterpret_cast<MiniDumpWriteDumpFn>(::GetProcAddress(dbghelp, "MiniDumpWriteDump"));
        if (writeDump) {
            HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                MINIDUMP_EXCEPTION_INFORMATION info{};
                info.ThreadId = ::GetCurrentThreadId();
                info.ExceptionPointers = exception;
                info.ClientPointers = FALSE;
                ok = writeDump(
                         ::GetCurrentProcess(),
                         ::GetCurrentProcessId(),
                         file,
                         static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo),
                         exception ? &info : nullptr,
                         nullptr,
                         nullptr) != FALSE;
                ::CloseHandle(file);
                if (!ok) {
                    ::DeleteFileW(path.c_str());
                }
            }
        }
        ::FreeLibrary(dbghelp);
    }

    LogError(
        L"crash",
        L"unhandled exception " + FormatErrorCode(code) + L" at " + where + (ok ? L", dump " + name : L", no dump written"));
    if (ok && outPath) {
        *outPath = path;
    }
    return ok;
}

void InstallCrashHandler() {
    ::SetUnhandledExceptionFilter(&CrashFilter);
}

void SetLogDirOverrideForTest(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_dirOverride = dir;
}

void SetLogMaxBytesForTest(uint64_t bytes) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_maxBytesOverride = bytes;
}

}  // namespace pellic
