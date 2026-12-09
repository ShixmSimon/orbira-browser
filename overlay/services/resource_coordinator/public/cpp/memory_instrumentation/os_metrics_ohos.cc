// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "services/resource_coordinator/public/cpp/memory_instrumentation/os_metrics.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/numerics/safe_conversions.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

namespace memory_instrumentation {
namespace {

using mojom::VmRegion;
using mojom::VmRegionPtr;

base::FilePath GetProcPidDir(base::ProcessHandle handle) {
  return base::FilePath("/proc").Append(
      handle == base::kNullProcessHandle ? "self"
                                         : base::NumberToString(handle));
}

bool ParseKbValue(std::string_view rest, uint64_t* value_kb) {
  const std::string_view trimmed =
      base::TrimWhitespaceASCII(rest, base::TRIM_ALL);
  const size_t space = trimmed.find_first_of(" \t");
  const std::string_view number =
      space == std::string_view::npos ? trimmed : trimmed.substr(0, space);
  return !number.empty() && base::StringToUint64(number, value_kb);
}

uint32_t ReadPeakRssKb(base::ProcessHandle handle) {
  std::string data;
  if (!base::ReadFileToStringNonBlocking(
          GetProcPidDir(handle).Append("status"), &data)) {
    return 0;
  }
  for (std::string_view line : base::SplitStringPiece(
           data, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("VmHWM:")) {
      uint64_t kb = 0;
      if (ParseKbValue(line.substr(6), &kb)) {
        return base::saturated_cast<uint32_t>(kb);
      }
    }
  }
  return 0;
}

void ReadSmapsRollup(base::ProcessHandle handle,
                     uint32_t* pss_kb,
                     uint32_t* swap_pss_kb) {
  *pss_kb = 0;
  *swap_pss_kb = 0;
  std::string data;
  if (!base::ReadFileToStringNonBlocking(
          GetProcPidDir(handle).Append("smaps_rollup"), &data)) {
    return;
  }
  for (std::string_view line : base::SplitStringPiece(
           data, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    uint64_t kb = 0;
    if (line.starts_with("Pss:") && ParseKbValue(line.substr(4), &kb)) {
      *pss_kb = base::saturated_cast<uint32_t>(kb);
    } else if (line.starts_with("SwapPss:") &&
               ParseKbValue(line.substr(8), &kb)) {
      *swap_pss_kb = base::saturated_cast<uint32_t>(kb);
    }
  }
}

uint32_t CountMappings(base::ProcessHandle handle) {
  std::string data;
  if (!base::ReadFileToStringNonBlocking(GetProcPidDir(handle).Append("maps"),
                                          &data)) {
    return 0;
  }
  uint32_t count = 0;
  for (char c : data) {
    if (c == '\n') {
      ++count;
    }
  }
  return count;
}

bool ParseHexUint64(std::string_view hex, uint64_t* out) {
  if (hex.empty()) {
    return false;
  }
  uint64_t val = 0;
  for (char c : hex) {
    val <<= 4;
    if (c >= '0' && c <= '9') {
      val |= static_cast<uint64_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      val |= static_cast<uint64_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      val |= static_cast<uint64_t>(c - 'A' + 10);
    } else {
      return false;
    }
  }
  *out = val;
  return true;
}

bool ParseSmapsHeaderLine(std::string_view line, VmRegion* region) {
  // Format: "<start>-<end> <perms> <offset> <dev> <inode> [pathname]"
  const size_t sp1 = line.find(' ');
  if (sp1 == std::string_view::npos) {
    return false;
  }
  const std::string_view range = line.substr(0, sp1);
  const size_t dash = range.find('-');
  if (dash == std::string_view::npos) {
    return false;
  }
  uint64_t start = 0;
  uint64_t end = 0;
  if (!ParseHexUint64(range.substr(0, dash), &start) ||
      !ParseHexUint64(range.substr(dash + 1), &end)) {
    return false;
  }
  region->start_address = start;
  region->size_in_bytes = end > start ? end - start : 0;

  std::string_view rest = base::TrimWhitespaceASCII(line.substr(sp1 + 1),
                                                    base::TRIM_LEADING);
  const size_t sp2 = rest.find(' ');
  if (sp2 == std::string_view::npos || sp2 < 4) {
    return false;
  }
  const std::string_view perms = rest.substr(0, sp2);
  region->protection_flags = 0;
  if (perms[0] == 'r') {
    region->protection_flags |= VmRegion::kProtectionFlagsRead;
  }
  if (perms[1] == 'w') {
    region->protection_flags |= VmRegion::kProtectionFlagsWrite;
  }
  if (perms[2] == 'x') {
    region->protection_flags |= VmRegion::kProtectionFlagsExec;
  }
  if (perms[3] == 's') {
    region->protection_flags |= VmRegion::kProtectionFlagsMayshare;
  }

  // Skip offset, dev, and inode fields to reach optional pathname.
  rest = base::TrimWhitespaceASCII(rest.substr(sp2 + 1), base::TRIM_LEADING);
  for (int field = 0; field < 3; ++field) {
    const size_t sp = rest.find(' ');
    if (sp == std::string_view::npos) {
      rest = {};
      break;
    }
    rest = base::TrimWhitespaceASCII(rest.substr(sp + 1), base::TRIM_LEADING);
  }
  region->mapped_file =
      std::string(base::TrimWhitespaceASCII(rest, base::TRIM_ALL));
  return end > start;
}

}  // namespace

bool OSMetrics::FillOSMemoryDump(base::ProcessHandle handle,
                                 const MemDumpFlagSet& flags,
                                 mojom::RawOSMemDump* dump) {
  auto info = GetMemoryInfo(handle);
  if (!info.has_value()) {
    return false;
  }

  dump->platform_private_footprint->rss_anon_bytes = info->rss_anon_bytes;
  dump->platform_private_footprint->vm_swap_bytes = info->vm_swap_bytes;
  dump->resident_set_kb =
      base::saturated_cast<uint32_t>(info->resident_set_bytes / 1024);
  dump->peak_resident_set_kb = ReadPeakRssKb(handle);
  dump->is_peak_rss_resettable = false;
  if (flags.Has(mojom::MemDumpFlags::MEM_DUMP_COUNT_MAPPINGS)) {
    dump->mappings_count = CountMappings(handle);
  }
  if (flags.Has(mojom::MemDumpFlags::MEM_DUMP_PSS)) {
    ReadSmapsRollup(handle, &dump->pss_kb, &dump->swap_pss_kb);
  }
  return true;
}

std::vector<mojom::VmRegionPtr> OSMetrics::GetProcessMemoryMaps(
    base::ProcessHandle handle) {
  std::string data;
  if (!base::ReadFileToStringNonBlocking(
          GetProcPidDir(handle).Append("smaps"), &data)) {
    return {};
  }
  std::vector<VmRegionPtr> maps;
  VmRegionPtr current;
  bool valid_region = false;
  for (std::string_view line : base::SplitStringPiece(
           data, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (!line.empty() &&
        ((line[0] >= '0' && line[0] <= '9') ||
         (line[0] >= 'a' && line[0] <= 'f'))) {
      if (valid_region && current) {
        maps.push_back(std::move(current));
      }
      current = VmRegion::New();
      valid_region = ParseSmapsHeaderLine(line, current.get());
    } else if (valid_region && current) {
      uint64_t kb = 0;
      if (line.starts_with("Pss:") && ParseKbValue(line.substr(4), &kb)) {
        current->byte_stats_proportional_resident = kb * 1024;
      } else if (line.starts_with("Private_Dirty:") &&
                 ParseKbValue(line.substr(14), &kb)) {
        current->byte_stats_private_dirty_resident = kb * 1024;
      } else if (line.starts_with("Private_Clean:") &&
                 ParseKbValue(line.substr(14), &kb)) {
        current->byte_stats_private_clean_resident = kb * 1024;
      } else if (line.starts_with("Shared_Dirty:") &&
                 ParseKbValue(line.substr(13), &kb)) {
        current->byte_stats_shared_dirty_resident = kb * 1024;
      } else if (line.starts_with("Shared_Clean:") &&
                 ParseKbValue(line.substr(13), &kb)) {
        current->byte_stats_shared_clean_resident = kb * 1024;
      } else if (line.starts_with("Swap:") &&
                 ParseKbValue(line.substr(5), &kb)) {
        current->byte_stats_swapped = kb * 1024;
      } else if (line.starts_with("Locked:") &&
                 ParseKbValue(line.substr(7), &kb)) {
        current->byte_locked = kb * 1024;
      }
    }
  }
  if (valid_region && current) {
    maps.push_back(std::move(current));
  }
  return maps;
}

}  // namespace memory_instrumentation
