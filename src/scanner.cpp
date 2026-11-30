#include "scanner.h"

#include "sha256.h"
#include "util.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace {

void add_error(ScanStats& stats, const std::string& message) {
    ++stats.errors;
    if (stats.error_samples.size() < 5) {
        stats.error_samples.push_back(message);
    }
}

bool excluded(const ScanOptions& opt, const fs::path& path, const std::string& relative) {
    if (opt.exclude_globs.empty()) {
        return false;
    }
    const std::string name = path.filename().u8string();
    for (const std::string& glob : opt.exclude_globs) {
        if (wildcard_match(glob, name)) {
            return true;
        }
        if (!relative.empty() && wildcard_match(glob, relative)) {
            return true;
        }
    }
    return false;
}

// Cheap relative path: root is a prefix of every path produced by the walk.
std::string relative_to(const fs::path& path, const fs::path& root) {
    const std::string full = path.generic_u8string();
    const std::string base = root.generic_u8string();
    if (full.size() > base.size() && full.compare(0, base.size(), base) == 0) {
        std::string relative = full.substr(base.size());
        while (!relative.empty() && relative.front() == '/') {
            relative.erase(relative.begin());
        }
        return relative;
    }
    return full;
}

bool hash_file(const fs::path& path, std::uint64_t max_bytes, std::string& hex, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "cannot open";
        return false;
    }

    Sha256 sha;
    std::vector<char> buffer(1u << 20);
    std::uint64_t remaining = max_bytes;
    while (remaining > 0) {
        const std::size_t want =
            static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), remaining));
        input.read(buffer.data(), static_cast<std::streamsize>(want));
        const std::streamsize got = input.gcount();
        if (got <= 0) {
            break;
        }
        sha.update(buffer.data(), static_cast<std::size_t>(got));
        remaining -= static_cast<std::uint64_t>(got);
        if (static_cast<std::size_t>(got) < want) {
            break;
        }
    }

    if (input.bad()) {
        error = "read error";
        return false;
    }

    hex = sha.hex_digest();
    return true;
}

void accumulate_dir_sizes(const fs::path& file, const fs::path& root, std::uint64_t size,
                          std::unordered_map<fs::path::string_type, std::uint64_t>& dir_bytes) {
    for (fs::path current = file.parent_path();; current = current.parent_path()) {
        dir_bytes[current.native()] += size;
        if (current == root) {
            break;
        }
        const fs::path parent = current.parent_path();
        if (parent.empty() || parent == current) {
            break;
        }
    }
}

}  // namespace

ScanResult scan_tree(const fs::path& root, const ScanOptions& opt) {
    const auto started = std::chrono::steady_clock::now();
    ScanResult result;

    std::error_code ec;
    fs::path normalized = fs::weakly_canonical(root, ec);
    if (ec) {
        ec.clear();
        normalized = fs::absolute(root, ec);
    }
    if (ec) {
        normalized = root;
    }
    normalized = normalized.lexically_normal();

    if (!fs::is_directory(normalized, ec) || ec) {
        throw std::runtime_error("not a readable directory: " + normalized.u8string());
    }
    result.root = normalized;

    std::unordered_map<fs::path::string_type, std::uint64_t> dir_bytes;
    dir_bytes[normalized.native()] = 0;
    result.stats.dirs = 1;

    std::unordered_set<fs::path::string_type> visited;
    if (opt.follow_symlinks) {
        visited.insert(normalized.native());
    }

    std::vector<fs::path> stack;
    stack.push_back(normalized);

    std::size_t last_progress = 0;
    bool progress_drawn = false;

    while (!stack.empty()) {
        fs::path dir = std::move(stack.back());
        stack.pop_back();

        if (opt.follow_symlinks) {
            std::error_code canon_ec;
            const fs::path canonical = fs::canonical(dir, canon_ec);
            if (!canon_ec && !visited.insert(canonical.native()).second) {
                ++result.stats.skipped;
                continue;
            }
        }

        std::error_code iter_ec;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, iter_ec);
        const fs::directory_iterator end;
        if (iter_ec) {
            add_error(result.stats, "cannot list " + dir.u8string() + ": " + iter_ec.message());
            continue;
        }

        bool keep_listing = true;
        while (it != end && keep_listing) {
            const fs::directory_entry& entry = *it;

            std::error_code entry_ec;
            const fs::file_status status = entry.symlink_status(entry_ec);
            if (entry_ec) {
                add_error(result.stats, entry.path().u8string() + ": " + entry_ec.message());
                it.increment(iter_ec);
                keep_listing = !iter_ec;
                continue;
            }

            const std::string relative = relative_to(entry.path(), normalized);
            if (excluded(opt, entry.path(), relative)) {
                ++result.stats.skipped;
                it.increment(iter_ec);
                keep_listing = !iter_ec;
                continue;
            }

            fs::file_status effective = status;
            if (fs::is_symlink(status)) {
                if (!opt.follow_symlinks) {
                    ++result.stats.skipped;
                    it.increment(iter_ec);
                    keep_listing = !iter_ec;
                    continue;
                }
                std::error_code target_ec;
                effective = fs::status(entry.path(), target_ec);
                if (target_ec) {
                    add_error(result.stats, entry.path().u8string() + ": " + target_ec.message());
                    it.increment(iter_ec);
                    keep_listing = !iter_ec;
                    continue;
                }
            }

            if (fs::is_directory(effective)) {
                ++result.stats.dirs;
                dir_bytes[entry.path().native()] = 0;
                stack.push_back(entry.path());
            } else if (fs::is_regular_file(effective)) {
                std::error_code size_ec;
                const std::uint64_t size = entry.file_size(size_ec);
                if (size_ec) {
                    add_error(result.stats, entry.path().u8string() + ": " + size_ec.message());
                } else {
                    std::error_code time_ec;
                    fs::file_time_type mtime = entry.last_write_time(time_ec);
                    if (time_ec) {
                        mtime = fs::file_time_type{};
                    }

                    result.files.push_back(FileEntry{entry.path(), size, mtime});
                    ++result.stats.files;
                    result.stats.total_bytes += size;
                    accumulate_dir_sizes(entry.path(), normalized, size, dir_bytes);

                    if (opt.progress && result.stats.files - last_progress >= 4096 && stderr_is_tty()) {
                        last_progress = result.stats.files;
                        std::cerr << "\r  scanning: " << thousands(result.stats.files) << " files, "
                                  << human_size(result.stats.total_bytes) << "      " << std::flush;
                        progress_drawn = true;
                    }
                }
            } else {
                ++result.stats.skipped;
            }

            it.increment(iter_ec);
            keep_listing = !iter_ec;
        }

        if (!keep_listing) {
            add_error(result.stats, "stopped listing " + dir.u8string() + ": " + iter_ec.message());
        }
    }

    if (progress_drawn) {
        std::cerr << "\r" << std::string(64, ' ') << "\r";
    }

    result.dir_sizes.reserve(dir_bytes.size());
    for (const auto& item : dir_bytes) {
        result.dir_sizes.emplace_back(fs::path(item.first), item.second);
    }
    std::sort(result.dir_sizes.begin(), result.dir_sizes.end(),
              [](const std::pair<fs::path, std::uint64_t>& a,
                 const std::pair<fs::path, std::uint64_t>& b) {
                  if (a.second != b.second) {
                      return a.second > b.second;
                  }
                  return a.first.u8string() < b.first.u8string();
              });

    const auto finished = std::chrono::steady_clock::now();
    result.stats.seconds = std::chrono::duration<double>(finished - started).count();
    return result;
}

std::vector<DupeGroup> find_duplicates(const ScanResult& scan, const DupeOptions& opt) {
    using Bucket = std::vector<const FileEntry*>;

    std::unordered_map<std::uint64_t, Bucket> by_size;
    for (const FileEntry& file : scan.files) {
        if (file.size < opt.min_size) {
            continue;
        }
        by_size[file.size].push_back(&file);
    }

    std::vector<Bucket> candidates;
    for (auto& item : by_size) {
        if (item.second.size() > 1) {
            candidates.push_back(std::move(item.second));
        }
    }

    std::size_t hashed = 0;
    bool progress_drawn = false;
    auto tick = [&]() {
        ++hashed;
        if (opt.progress && hashed % 64 == 0 && stderr_is_tty()) {
            std::cerr << "\r  hashing: " << thousands(hashed) << " files      " << std::flush;
            progress_drawn = true;
        }
    };

    std::vector<DupeGroup> groups;
    std::string error;

    for (Bucket& candidate : candidates) {
        std::vector<Bucket> splits;

        if (candidate.front()->size > opt.partial_bytes) {
            std::unordered_map<std::string, Bucket> by_partial;
            for (const FileEntry* file : candidate) {
                std::string hex;
                if (hash_file(file->path, opt.partial_bytes, hex, error)) {
                    by_partial[hex].push_back(file);
                }
                tick();
            }
            for (auto& item : by_partial) {
                if (item.second.size() > 1) {
                    splits.push_back(std::move(item.second));
                }
            }
        } else {
            splits.push_back(std::move(candidate));
        }

        for (Bucket& split : splits) {
            std::unordered_map<std::string, Bucket> by_hash;
            for (const FileEntry* file : split) {
                std::string hex;
                if (hash_file(file->path, UINT64_MAX, hex, error)) {
                    by_hash[hex].push_back(file);
                }
                tick();
            }

            for (auto& item : by_hash) {
                if (item.second.size() < 2) {
                    continue;
                }
                DupeGroup group;
                group.hash = item.first;
                group.size = item.second.front()->size;
                group.files = std::move(item.second);
                std::sort(group.files.begin(), group.files.end(),
                          [](const FileEntry* a, const FileEntry* b) {
                              return a->path.u8string() < b->path.u8string();
                          });
                groups.push_back(std::move(group));
            }
        }
    }

    if (progress_drawn) {
        std::cerr << "\r" << std::string(48, ' ') << "\r";
    }

    std::sort(groups.begin(), groups.end(), [](const DupeGroup& a, const DupeGroup& b) {
        const std::uint64_t wasted_a = a.size * static_cast<std::uint64_t>(a.files.size() - 1);
        const std::uint64_t wasted_b = b.size * static_cast<std::uint64_t>(b.files.size() - 1);
        if (wasted_a != wasted_b) {
            return wasted_a > wasted_b;
        }
        if (a.files.empty() || b.files.empty()) {
            return false;
        }
        return a.files.front()->path.u8string() < b.files.front()->path.u8string();
    });

    return groups;
}
