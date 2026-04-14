#pragma once

#include <string>
#include <vector>
#include <cstdint>

struct CpuSample {
    std::string label;   // "cpu", "cpu0", "cpu1", ...
    uint64_t user;
    uint64_t nice;
    uint64_t system;
    uint64_t idle;
    uint64_t iowait;
    uint64_t irq;
    uint64_t softirq;
    uint64_t steal;
};

struct CpuUsage {
    std::string label;
    double percent;
};

struct MemInfo {
    uint64_t total_kb;
    uint64_t available_kb;
    uint64_t swap_total_kb;
    uint64_t swap_free_kb;
};

struct DiskStat {
    std::string device;  // e.g. "sda", "nvme0n1"
    uint64_t reads_completed;
    uint64_t writes_completed;
    uint64_t read_sectors;
    uint64_t write_sectors;
};

struct NetStat {
    std::string interface;  // e.g. "eth0", "wlan0"
    uint64_t rx_bytes;
    uint64_t tx_bytes;
};

struct ProcessInfo {
    int pid;
    std::string name;
    char state;          // R, S, D, Z, ...
    double cpu_percent;
    double gpu_percent;
    uint64_t mem_kb;
    std::string user;
    uint64_t utime;      // raw ticks for cpu_percent delta
    uint64_t stime;
};

struct SystemSnapshot {
    std::vector<CpuSample>   cpu_samples;
    MemInfo                  mem;
    std::vector<DiskStat>    disks;
    std::vector<NetStat>     networks;
    std::vector<ProcessInfo> processes;
};

SystemSnapshot read_snapshot();

std::vector<CpuUsage> compute_cpu_usage(const SystemSnapshot& prev,
                                        const SystemSnapshot& curr);

std::vector<ProcessInfo> compute_process_cpu(const SystemSnapshot& prev,
                                             const SystemSnapshot& curr);
