#include "report.h"

#include "util.h"

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace {

bool g_color = false;

std::string paint(const char* code, const std::string& text) {
    if (!g_color) {
        return text;
    }
    return std::string("\x1b[") + code + "m" + text + "\x1b[0m";
}

std::string heading(const std::string& text) {
    return paint("1;36", text);
}

std::string dim(const std::string& text) {
    return paint("2", text);
}

std::string good(const std::string& text) {
    return paint("32", text);
}

std::string caution(const std::string& text) {
    return paint("33", text);
}

std::string format_seconds(double seconds) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f s", seconds);
    return buffer;
}

std::string relative_display(const fs::path& path, const fs::path& root) {
    std::error_code ec;
    const fs::path relative = fs::relative(path, root, ec);
    if (ec || relative.empty()) {
        return path.u8string();
    }
    const std::string text = relative.generic_u8string();
    if (text.rfind("..", 0) == 0) {
        return path.u8string();
    }
    return text;
}

std::vector<const FileEntry*> largest_files(const ScanResult& scan, std::size_t limit) {
    std::vector<const FileEntry*> files;
    files.reserve(scan.files.size());
    for (const FileEntry& file : scan.files) {
        files.push_back(&file);
    }
    std::sort(files.begin(), files.end(), [](const FileEntry* a, const FileEntry* b) {
        if (a->size != b->size) {
            return a->size > b->size;
        }
        return a->path.u8string() < b->path.u8string();
    });
    if (files.size() > limit) {
        files.resize(limit);
    }
    return files;
}

struct ExtStat {
    std::uint64_t bytes = 0;
    std::uint64_t files = 0;
};

std::vector<std::pair<std::string, ExtStat>> extension_stats(const ScanResult& scan,
                                                             std::size_t limit) {
    std::unordered_map<std::string, ExtStat> map;
    for (const FileEntry& file : scan.files) {
        std::string ext = lower_ascii(file.path.extension().u8string());
        if (ext.empty()) {
            ext = "(none)";
        }
        ExtStat& stat = map[ext];
        stat.bytes += file.size;
        stat.files += 1;
    }

    std::vector<std::pair<std::string, ExtStat>> out(map.begin(), map.end());
    std::sort(out.begin(), out.end(),
              [](const std::pair<std::string, ExtStat>& a,
                 const std::pair<std::string, ExtStat>& b) {
                  if (a.second.bytes != b.second.bytes) {
                      return a.second.bytes > b.second.bytes;
                  }
                  return a.first < b.first;
              });
    if (out.size() > limit) {
        out.resize(limit);
    }
    return out;
}

void write_group_json(std::ostringstream& out, const DupeGroup& group) {
    out << "{\"hash\":\"" << group.hash << "\",\"size\":" << group.size
        << ",\"copies\":" << group.files.size()
        << ",\"reclaimable_bytes\":" << group.size * static_cast<std::uint64_t>(group.files.size() - 1)
        << ",\"files\":[";
    for (std::size_t i = 0; i < group.files.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        out << '"' << json_escape(group.files[i]->path.u8string()) << '"';
    }
    out << "]}";
}

void print_scan_json(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                     const ReportOptions& opt) {
    const std::vector<const FileEntry*> top_files = largest_files(scan, opt.top);
    const auto top_ext = extension_stats(scan, 8);

    std::ostringstream out;
    out << "{\"version\":\"" << kAppVersion << "\",\"root\":\""
        << json_escape(scan.root.u8string()) << "\",";
    out << "\"scanned\":{\"files\":" << scan.stats.files << ",\"dirs\":" << scan.stats.dirs
        << ",\"bytes\":" << scan.stats.total_bytes << ",\"errors\":" << scan.stats.errors
        << ",\"seconds\":" << std::fixed << std::setprecision(3) << scan.stats.seconds << "},";
    out << "\"duplicates\":{\"groups\":" << groups.size()
        << ",\"extra_copies\":" << extra_copies(groups)
        << ",\"reclaimable_bytes\":" << reclaimable_bytes(groups)
        << ",\"min_size\":" << opt.min_dup_size << ",\"detail\":[";
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        write_group_json(out, groups[i]);
    }
    out << "]},";

    out << "\"largest_files\":[";
    for (std::size_t i = 0; i < top_files.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        out << "{\"path\":\"" << json_escape(top_files[i]->path.u8string())
            << "\",\"bytes\":" << top_files[i]->size << "}";
    }
    out << "],";

    out << "\"largest_dirs\":[";
    bool first_dir = true;
    std::size_t dir_count = 0;
    for (const auto& item : scan.dir_sizes) {
        if (item.first == scan.root || dir_count >= opt.top) {
            continue;
        }
        if (!first_dir) {
            out << ',';
        }
        first_dir = false;
        ++dir_count;
        out << "{\"path\":\"" << json_escape(item.first.u8string())
            << "\",\"bytes\":" << item.second << "}";
    }
    out << "],";

    out << "\"extensions\":[";
    for (std::size_t i = 0; i < top_ext.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        out << "{\"ext\":\"" << json_escape(top_ext[i].first) << "\",\"bytes\":"
            << top_ext[i].second.bytes << ",\"files\":" << top_ext[i].second.files << "}";
    }
    out << "],";

    out << "\"errors\":[";
    for (std::size_t i = 0; i < scan.stats.error_samples.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        out << '"' << json_escape(scan.stats.error_samples[i]) << '"';
    }
    out << "]}";

    std::cout << out.str() << "\n";
}

void print_scan_text(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                     const ReportOptions& opt) {
    std::cout << heading(std::string("dupefind ") + kAppVersion) << "  "
              << dim("duplicate & disk space finder") << "\n\n";

    auto row = [](const std::string& label, const std::string& value) {
        std::cout << "  " << std::left << std::setw(15) << label << value << "\n";
    };

    row("Root", scan.root.u8string());
    row("Files", thousands(scan.stats.files));
    row("Folders", thousands(scan.stats.dirs));
    row("Total size", human_size(scan.stats.total_bytes));
    row("Elapsed", format_seconds(scan.stats.seconds));
    if (scan.stats.errors > 0) {
        row("Unreadable", thousands(scan.stats.errors) + " paths");
    }

    const std::uint64_t reclaim = reclaimable_bytes(groups);
    std::cout << "\n"
              << heading("Duplicates")
              << dim("  (files >= " + human_size(opt.min_dup_size) + ")") << "\n";
    row("Groups", thousands(groups.size()));
    row("Extra copies", thousands(extra_copies(groups)));
    row("Reclaimable", reclaim > 0 ? good(human_size(reclaim)) : dim(human_size(reclaim)));

    const std::vector<const FileEntry*> top_files = largest_files(scan, opt.top);
    std::cout << "\n" << heading("Largest files") << "\n";
    if (top_files.empty()) {
        std::cout << "  " << dim("(none)") << "\n";
    }
    for (std::size_t i = 0; i < top_files.size(); ++i) {
        std::cout << "  " << std::right << std::setw(3) << (i + 1) << "  " << std::setw(10)
                  << human_size(top_files[i]->size) << "  "
                  << relative_display(top_files[i]->path, scan.root) << "\n";
    }

    std::cout << "\n" << heading("Largest folders") << "\n";
    std::size_t shown = 0;
    for (const auto& item : scan.dir_sizes) {
        if (item.first == scan.root) {
            continue;
        }
        if (shown >= opt.top) {
            break;
        }
        ++shown;
        std::cout << "  " << std::right << std::setw(3) << shown << "  " << std::setw(10)
                  << human_size(item.second) << "  " << relative_display(item.first, scan.root)
                  << "\n";
    }
    if (shown == 0) {
        std::cout << "  " << dim("(no subfolders)") << "\n";
    }

    std::cout << "\n" << heading("By file type") << "\n";
    for (const auto& item : extension_stats(scan, 8)) {
        std::cout << "  " << std::left << std::setw(12) << item.first << std::right
                  << std::setw(10) << human_size(item.second.bytes) << "   "
                  << thousands(item.second.files) << " files\n";
    }

    if (!scan.stats.error_samples.empty()) {
        std::cout << "\n" << caution("Some paths could not be read:") << "\n";
        for (const std::string& sample : scan.stats.error_samples) {
            const std::string text =
                sample.size() > 160 ? sample.substr(0, 157) + "..." : sample;
            std::cout << "  " << text << "\n";
        }
    }

    std::cout << "\n";
    if (reclaim > 0) {
        std::cout << "Next: " << dim("dupefind dupes \"" + scan.root.u8string() + "\"")
                  << " to list groups, or "
                  << dim("dupefind clean \"" + scan.root.u8string() + "\"")
                  << " for a dry-run cleanup plan.\n";
    } else {
        std::cout << dim("No duplicate files found.") << "\n";
    }
}

void print_dupes_text(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                      const ReportOptions& opt) {
    std::cout << heading(std::string("dupefind ") + kAppVersion) << "  "
              << dim("duplicates under " + scan.root.u8string()) << "\n\n";

    if (groups.empty()) {
        std::cout << "No duplicate files found (min size " << human_size(opt.min_dup_size)
                  << ").\n";
        return;
    }

    std::cout << thousands(groups.size()) << " groups, " << thousands(extra_copies(groups))
              << " extra copies, " << good(human_size(reclaimable_bytes(groups)))
              << " reclaimable\n";

    constexpr std::size_t kMaxGroups = 200;
    constexpr std::size_t kMaxFilesPerGroup = 20;
    const std::size_t shown = std::min(groups.size(), kMaxGroups);

    for (std::size_t i = 0; i < shown; ++i) {
        const DupeGroup& group = groups[i];
        const std::uint64_t wasted =
            group.size * static_cast<std::uint64_t>(group.files.size() - 1);
        std::cout << "\n"
                  << heading(std::to_string(i + 1) + ")") << " " << human_size(group.size)
                  << " each x " << group.files.size() << " copies  "
                  << dim("(" + human_size(wasted) + " reclaimable)") << "\n";

        const std::size_t files_shown = std::min(group.files.size(), kMaxFilesPerGroup);
        for (std::size_t j = 0; j < files_shown; ++j) {
            std::cout << "   " << group.files[j]->path.u8string() << "\n";
        }
        if (group.files.size() > files_shown) {
            std::cout << "   "
                      << dim("... " + std::to_string(group.files.size() - files_shown) + " more")
                      << "\n";
        }
    }

    if (groups.size() > shown) {
        std::cout << "\n"
                  << dim("... " + std::to_string(groups.size() - shown) +
                         " more groups (use --json for the full list)")
                  << "\n";
    }
}

void print_dupes_json(const ScanResult& scan, const std::vector<DupeGroup>& groups) {
    std::ostringstream out;
    out << "{\"version\":\"" << kAppVersion << "\",\"root\":\""
        << json_escape(scan.root.u8string()) << "\",";
    out << "\"group_count\":" << groups.size() << ",\"extra_copies\":" << extra_copies(groups)
        << ",\"reclaimable_bytes\":" << reclaimable_bytes(groups) << ",\"groups\":[";
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (i > 0) {
            out << ',';
        }
        write_group_json(out, groups[i]);
    }
    out << "]}";
    std::cout << out.str() << "\n";
}

}  // namespace

std::uint64_t reclaimable_bytes(const std::vector<DupeGroup>& groups) {
    std::uint64_t total = 0;
    for (const DupeGroup& group : groups) {
        total += group.size * static_cast<std::uint64_t>(group.files.size() - 1);
    }
    return total;
}

std::size_t extra_copies(const std::vector<DupeGroup>& groups) {
    std::size_t total = 0;
    for (const DupeGroup& group : groups) {
        total += group.files.size() - 1;
    }
    return total;
}

void print_scan_report(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                       const ReportOptions& opt) {
    g_color = opt.color;
    if (opt.json) {
        print_scan_json(scan, groups, opt);
        return;
    }
    print_scan_text(scan, groups, opt);
}

void print_dupes_report(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                        const ReportOptions& opt) {
    g_color = opt.color;
    if (opt.json) {
        print_dupes_json(scan, groups);
        return;
    }
    print_dupes_text(scan, groups, opt);
}
