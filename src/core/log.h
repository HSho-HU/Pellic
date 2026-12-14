#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace pellic {

// Local diagnostics for support: a small text log and crash dumps, kept on this PC only and never
// sent anywhere. Nothing stays open between writes (each line opens, appends and closes the file),
// so an idle tray holds no handle and no buffer for it.
//
// Folder (GetLogDir): an active storage-dir override puts it in "<storage dir>\logs" (tests and
// benchmarks never write to the real profile); portable mode uses "<exe dir>\data\logs"; a packaged
// (Store) app uses its package LocalCache folder so Explorer can open it; otherwise
// "%LOCALAPPDATA%\Pellic\logs".
//
// Lines never carry captured content, window titles or full paths of the user's files: only the
// event, a file name at most, and error codes.

enum class LogLevel { Info, Warning, Error };

inline constexpr uint64_t kMaxLogFileBytes = 1024 * 1024;  // pellic.log, then pellic.1.log
inline constexpr size_t kMaxCrashDumps = 5;

// Short name of this process in every line ("tray", "record", "probe", ...).
void SetLogProcessRole(const wchar_t* role);

void LogWrite(LogLevel level, const wchar_t* component, const std::wstring& message);
inline void LogInfo(const wchar_t* component, const std::wstring& message) {
    LogWrite(LogLevel::Info, component, message);
}
inline void LogWarning(const wchar_t* component, const std::wstring& message) {
    LogWrite(LogLevel::Warning, component, message);
}
inline void LogError(const wchar_t* component, const std::wstring& message) {
    LogWrite(LogLevel::Error, component, message);
}

// "error 5 (0x00000005)" for a Win32 error or HRESULT value.
std::wstring FormatErrorCode(uint32_t code);
// File name part of a path, so log lines do not carry the user's folder names.
std::wstring LogFileNameOf(const std::wstring& path);

// Creates the folder when missing; empty when no location can be resolved.
std::wstring GetLogDir();
std::wstring GetLogFilePath();

// Unhandled exceptions write "crash-<time>-<pid>.dmp" (MiniDumpNormal + thread info, dbghelp
// loaded only at that moment) and a log line, keep the newest kMaxCrashDumps, then let Windows
// Error Reporting handle the crash as before.
void InstallCrashHandler();
bool WriteCrashDump(EXCEPTION_POINTERS* exception, std::wstring* outPath = nullptr);
// Deletes the oldest crash-*.dmp files in dir so that at most `keep` remain.
void PruneCrashDumps(const std::wstring& dir, size_t keep);

void SetLogDirOverrideForTest(const std::wstring& dir);
// 0 restores kMaxLogFileBytes.
void SetLogMaxBytesForTest(uint64_t bytes);

}  // namespace pellic
