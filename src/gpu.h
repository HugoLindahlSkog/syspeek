#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct GpuInfo {
    bool        available    = false;
    std::string name;
    uint32_t    gpu_percent  = 0;   // 0-100
    uint32_t    mem_percent  = 0;   // 0-100
    uint64_t    mem_used_mb  = 0;
    uint64_t    mem_total_mb = 0;
    uint32_t    temp_c       = 0;
};

struct GpuProcessStats {
    uint32_t pid        = 0;
    uint32_t sm_percent = 0;   // GPU SM utilisation 0-100
};

class GpuMonitor {
public:
    GpuMonitor();
    ~GpuMonitor();

    // Always safe to call — returns available==false if NVML isn't present.
    GpuInfo read() const;

    // Empty if NVML unavailable.
    std::vector<GpuProcessStats> read_process_stats() const;

private:
    void* lib_    = nullptr;
    void* device_ = nullptr;
    bool  ok_     = false;
};
