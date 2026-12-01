#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct FileEntry {
    fs::path path;
    std::uint64_t size = 0;
    fs::file_time_type mtime{};
};

struct ScanStats {
    std::uint64_t total_bytes = 0;
    std::size_t files = 0;
    std::size_t dirs = 0;
    std::size_t skipped = 0;
    std::size_t errors = 0;
    double seconds = 0.0;
    std::vector<std::string> error_samples;
};

struct ScanResult {
    fs::path root;
    std::vector<FileEntry> files;
    // Recursive size of every directory that was visited, sorted by size.
    std::vector<std::pair<fs::path, std::uint64_t>> dir_sizes;
    ScanStats stats;
};

struct ScanOptions {
    bool follow_symlinks = false;
    std::vector<std::string> exclude_globs;
    bool progress = false;
};

// Walks the tree without following symlinks by default. Throws
// std::runtime_error when `root` is not a readable directory.
ScanResult scan_tree(const fs::path& root, const ScanOptions& opt);

struct DupeGroup {
    std::string hash;
    std::uint64_t size = 0;
    std::vector<const FileEntry*> files;  // sorted by path
};

struct DupeOptions {
    std::uint64_t min_size = 4096;
    // Files larger than this are pre-filtered on their first N bytes.
    std::uint64_t partial_bytes = 64 * 1024;
    bool progress = false;
    // Hashing workers. 0 means "pick automatically from the CPU count".
    unsigned threads = 0;
};

// Groups files with identical content. Candidates are narrowed by size, then a
// partial hash, then a full SHA-256. Results are sorted by reclaimable space.
std::vector<DupeGroup> find_duplicates(const ScanResult& scan, const DupeOptions& opt);
