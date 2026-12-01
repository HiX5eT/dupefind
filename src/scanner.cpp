#include "scanner.h"

#include "sha256.h"
#include "util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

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

// Reads files with the Win32 API and asks the cache manager for sequential
// access. Each worker owns one reader and one buffer, so a scan does not
// allocate (or zero) a megabyte per file.
class FileReader {
public:
    FileReader() = default;
    ~FileReader() { close(); }
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    static constexpr std::size_t kReadError = static_cast<std::size_t>(-1);

    bool open(const fs::path& path) {
        close();
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
        return handle_ != INVALID_HANDLE_VALUE;
#else
        stream_.open(path, std::ios::binary);
        return stream_.is_open();
#endif
    }

    // Bytes read, 0 at end of file, or kReadError.
    std::size_t read(char* data, std::size_t want) {
#ifdef _WIN32
        DWORD got = 0;
        if (ReadFile(handle_, data, static_cast<DWORD>(want), &got, nullptr) == 0) {
            return kReadError;
        }
        return static_cast<std::size_t>(got);
#else
        stream_.read(data, static_cast<std::streamsize>(want));
        const std::streamsize got = stream_.gcount();
        if (stream_.bad()) {
            return kReadError;
        }
        return static_cast<std::size_t>(got);
#endif
    }

    void close() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#else
        if (stream_.is_open()) {
            stream_.close();
        }
#endif
    }

private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    std::ifstream stream_;
#endif
};

// One hashing worker: a reusable 1 MiB read buffer and the SHA-256 state is
// created per file (that part is cheap), so nothing is allocated per file.
struct HashWorker {
    std::vector<char> buffer;
    FileReader reader;

    explicit HashWorker(std::size_t buffer_size = 1u << 20) : buffer(buffer_size) {}

    bool hash(const fs::path& path, std::uint64_t max_bytes, std::string& hex) {
        if (!reader.open(path)) {
            return false;
        }

        Sha256 sha;
        std::uint64_t remaining = max_bytes;
        while (remaining > 0) {
            const std::size_t want =
                static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), remaining));
            const std::size_t got = reader.read(buffer.data(), want);
            if (got == FileReader::kReadError) {
                return false;
            }
            if (got == 0) {
                break;
            }
            sha.update(buffer.data(), got);
            remaining -= static_cast<std::uint64_t>(got);
            if (got < want) {
                break;
            }
        }

        hex = sha.hex_digest();
        return true;
    }
};

// Runs `body(worker, index, worker_index)` for 0..count-1 on several threads.
// Every thread gets its own worker instance, so file handles and buffers are
// never shared. Work is claimed from a single atomic counter, which balances
// large and small files reasonably well.
template <typename Worker, typename Body>
void parallel_for(std::size_t count, unsigned threads, Body&& body) {
    if (count == 0) {
        return;
    }
    const unsigned workers =
        static_cast<unsigned>(std::min<std::uint64_t>(count, std::max(1u, threads)));

    std::atomic<std::size_t> next{0};
    auto run = [&](unsigned worker_index) {
        Worker worker;
        for (;;) {
            const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
            if (index >= count) {
                return;
            }
            body(worker, index, worker_index);
        }
    };

    if (workers == 1) {
        run(0);
        return;
    }

    std::vector<std::thread> pool;
    pool.reserve(workers - 1);
    for (unsigned i = 1; i < workers; ++i) {
        pool.emplace_back(run, i);
    }
    run(0);
    for (std::thread& thread : pool) {
        thread.join();
    }
}

unsigned resolve_threads(unsigned requested) {
    if (requested > 0) {
        return requested;
    }
    unsigned hardware = std::thread::hardware_concurrency();
    if (hardware == 0) {
        hardware = 4;
    }
    // Hashing is CPU bound. Beyond a handful of cores the disk, the memory bus
    // and the antivirus filter driver become the bottleneck, so cap the default
    // instead of spawning one thread per logical core on huge machines.
    return std::min(hardware, 16u);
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

    // Bytes per directory. Files add to the directory that contains them and a
    // single post-order pass afterwards rolls the totals up to the parents, so
    // the walk costs O(files + dirs) instead of O(files * depth).
    std::unordered_map<fs::path, std::uint64_t> dir_bytes;
    dir_bytes[normalized] = 0;
    result.stats.dirs = 1;

    std::unordered_set<fs::path> visited;
    if (opt.follow_symlinks) {
        visited.insert(normalized);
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
            if (!canon_ec && !visited.insert(canonical).second) {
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

            if (!opt.exclude_globs.empty()) {
                const std::string relative = relative_to(entry.path(), normalized);
                if (excluded(opt, entry.path(), relative)) {
                    ++result.stats.skipped;
                    it.increment(iter_ec);
                    keep_listing = !iter_ec;
                    continue;
                }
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
                dir_bytes[entry.path()] = 0;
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
                    dir_bytes[dir] += size;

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

    // Children are always longer than their parent, so length-descending order
    // visits every directory before the directory that contains it.
    std::vector<std::pair<fs::path, std::uint64_t>> dir_totals(dir_bytes.begin(),
                                                               dir_bytes.end());
    std::sort(dir_totals.begin(), dir_totals.end(),
              [](const std::pair<fs::path, std::uint64_t>& a,
                 const std::pair<fs::path, std::uint64_t>& b) {
                  return a.first.native().size() > b.first.native().size();
              });
    for (const auto& item : dir_totals) {
        if (item.first == normalized) {
            continue;
        }
        const auto parent = dir_bytes.find(item.first.parent_path());
        if (parent != dir_bytes.end()) {
            parent->second += dir_bytes[item.first];
        }
    }

    result.dir_sizes.assign(dir_bytes.begin(), dir_bytes.end());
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

    const unsigned threads = resolve_threads(opt.threads);
    const bool show_progress = opt.progress && stderr_is_tty();

    std::atomic<std::size_t> hashed{0};
    std::mutex progress_mutex;
    bool progress_drawn = false;

    auto tick = [&]() {
        const std::size_t done = hashed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (show_progress && done % 256 == 0) {
            std::lock_guard<std::mutex> lock(progress_mutex);
            std::cerr << "\r  hashing: " << thousands(done) << " files      " << std::flush;
            progress_drawn = true;
        }
    };

    // Stage 1: hash the first N bytes of every same-size candidate. Files whose
    // prefixes differ cannot be identical, so the expensive full read only
    // happens for real look-alikes.
    std::vector<const FileEntry*> partial_files;
    for (const Bucket& candidate : candidates) {
        if (candidate.front()->size > opt.partial_bytes) {
            partial_files.insert(partial_files.end(), candidate.begin(), candidate.end());
        }
    }

    std::vector<std::string> partial_hex(partial_files.size());
    parallel_for<HashWorker>(partial_files.size(), threads,
                             [&](HashWorker& worker, std::size_t index, unsigned) {
                                 std::string hex;
                                 if (worker.hash(partial_files[index]->path, opt.partial_bytes,
                                                 hex)) {
                                     partial_hex[index] = std::move(hex);
                                 }
                                 tick();
                             });

    std::vector<Bucket> splits;
    std::size_t cursor = 0;
    for (Bucket& candidate : candidates) {
        if (candidate.front()->size <= opt.partial_bytes) {
            splits.push_back(std::move(candidate));
            continue;
        }

        std::unordered_map<std::string, Bucket> by_partial;
        for (const FileEntry* file : candidate) {
            const std::string& hex = partial_hex[cursor++];
            if (!hex.empty()) {
                by_partial[hex].push_back(file);
            }
        }
        for (auto& item : by_partial) {
            if (item.second.size() > 1) {
                splits.push_back(std::move(item.second));
            }
        }
    }

    // Stage 2: full SHA-256 over everything that survived the prefix filter.
    struct FullJob {
        std::size_t split;
        const FileEntry* file;
    };

    std::vector<FullJob> jobs;
    for (std::size_t split = 0; split < splits.size(); ++split) {
        for (const FileEntry* file : splits[split]) {
            jobs.push_back(FullJob{split, file});
        }
    }

    std::vector<std::string> full_hex(jobs.size());
    parallel_for<HashWorker>(jobs.size(), threads,
                             [&](HashWorker& worker, std::size_t index, unsigned) {
                                 std::string hex;
                                 if (worker.hash(jobs[index].file->path, UINT64_MAX, hex)) {
                                     full_hex[index] = std::move(hex);
                                 }
                                 tick();
                             });

    std::vector<std::unordered_map<std::string, Bucket>> by_hash(splits.size());
    for (std::size_t index = 0; index < jobs.size(); ++index) {
        if (full_hex[index].empty()) {
            continue;
        }
        by_hash[jobs[index].split][full_hex[index]].push_back(jobs[index].file);
    }

    std::vector<DupeGroup> groups;
    for (auto& bucket : by_hash) {
        for (auto& item : bucket) {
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
