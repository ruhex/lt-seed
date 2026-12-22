#include "telemetry.hpp"

#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

namespace ltseed {

namespace {

#ifdef __linux__
bool is_whole_block_device(const std::string& name) {
  if (name.rfind("loop", 0) == 0 || name.rfind("ram", 0) == 0 ||
      name.rfind("dm-", 0) == 0 || name.rfind("sr", 0) == 0) {
    return false;
  }
  // nvme0n1 is whole disk; nvme0n1p1 is a partition
  if (name.rfind("nvme", 0) == 0 || name.rfind("mmcblk", 0) == 0) {
    const auto p = name.find('p', 4);
    return p == std::string::npos;
  }
  // sda/vda/xvda are whole disks; sda1/vda1 are partitions
  if (!name.empty() && std::isdigit(static_cast<unsigned char>(name.back()))) {
    return false;
  }
  return true;
}

void read_linux_meminfo(SystemTelemetry& out) {
  std::ifstream f("/proc/meminfo");
  if (!f) return;

  std::uint64_t total_kb = 0;
  std::uint64_t avail_kb = 0;
  std::uint64_t free_kb = 0;
  std::uint64_t buffers_kb = 0;
  std::uint64_t cached_kb = 0;
  std::uint64_t sreclaim_kb = 0;

  std::string line;
  while (std::getline(f, line)) {
    std::istringstream iss(line);
    std::string key;
    std::uint64_t val = 0;
    if (!(iss >> key >> val)) continue;
    if (key == "MemTotal:") total_kb = val;
    else if (key == "MemAvailable:") avail_kb = val;
    else if (key == "MemFree:") free_kb = val;
    else if (key == "Buffers:") buffers_kb = val;
    else if (key == "Cached:") cached_kb = val;
    else if (key == "SReclaimable:") sreclaim_kb = val;
  }

  out.ram_total_bytes = total_kb * 1024ULL;
  out.page_cache_bytes = (buffers_kb + cached_kb + sreclaim_kb) * 1024ULL;
  if (avail_kb > 0 && total_kb >= avail_kb) {
    out.ram_used_bytes = (total_kb - avail_kb) * 1024ULL;
  } else if (total_kb >= free_kb) {
    out.ram_used_bytes = (total_kb - free_kb) * 1024ULL;
  }

  std::ifstream st("/proc/self/status");
  if (st) {
    while (std::getline(st, line)) {
      if (line.rfind("VmRSS:", 0) == 0) {
        std::istringstream iss(line.substr(6));
        std::uint64_t rss_kb = 0;
        if (iss >> rss_kb) {
          out.process_rss_bytes = rss_kb * 1024ULL;
        }
        break;
      }
    }
  }
}

std::uint64_t read_linux_write_sectors() {
  std::ifstream f("/proc/diskstats");
  if (!f) return 0;

  std::uint64_t total_sectors = 0;
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream iss(line);
    unsigned int major = 0, minor = 0;
    std::string dev;
    std::uint64_t rd_ios = 0, rd_merges = 0, rd_sectors = 0, rd_ticks = 0;
    std::uint64_t wr_ios = 0, wr_merges = 0, wr_sectors = 0;
    if (!(iss >> major >> minor >> dev >> rd_ios >> rd_merges >> rd_sectors >>
          rd_ticks >> wr_ios >> wr_merges >> wr_sectors)) {
      continue;
    }
    if (is_whole_block_device(dev)) {
      total_sectors += wr_sectors;
    }
  }
  return total_sectors;
}
#endif

#ifdef __APPLE__
void read_macos_meminfo(SystemTelemetry& out) {
  std::uint64_t memsize = 0;
  std::size_t len = sizeof(memsize);
  if (sysctlbyname("hw.memsize", &memsize, &len, nullptr, 0) == 0) {
    out.ram_total_bytes = memsize;
  }

  vm_size_t page_size = 4096;
  host_page_size(mach_host_self(), &page_size);

  vm_statistics64_data_t vm{};
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                        reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
    out.ram_used_bytes =
        static_cast<std::uint64_t>(vm.active_count + vm.wire_count + vm.compressor_page_count) *
        page_size;
    out.page_cache_bytes = static_cast<std::uint64_t>(vm.external_page_count) * page_size;
  }

  mach_task_basic_info_data_t tinfo{};
  mach_msg_type_number_t tcount = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                reinterpret_cast<task_info_t>(&tinfo), &tcount) == KERN_SUCCESS) {
    out.process_rss_bytes = static_cast<std::uint64_t>(tinfo.resident_size);
  }
}
#endif

} // namespace

TelemetryCollector::TelemetryCollector()
    : prev_sample_time_(std::chrono::steady_clock::now()) {}

SystemTelemetry TelemetryCollector::sample() {
  SystemTelemetry out;
  const auto now = std::chrono::steady_clock::now();

#ifdef __linux__
  read_linux_meminfo(out);
  const auto cur_sectors = read_linux_write_sectors();
  if (has_prev_disk_sample_) {
    const double dt = std::chrono::duration<double>(now - prev_sample_time_).count();
    if (dt > 0.05 && cur_sectors >= prev_write_sectors_) {
      const double bytes = static_cast<double>(cur_sectors - prev_write_sectors_) * 512.0;
      out.ssd_write_bps = static_cast<std::uint64_t>(bytes / dt);
    }
  }
  prev_write_sectors_ = cur_sectors;
  has_prev_disk_sample_ = true;
#elif defined(__APPLE__)
  read_macos_meminfo(out);
#endif

  prev_sample_time_ = now;
  return out;
}

} // namespace ltseed
