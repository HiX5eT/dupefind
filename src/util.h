#pragma once

#include <cstdint>
#include <string>

extern const char* const kAppVersion;

// "1536" -> "1.50 KB", "0" -> "0 B".
std::string human_size(std::uint64_t bytes);

// "1234567" -> "1,234,567".
std::string thousands(std::uint64_t value);

// Parses sizes such as "4096", "64k", "1.5 MB", "2g". Binary units (1 KB = 1024 B).
bool parse_size(const std::string& text, std::uint64_t& out);

bool parse_uint(const std::string& text, std::uint64_t& out);

std::string json_escape(const std::string& text);

// Case-insensitive glob supporting '*' and '?'.
bool wildcard_match(const std::string& pattern, const std::string& text);

std::string trim(const std::string& text);
std::string lower_ascii(std::string text);

bool stdin_is_tty();
bool stdout_is_tty();
bool stderr_is_tty();

// True when this process is the only client of its console, which is what
// happens when Explorer starts it (double-click or drag & drop). Used to keep
// the window open and to offer an interactive prompt.
bool launched_from_explorer();

// Switches the Windows console to UTF-8 and enables ANSI escape sequences.
void init_console();
