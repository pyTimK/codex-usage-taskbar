#pragma once

#include <windows.h>
#include <filesystem>
#include <string>

// Log only fixed diagnostic descriptions and numeric errors, never protocol bodies.
std::filesystem::path DiagnosticDirectory();
void StartDiagnosticLog(const std::filesystem::path& directory = {},
    const std::wstring& filename = L"native-events.log", size_t maxBytes = 1024 * 1024);
void StopDiagnosticLog() noexcept;
void LogDiagnostic(const wchar_t* component, const std::wstring& event, DWORD error = 0) noexcept;

class DiagnosticScope {
public:
    DiagnosticScope(const wchar_t* component, const wchar_t* operation) noexcept;
    ~DiagnosticScope();
private:
    const wchar_t* component_;
    const wchar_t* operation_;
    ULONGLONG started_;
};
