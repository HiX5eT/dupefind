#pragma once

#include "scanner.h"

#include <cstdint>
#include <vector>

struct ReportOptions {
    bool json = false;
    std::size_t top = 10;
    bool color = false;
    std::uint64_t min_dup_size = 4096;
};

std::uint64_t reclaimable_bytes(const std::vector<DupeGroup>& groups);
std::size_t extra_copies(const std::vector<DupeGroup>& groups);

void print_scan_report(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                       const ReportOptions& opt);
void print_dupes_report(const ScanResult& scan, const std::vector<DupeGroup>& groups,
                        const ReportOptions& opt);
