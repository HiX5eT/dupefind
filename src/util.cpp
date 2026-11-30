#include "util.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

const char* const kAppVersion = "1.0.2";

std::string human_size(std::uint64_t bytes) {
    static const char* const kUnits[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }

    char buffer[64];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, kUnits[unit]);
    }
    return buffer;
}

std::string thousands(std::uint64_t value) {
    std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    int counter = 0;
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
        if (counter > 0 && counter % 3 == 0) {
            out.push_back(',');
        }
        out.push_back(*it);
        ++counter;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string lower_ascii(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

bool parse_size(const std::string& text, std::uint64_t& out) {
    const std::string cleaned = trim(text);
    if (cleaned.empty()) {
        return false;
    }

    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(cleaned.c_str(), &end);
    if (end == cleaned.c_str() || errno == ERANGE || value < 0.0) {
        return false;
    }

    while (end != nullptr && *end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0) {
        ++end;
    }

    std::string suffix;
    while (end != nullptr && *end != '\0' && std::isalpha(static_cast<unsigned char>(*end)) != 0) {
        suffix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*end))));
        ++end;
    }
    while (end != nullptr && *end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0) {
        ++end;
    }
    if (end != nullptr && *end != '\0') {
        return false;
    }

    std::uint64_t multiplier = 1;
    if (suffix.empty() || suffix == "b") {
        multiplier = 1;
    } else if (suffix == "k" || suffix == "kb" || suffix == "kib") {
        multiplier = 1024ull;
    } else if (suffix == "m" || suffix == "mb" || suffix == "mib") {
        multiplier = 1024ull * 1024ull;
    } else if (suffix == "g" || suffix == "gb" || suffix == "gib") {
        multiplier = 1024ull * 1024ull * 1024ull;
    } else if (suffix == "t" || suffix == "tb" || suffix == "tib") {
        multiplier = 1024ull * 1024ull * 1024ull * 1024ull;
    } else {
        return false;
    }

    out = static_cast<std::uint64_t>(value * static_cast<double>(multiplier));
    return true;
}

bool parse_uint(const std::string& text, std::uint64_t& out) {
    const std::string cleaned = trim(text);
    if (cleaned.empty() || cleaned.front() == '-') {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(cleaned.c_str(), &end, 10);
    if (end == cleaned.c_str() || errno == ERANGE || *end != '\0') {
        return false;
    }
    out = static_cast<std::uint64_t>(value);
    return true;
}

std::string json_escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char ch : text) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

bool wildcard_match(const std::string& pattern, const std::string& text) {
    const char* p = pattern.c_str();
    const char* t = text.c_str();
    const char* star = nullptr;
    const char* retry = nullptr;

    while (*t != '\0') {
        if (*p == '?' ||
            (*p != '\0' && std::tolower(static_cast<unsigned char>(*p)) ==
                               std::tolower(static_cast<unsigned char>(*t)))) {
            ++p;
            ++t;
        } else if (*p == '*') {
            star = p++;
            retry = t;
        } else if (star != nullptr) {
            p = star + 1;
            t = ++retry;
        } else {
            return false;
        }
    }
    while (*p == '*') {
        ++p;
    }
    return *p == '\0';
}

#ifdef _WIN32

bool stdin_is_tty() {
    return _isatty(_fileno(stdin)) != 0;
}

bool stdout_is_tty() {
    return _isatty(_fileno(stdout)) != 0;
}

bool stderr_is_tty() {
    return _isatty(_fileno(stderr)) != 0;
}

bool launched_from_explorer() {
    DWORD processes[4] = {0, 0, 0, 0};
    const DWORD count = GetConsoleProcessList(processes, 4);
    return count == 1;
}

void init_console() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    const HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode) != 0) {
        SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
}

#else

bool stdin_is_tty() {
    return isatty(STDIN_FILENO) != 0;
}

bool stdout_is_tty() {
    return isatty(STDOUT_FILENO) != 0;
}

bool stderr_is_tty() {
    return isatty(STDERR_FILENO) != 0;
}

bool launched_from_explorer() {
    return false;
}

void init_console() {}

#endif
