#include "report.h"
#include "scanner.h"
#include "sha256.h"
#include "util.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

struct Args {
    std::string command;
    fs::path root;
    bool has_root = false;
    std::uint64_t min_size = 4096;
    std::size_t top = 10;
    bool json = false;
    bool no_color = false;
    bool follow = false;
    bool apply = false;
    bool yes = false;
    std::string keep = "first";
    fs::path quarantine;
    bool has_quarantine = false;
    std::vector<std::string> excludes;
    unsigned threads = 0;
};

bool g_color = false;

std::string paint(const char* code, const std::string& text) {
    if (!g_color) {
        return text;
    }
    return std::string("\x1b[") + code + "m" + text + "\x1b[0m";
}

void usage(std::ostream& out) {
    out << "dupefind " << kAppVersion << " - find duplicate files and see what eats your disk\n"
        << "\n"
        << "Usage:\n"
        << "  dupefind scan  <folder> [options]    Analyse a folder (sizes, duplicates)\n"
        << "  dupefind dupes <folder> [options]    List duplicate groups only\n"
        << "  dupefind clean <folder> [options]    Delete or quarantine duplicates\n"
        << "  dupefind selftest                    Run built-in tests\n"
        << "  dupefind help                        Show this help\n"
        << "\n"
        << "Options:\n"
        << "  --min-size <size>    Ignore files smaller than size (4k, 10m, 1.5g; default 4k)\n"
        << "  --top <n>            Rows in the \"largest\" lists (default 10)\n"
        << "  --exclude <glob>     Skip matching files/folders (repeatable, e.g. \"*.tmp\")\n"
        << "  --threads <n>        Hashing workers (default: CPU cores, capped at 16)\n"
        << "  --follow             Follow directory symlinks/junctions (off by default)\n"
        << "  --json               Machine-readable output\n"
        << "  --no-color           Disable ANSI colors\n"
        << "  -h, --help           Show this help\n"
        << "\n"
        << "clean options:\n"
        << "  --apply              Actually delete/move files (default is a dry run)\n"
        << "  --keep <rule>        Keep first | oldest | newest copy (default: first)\n"
        << "  --quarantine <dir>   Move duplicates into <dir> instead of deleting them\n"
        << "  --yes, -y            Do not ask for confirmation\n"
        << "\n"
        << "Exit codes: 0 ok, 1 error, 2 bad usage, 3 self-test failure\n"
        << "\n"
        << "Tip: double-click dupefind.exe (or drag a folder onto it) to start\n"
        << "     interactively without typing a command.\n";
}

bool is_filesystem_root(const fs::path& path) {
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    if (ec) {
        return false;
    }
    absolute = absolute.lexically_normal();
    const fs::path parent = absolute.parent_path();
    return parent.empty() || parent == absolute;
}

const FileEntry* choose_keeper(const std::vector<const FileEntry*>& files,
                               const std::string& rule) {
    const FileEntry* best = files.front();
    for (const FileEntry* file : files) {
        if (rule == "oldest") {
            if (file->mtime < best->mtime) {
                best = file;
            }
        } else if (rule == "newest") {
            if (file->mtime > best->mtime) {
                best = file;
            }
        } else if (file->path.u8string() < best->path.u8string()) {
            best = file;
        }
    }
    return best;
}

bool parse_options(const std::vector<std::string>& args, std::size_t start, Args& out,
                   bool& help, std::string& error) {
    for (std::size_t i = start; i < args.size(); ++i) {
        const std::string& arg = args[i];

        auto take_value = [&](std::string& value) -> bool {
            if (i + 1 >= args.size()) {
                error = "missing value after " + arg;
                return false;
            }
            value = args[++i];
            return true;
        };

        if (arg == "--json") {
            out.json = true;
        } else if (arg == "--no-color") {
            out.no_color = true;
        } else if (arg == "--follow") {
            out.follow = true;
        } else if (arg == "--apply") {
            out.apply = true;
        } else if (arg == "--yes" || arg == "-y") {
            out.yes = true;
        } else if (arg == "--help" || arg == "-h") {
            help = true;
            return true;
        } else if (arg == "--min-size") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            if (!parse_size(value, out.min_size)) {
                error = "invalid size: " + value;
                return false;
            }
        } else if (arg == "--top") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            std::uint64_t number = 0;
            if (!parse_uint(value, number) || number == 0) {
                error = "invalid count: " + value;
                return false;
            }
            out.top = static_cast<std::size_t>(std::min<std::uint64_t>(number, 10000));
        } else if (arg == "--exclude") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            out.excludes.push_back(value);
        } else if (arg == "--threads") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            std::uint64_t number = 0;
            if (!parse_uint(value, number) || number == 0 || number > 256) {
                error = "invalid thread count: " + value;
                return false;
            }
            out.threads = static_cast<unsigned>(number);
        } else if (arg == "--keep") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            if (value != "first" && value != "oldest" && value != "newest") {
                error = "--keep must be one of: first, oldest, newest";
                return false;
            }
            out.keep = value;
        } else if (arg == "--quarantine") {
            std::string value;
            if (!take_value(value)) {
                return false;
            }
            out.quarantine = fs::u8path(value);
            out.has_quarantine = true;
        } else if (!arg.empty() && arg[0] == '-') {
            error = "unknown option: " + arg;
            return false;
        } else {
            if (out.has_root) {
                error = "unexpected argument: " + arg;
                return false;
            }
            out.root = fs::u8path(arg);
            out.has_root = true;
        }
    }
    return true;
}

int cmd_scan(const Args& args) {
    ScanOptions scan_opt;
    scan_opt.follow_symlinks = args.follow;
    scan_opt.exclude_globs = args.excludes;
    scan_opt.progress = !args.json && stderr_is_tty();

    const ScanResult scan = scan_tree(args.root, scan_opt);

    DupeOptions dupe_opt;
    dupe_opt.min_size = args.min_size;
    dupe_opt.progress = scan_opt.progress;
    dupe_opt.threads = args.threads;
    const std::vector<DupeGroup> groups = find_duplicates(scan, dupe_opt);

    ReportOptions report_opt;
    report_opt.json = args.json;
    report_opt.top = args.top;
    report_opt.color = !args.no_color && !args.json && stdout_is_tty();
    report_opt.min_dup_size = args.min_size;

    print_scan_report(scan, groups, report_opt);
    return 0;
}

int cmd_dupes(const Args& args) {
    ScanOptions scan_opt;
    scan_opt.follow_symlinks = args.follow;
    scan_opt.exclude_globs = args.excludes;
    scan_opt.progress = !args.json && stderr_is_tty();

    const ScanResult scan = scan_tree(args.root, scan_opt);

    DupeOptions dupe_opt;
    dupe_opt.min_size = args.min_size;
    dupe_opt.progress = scan_opt.progress;
    dupe_opt.threads = args.threads;
    const std::vector<DupeGroup> groups = find_duplicates(scan, dupe_opt);

    ReportOptions report_opt;
    report_opt.json = args.json;
    report_opt.top = args.top;
    report_opt.color = !args.no_color && !args.json && stdout_is_tty();
    report_opt.min_dup_size = args.min_size;

    print_dupes_report(scan, groups, report_opt);
    return 0;
}

struct CleanOutcome {
    const FileEntry* file = nullptr;
    bool ok = true;
    std::string error;
    fs::path target;
};

void print_clean_plan(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                      const Args& args) {
    std::cout << paint("1;36", "Clean plan") << "\n";

    auto row = [](const std::string& label, const std::string& value) {
        std::cout << "  " << std::left << std::setw(17) << label << value << "\n";
    };

    row("Root", scan.root.u8string());
    row("Keep rule", args.keep);
    row("Duplicate groups", thousands(groups.size()));
    row(args.has_quarantine ? "Files to move" : "Files to remove",
        thousands(extra_copies(groups)));
    row(args.has_quarantine ? "Size to move" : "Space to free",
        paint("32", human_size(reclaimable_bytes(groups))));
    if (args.has_quarantine) {
        row("Quarantine", args.quarantine.u8string());
    }

    constexpr std::size_t kMaxGroups = 40;
    constexpr std::size_t kMaxFiles = 400;
    std::size_t shown_groups = 0;
    std::size_t shown_files = 0;

    for (const DupeGroup& group : groups) {
        if (shown_groups >= kMaxGroups || shown_files >= kMaxFiles) {
            break;
        }
        const FileEntry* keep = choose_keeper(group.files, args.keep);
        const std::uint64_t wasted =
            group.size * static_cast<std::uint64_t>(group.files.size() - 1);
        ++shown_groups;

        std::cout << "\n  " << shown_groups << ") " << human_size(group.size) << " x "
                  << group.files.size() << ", " << human_size(wasted) << " reclaimable\n";
        std::cout << "     " << paint("32", "keep") << "    " << keep->path.u8string() << "\n";
        for (const FileEntry* file : group.files) {
            if (file == keep) {
                continue;
            }
            if (shown_files >= kMaxFiles) {
                break;
            }
            ++shown_files;
            std::cout << "     " << paint("33", "remove") << "  " << file->path.u8string()
                      << "\n";
        }
    }

    if (shown_groups < groups.size() || shown_files < extra_copies(groups)) {
        std::cout << "\n  " << paint("2", "... output truncated (use --json for the full plan)")
                  << "\n";
    }

    if (!args.apply) {
        std::cout << "\n"
                  << paint("2", "Dry run: nothing was changed.") << "\n"
                  << "Run again with " << paint("1", "--apply") << " to "
                  << (args.has_quarantine ? "move" : "delete") << " these files";
        if (!args.has_quarantine) {
            std::cout << ", or add " << paint("1", "--quarantine <dir>")
                      << " to move them instead";
        }
        std::cout << ".\n";
    }
}

fs::path unique_destination(const fs::path& desired) {
    std::error_code ec;
    if (!fs::exists(desired, ec)) {
        return desired;
    }

    const fs::path parent = desired.parent_path();
    const std::string stem = desired.stem().u8string();
    const std::string extension = desired.extension().u8string();
    for (int i = 2; i < 10000; ++i) {
        const fs::path candidate =
            parent / fs::u8path(stem + " (" + std::to_string(i) + ")" + extension);
        if (!fs::exists(candidate, ec)) {
            return candidate;
        }
    }
    return desired;
}

bool move_file(const fs::path& from, const fs::path& to, std::string& error) {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (!ec) {
        return true;
    }

    ec.clear();
    fs::copy_file(from, to, ec);
    if (ec) {
        error = ec.message();
        return false;
    }

    std::error_code remove_ec;
    fs::remove(from, remove_ec);
    if (remove_ec) {
        error = "copied but could not remove original: " + remove_ec.message();
        return false;
    }
    return true;
}

int cmd_clean(const Args& args) {
    if (is_filesystem_root(args.root)) {
        std::cerr << "error: refusing to clean a filesystem root (" << args.root.u8string()
                  << ")\n";
        return 1;
    }

    g_color = !args.json && !args.no_color && stdout_is_tty();

    ScanOptions scan_opt;
    scan_opt.follow_symlinks = args.follow;
    scan_opt.exclude_globs = args.excludes;
    scan_opt.progress = !args.json && stderr_is_tty();

    const ScanResult scan = scan_tree(args.root, scan_opt);

    DupeOptions dupe_opt;
    dupe_opt.min_size = args.min_size;
    dupe_opt.progress = scan_opt.progress;
    dupe_opt.threads = args.threads;
    const std::vector<DupeGroup> groups = find_duplicates(scan, dupe_opt);

    std::vector<CleanOutcome> outcomes;
    for (const DupeGroup& group : groups) {
        const FileEntry* keep = choose_keeper(group.files, args.keep);
        for (const FileEntry* file : group.files) {
            if (file != keep) {
                outcomes.push_back(CleanOutcome{file, true, {}, {}});
            }
        }
    }

    const std::uint64_t reclaim = reclaimable_bytes(groups);

    auto emit_json = [&](bool dry_run, std::size_t removed, std::size_t failed,
                         std::uint64_t freed) {
        std::uint64_t planned_bytes = 0;
        for (const CleanOutcome& outcome : outcomes) {
            planned_bytes += outcome.file->size;
        }

        std::ostringstream out;
        out << "{\"version\":\"" << kAppVersion << "\",\"root\":\""
            << json_escape(scan.root.u8string()) << "\",\"dry_run\":"
            << (dry_run ? "true" : "false") << ",\"keep_rule\":\"" << args.keep << "\"";
        if (args.has_quarantine) {
            out << ",\"quarantine\":\"" << json_escape(args.quarantine.u8string()) << "\"";
        }
        out << ",\"groups\":" << groups.size() << ",\"files\":" << outcomes.size()
            << ",\"bytes\":" << (dry_run ? planned_bytes : freed) << ",\"removed\":" << removed
            << ",\"failed\":" << failed << ",\"actions\":[";
        for (std::size_t i = 0; i < outcomes.size(); ++i) {
            if (i > 0) {
                out << ',';
            }
            const CleanOutcome& outcome = outcomes[i];
            out << "{\"action\":\"" << (args.has_quarantine ? "quarantine" : "remove")
                << "\",\"path\":\"" << json_escape(outcome.file->path.u8string())
                << "\",\"size\":" << outcome.file->size
                << ",\"ok\":" << (outcome.ok ? "true" : "false");
            if (!outcome.target.empty()) {
                out << ",\"target\":\"" << json_escape(outcome.target.u8string()) << "\"";
            }
            if (!outcome.error.empty()) {
                out << ",\"error\":\"" << json_escape(outcome.error) << "\"";
            }
            out << "}";
        }
        out << "]}";
        std::cout << out.str() << "\n";
    };

    if (outcomes.empty()) {
        if (args.json) {
            emit_json(true, 0, 0, 0);
        } else {
            std::cout << "No duplicates found (min size " << human_size(args.min_size)
                      << "). Nothing to clean.\n";
        }
        return 0;
    }

    if (args.json && args.apply && !args.yes) {
        std::cerr << "error: --json with --apply requires --yes\n";
        return 2;
    }

    if (!args.json) {
        print_clean_plan(scan, groups, args);
    }

    if (!args.apply) {
        if (args.json) {
            emit_json(true, 0, 0, 0);
        }
        return 0;
    }

    if (!args.yes) {
        if (!stdin_is_tty() || !stdout_is_tty()) {
            std::cerr
                << "error: refusing to modify files without --yes when no terminal is attached\n";
            return 1;
        }
        std::cout << "\n" << (args.has_quarantine ? "Move " : "Delete ") << outcomes.size()
                  << " files (" << human_size(reclaim) << ")? [y/N] " << std::flush;
        std::string answer;
        if (!std::getline(std::cin, answer)) {
            std::cout << "\nNo confirmation received; nothing changed.\n";
            return 1;
        }
        if (answer.empty() || (answer[0] != 'y' && answer[0] != 'Y')) {
            std::cout << "Aborted, nothing changed.\n";
            return 0;
        }
    }

    if (args.has_quarantine) {
        std::error_code ec;
        fs::create_directories(args.quarantine, ec);
        if (ec) {
            std::cerr << "error: cannot create quarantine folder: " << ec.message() << "\n";
            return 1;
        }
    }

    std::size_t removed = 0;
    std::size_t failed = 0;
    std::uint64_t freed = 0;

    for (CleanOutcome& outcome : outcomes) {
        const FileEntry* file = outcome.file;

        std::error_code size_ec;
        const std::uint64_t current = fs::file_size(file->path, size_ec);
        if (size_ec || current != file->size) {
            outcome.ok = false;
            outcome.error = size_ec ? size_ec.message() : "file changed since scan";
            ++failed;
            continue;
        }

        if (args.has_quarantine) {
            std::error_code relative_ec;
            fs::path relative = fs::relative(file->path, scan.root, relative_ec);
            if (relative_ec || relative.empty()) {
                relative = file->path.filename();
            }
            const fs::path target = unique_destination(args.quarantine / relative);
            outcome.target = target;

            std::error_code mkdir_ec;
            fs::create_directories(target.parent_path(), mkdir_ec);
            if (mkdir_ec) {
                outcome.ok = false;
                outcome.error = mkdir_ec.message();
                ++failed;
                continue;
            }

            std::string move_error;
            if (!move_file(file->path, target, move_error)) {
                outcome.ok = false;
                outcome.error = move_error;
                ++failed;
                continue;
            }
        } else {
            std::error_code remove_ec;
            fs::remove(file->path, remove_ec);
            if (remove_ec) {
                outcome.ok = false;
                outcome.error = remove_ec.message();
                ++failed;
                continue;
            }
        }

        ++removed;
        freed += file->size;
    }

    if (args.json) {
        emit_json(false, removed, failed, freed);
    } else {
        std::cout << "\n";
        if (args.has_quarantine) {
            std::cout << "Moved " << removed << " files (" << human_size(freed) << ") to "
                      << args.quarantine.u8string() << ".\n";
        } else {
            std::cout << "Deleted " << removed << " files, freed " << human_size(freed) << ".\n";
        }
        if (failed > 0) {
            std::cout << failed << " files could not be processed:\n";
            std::size_t printed = 0;
            for (const CleanOutcome& outcome : outcomes) {
                if (outcome.ok || printed >= 20) {
                    continue;
                }
                std::cout << "  " << outcome.file->path.u8string() << ": " << outcome.error
                          << "\n";
                ++printed;
            }
            if (failed > printed) {
                std::cout << "  ...\n";
            }
        }
    }

    return failed > 0 ? 1 : 0;
}

bool selftest_engine(std::string& error) {
    std::error_code ec;
    const fs::path dir =
        fs::temp_directory_path(ec) /
        fs::u8path("dupefind-selftest-" +
                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (ec) {
        error = "temp directory: " + ec.message();
        return false;
    }

    auto write_file = [](const fs::path& path, const std::string& data) {
        std::ofstream out(path, std::ios::binary);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        return static_cast<bool>(out);
    };

    fs::create_directories(dir / "sub", ec);
    if (ec) {
        error = "create fixture folders: " + ec.message();
        return false;
    }

    const std::string large(100 * 1024, 'L');
    bool wrote = true;
    wrote = wrote && write_file(dir / "a.txt", "hello");
    wrote = wrote && write_file(dir / "sub" / "b.txt", "hello");
    wrote = wrote && write_file(dir / "c.bin", large);
    wrote = wrote && write_file(dir / "sub" / "d.bin", large);
    wrote = wrote && write_file(dir / "e.bin", std::string(100 * 1024, 'X'));

    if (!wrote) {
        error = "could not write fixture files";
        fs::remove_all(dir, ec);
        return false;
    }

    ScanResult scan;
    try {
        scan = scan_tree(dir, ScanOptions{});
    } catch (const std::exception& ex) {
        error = ex.what();
        fs::remove_all(dir, ec);
        return false;
    }

    DupeOptions dupe_opt;
    dupe_opt.min_size = 1;
    const std::vector<DupeGroup> groups = find_duplicates(scan, dupe_opt);
    fs::remove_all(dir, ec);

    if (scan.stats.files != 5) {
        error = "expected 5 files, got " + std::to_string(scan.stats.files);
        return false;
    }
    if (groups.size() != 2) {
        error = "expected 2 duplicate groups, got " + std::to_string(groups.size());
        return false;
    }
    if (groups[0].size != 100 * 1024 || groups[0].files.size() != 2) {
        error = "large duplicate group mismatch";
        return false;
    }
    if (groups[1].size != 5 || groups[1].files.size() != 2) {
        error = "small duplicate group mismatch";
        return false;
    }
    if (reclaimable_bytes(groups) != 100 * 1024 + 5) {
        error = "reclaimable byte count mismatch";
        return false;
    }
    return true;
}

int cmd_selftest() {
    int failures = 0;
    auto check = [&](const std::string& name, bool ok) {
        std::cout << (ok ? "PASS  " : "FAIL  ") << name << "\n";
        if (!ok) {
            ++failures;
        }
    };

    auto sha = [](const std::string& data) {
        Sha256 hash;
        hash.update(data.data(), data.size());
        return hash.hex_digest();
    };

    check("sha256 empty string",
          sha("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check("sha256 'abc'",
          sha("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check("sha256 56-byte boundary",
          sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    check("sha256 1,000,000 x 'a'",
          sha(std::string(1000000, 'a')) ==
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    std::uint64_t value = 0;
    check("parse_size 4096", parse_size("4096", value) && value == 4096);
    check("parse_size 10m", parse_size("10m", value) && value == 10ull * 1024 * 1024);
    check("parse_size 1.5 KB", parse_size("1.5 KB", value) && value == 1536);
    check("parse_size 2 GiB", parse_size("2 GiB", value) && value == 2ull * 1024 * 1024 * 1024);
    check("parse_size rejects junk", !parse_size("10x", value));
    check("parse_size rejects negative", !parse_size("-1k", value));
    check("human_size 0", human_size(0) == "0 B");
    check("human_size 1536", human_size(1536) == "1.50 KB");
    check("thousands separators", thousands(1234567) == "1,234,567");
    check("wildcard *.tmp", wildcard_match("*.TMP", "cache.tmp"));
    check("wildcard subdir", wildcard_match("build/*", "build/out.bin"));
    check("json escape", json_escape("a\"b\\c\n") == "a\\\"b\\\\c\\n");

    std::string engine_error;
    const bool engine_ok = selftest_engine(engine_error);
    check("scan + duplicate engine", engine_ok);
    if (!engine_error.empty()) {
        std::cout << "      " << engine_error << "\n";
    }

    std::cout << "\n" << (failures == 0 ? "selftest passed" : "selftest FAILED") << "\n";
    return failures == 0 ? 0 : 3;
}

bool is_known_command(const std::string& command) {
    return command == "scan" || command == "dupes" || command == "clean";
}

// Used when the executable is started without arguments from Explorer.
int run_interactive() {
    std::cout << "dupefind " << kAppVersion << "\n"
              << "No command given. Paste a folder path and press Enter to scan it.\n"
              << "Leave it empty to quit.\n\n"
              << "Folder: " << std::flush;

    std::string line;
    if (!std::getline(std::cin, line)) {
        return 0;
    }
    line = trim(line);
    if (line.size() >= 2 && line.front() == '"' && line.back() == '"') {
        line = trim(line.substr(1, line.size() - 2));
    }
    if (line.empty()) {
        return 0;
    }

    Args options;
    options.command = "scan";
    options.root = fs::u8path(line);
    options.has_root = true;
    return cmd_scan(options);
}

int run(const std::vector<std::string>& args) {
    if (args.size() < 2) {
        if (launched_from_explorer()) {
            return run_interactive();
        }
        usage(std::cout);
        return 0;
    }

    std::string command = args[1];
    std::vector<std::string> effective = args;

    if (command == "help" || command == "--help" || command == "-h") {
        usage(std::cout);
        return 0;
    }
    if (command == "version" || command == "--version") {
        std::cout << "dupefind " << kAppVersion << "\n";
        return 0;
    }
    if (command == "selftest") {
        return cmd_selftest();
    }

    // Allow "dupefind.exe <folder>" and Windows drag & drop, which passes the
    // dropped folder as the first argument.
    if (!is_known_command(command)) {
        std::error_code ec;
        if (fs::is_directory(fs::u8path(command), ec) && !ec) {
            effective.insert(effective.begin() + 1, "scan");
            command = "scan";
        }
    }
    if (!is_known_command(command)) {
        std::cerr << "error: unknown command '" << command << "'\n\n";
        usage(std::cerr);
        return 2;
    }

    Args options;
    options.command = command;
    bool help = false;
    std::string error;
    if (!parse_options(effective, 2, options, help, error)) {
        std::cerr << "error: " << error << "\n\n";
        usage(std::cerr);
        return 2;
    }
    if (help) {
        usage(std::cout);
        return 0;
    }
    if (!options.has_root) {
        std::cerr << "error: missing <folder> argument\n\n";
        usage(std::cerr);
        return 2;
    }
    if (command != "clean" &&
        (options.apply || options.yes || options.has_quarantine || options.keep != "first")) {
        std::cerr << "error: --apply, --yes, --keep and --quarantine only apply to 'clean'\n";
        return 2;
    }

    try {
        if (command == "scan") {
            return cmd_scan(options);
        }
        if (command == "dupes") {
            return cmd_dupes(options);
        }
        return cmd_clean(options);
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << "\n";
        return 1;
    }
}

#ifdef _WIN32

std::string narrow(const wchar_t* text) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length, nullptr, nullptr);
    out.resize(static_cast<std::size_t>(length - 1));
    return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    init_console();
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args.push_back(narrow(argv[i]));
    }

    const bool pause = launched_from_explorer();
    int code = 0;
    try {
        code = run(args);
    } catch (const std::exception& ex) {
        std::cerr << "error: " << ex.what() << "\n";
        code = 1;
    }

    if (pause) {
        std::cout << "\nPress Enter to close..." << std::flush;
        std::string line;
        std::getline(std::cin, line);
    }
    return code;
}

#else

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv, argv + argc);
    return run(args);
}

#endif
