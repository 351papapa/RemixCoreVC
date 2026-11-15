#pragma once

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

class DiagnosticLog {
public:
    explicit DiagnosticLog(std::filesystem::path path) : m_path(std::move(path)) {}

    void append(std::string_view message, std::string_view prefix = {}, bool newline = false) {
        if (message.size() > MaxBytes || prefix.size() > MaxBytes - message.size()) return;
        const size_t bytes = prefix.size() + message.size() + size_t(newline);
        if (bytes == 0 || bytes > MaxBytes || m_path.empty()) return;

        std::lock_guard<std::mutex> lock(m_mutex);
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(m_path.c_str(), GetFileExInfoStandard, &data)) {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
            const uint64_t size = (uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            if (size > MaxBytes) {
                // Keep an older, unbounded log separate from the rotating pair.
                FILETIME now{};
                GetSystemTimeAsFileTime(&now);
                const uint64_t timestamp = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
                const auto archive = sibling(L".pre-limit-" + std::to_wstring(timestamp));
                if (!MoveFileExW(m_path.c_str(), archive.c_str(), 0)) return;
            } else if (size > MaxBytes - bytes) {
                const auto previous = sibling(L".previous");
                if (!MoveFileExW(m_path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
            }
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            return;
        }

        FILE* file = nullptr;
        if (_wfopen_s(&file, m_path.c_str(), L"ab") || !file) return;
        if (!prefix.empty()) std::fwrite(prefix.data(), 1, prefix.size(), file);
        if (!message.empty()) std::fwrite(message.data(), 1, message.size(), file);
        if (newline) std::fputc('\n', file);
        std::fclose(file);
    }

    void appendFormat(const char* format, ...) {
        va_list args;
        va_start(args, format);
        appendV(format, args);
        va_end(args);
    }

    void appendV(const char* format, va_list args, std::string_view prefix = {}, bool newline = false) {
        char line[2048];
        va_list copied;
        va_copy(copied, args);
        const int length = std::vsnprintf(line, sizeof(line), format, copied);
        va_end(copied);
        if (length < 0 || size_t(length) > MaxBytes) return;
        if (size_t(length) < sizeof(line)) {
            append(std::string_view(line, size_t(length)), prefix, newline);
        } else {
            std::string buffer(size_t(length) + 1, '\0');
            if (std::vsnprintf(buffer.data(), buffer.size(), format, args) == length)
                append(std::string_view(buffer.data(), size_t(length)), prefix, newline);
        }
    }

private:
    static constexpr size_t MaxBytes = 8 * 1024 * 1024;

    std::filesystem::path sibling(const std::wstring& suffix) const {
        return m_path.parent_path() / (m_path.stem().native() + suffix + m_path.extension().native());
    }

    const std::filesystem::path m_path;
    std::mutex m_mutex;
};
