#include "gpu.h"

#include <dlfcn.h>
#include <cstring>

// Minimal NVML types — normally from <nvml.h>, defined here to avoid the header dep.
typedef int          nvmlReturn_t;
typedef void*        nvmlDevice_t;

static const nvmlReturn_t NVML_SUCCESS = 0;
static const int NVML_TEMPERATURE_GPU  = 0;

struct nvmlUtilization_t {
    unsigned int gpu;
    unsigned int memory;
};

struct nvmlMemory_t {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};

// lastSeenTimeStamp=0 returns all samples from roughly the last second.
struct nvmlProcUtilSample {
    unsigned int       pid;
    unsigned long long timeStamp;
    unsigned int       smUtil;
    unsigned int       memUtil;
    unsigned int       encUtil;
    unsigned int       decUtil;
};

using fn_Init        = nvmlReturn_t (*)();
using fn_Shutdown    = nvmlReturn_t (*)();
using fn_GetHandle   = nvmlReturn_t (*)(unsigned int, nvmlDevice_t*);
using fn_GetName     = nvmlReturn_t (*)(nvmlDevice_t, char*, unsigned int);
using fn_GetUtil     = nvmlReturn_t (*)(nvmlDevice_t, nvmlUtilization_t*);
using fn_GetMem      = nvmlReturn_t (*)(nvmlDevice_t, nvmlMemory_t*);
using fn_GetTemp     = nvmlReturn_t (*)(nvmlDevice_t, int, unsigned int*);
using fn_GetProcUtil = nvmlReturn_t (*)(nvmlDevice_t, nvmlProcUtilSample*,
                                        unsigned int*, unsigned long long);

struct NvmlFns {
    fn_Init        init;
    fn_Shutdown    shutdown;
    fn_GetHandle   get_handle;
    fn_GetName     get_name;
    fn_GetUtil     get_util;
    fn_GetMem      get_mem;
    fn_GetTemp     get_temp;
    fn_GetProcUtil get_proc_util;  // optional — null on drivers older than r346
};

static NvmlFns g_fns{};

GpuMonitor::GpuMonitor() {
    lib_ = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib_)
        lib_ = dlopen("libnvidia-ml.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib_) return;

    g_fns.init       = (fn_Init)      dlsym(lib_, "nvmlInit_v2");
    if (!g_fns.init)
        g_fns.init   = (fn_Init)      dlsym(lib_, "nvmlInit");
    g_fns.shutdown   = (fn_Shutdown)  dlsym(lib_, "nvmlShutdown");
    g_fns.get_handle = (fn_GetHandle) dlsym(lib_, "nvmlDeviceGetHandleByIndex_v2");
    if (!g_fns.get_handle)
        g_fns.get_handle = (fn_GetHandle) dlsym(lib_, "nvmlDeviceGetHandleByIndex");
    g_fns.get_name   = (fn_GetName)   dlsym(lib_, "nvmlDeviceGetName");
    g_fns.get_util   = (fn_GetUtil)   dlsym(lib_, "nvmlDeviceGetUtilizationRates");
    g_fns.get_mem    = (fn_GetMem)    dlsym(lib_, "nvmlDeviceGetMemoryInfo");
    g_fns.get_temp   = (fn_GetTemp)   dlsym(lib_, "nvmlDeviceGetTemperature");
    g_fns.get_proc_util = (fn_GetProcUtil) dlsym(lib_, "nvmlDeviceGetProcessUtilization");

    if (!g_fns.init || !g_fns.shutdown || !g_fns.get_handle ||
        !g_fns.get_name || !g_fns.get_util || !g_fns.get_mem || !g_fns.get_temp) {
        dlclose(lib_);
        lib_ = nullptr;
        return;
    }

    if (g_fns.init() != NVML_SUCCESS) {
        dlclose(lib_);
        lib_ = nullptr;
        return;
    }

    nvmlDevice_t handle = nullptr;
    if (g_fns.get_handle(0, &handle) != NVML_SUCCESS) {
        g_fns.shutdown();
        dlclose(lib_);
        lib_ = nullptr;
        return;
    }

    device_ = handle;
    ok_     = true;
}

GpuMonitor::~GpuMonitor() {
    if (ok_ && g_fns.shutdown)
        g_fns.shutdown();
    if (lib_)
        dlclose(lib_);
}

GpuInfo GpuMonitor::read() const {
    GpuInfo info;
    if (!ok_) return info;

    nvmlDevice_t handle = static_cast<nvmlDevice_t>(device_);

    char name_buf[96] = {};
    if (g_fns.get_name(handle, name_buf, sizeof(name_buf)) == NVML_SUCCESS)
        info.name = name_buf;

    nvmlUtilization_t util{};
    if (g_fns.get_util(handle, &util) == NVML_SUCCESS) {
        info.gpu_percent = util.gpu;
        info.mem_percent = util.memory;
    }

    nvmlMemory_t mem{};
    if (g_fns.get_mem(handle, &mem) == NVML_SUCCESS) {
        info.mem_used_mb  = mem.used  / (1024ULL * 1024);
        info.mem_total_mb = mem.total / (1024ULL * 1024);
    }

    unsigned int temp = 0;
    if (g_fns.get_temp(handle, NVML_TEMPERATURE_GPU, &temp) == NVML_SUCCESS)
        info.temp_c = temp;

    info.available = true;
    return info;
}

std::vector<GpuProcessStats> GpuMonitor::read_process_stats() const {
    if (!ok_ || !g_fns.get_proc_util) return {};

    nvmlDevice_t handle = static_cast<nvmlDevice_t>(device_);

    // First call with nullptr/0 to get the sample count.
    unsigned int count = 0;
    g_fns.get_proc_util(handle, nullptr, &count, 0);
    if (count == 0) return {};

    std::vector<nvmlProcUtilSample> samples(count);
    nvmlReturn_t ret = g_fns.get_proc_util(handle, samples.data(), &count, 0);
    if (ret != NVML_SUCCESS) return {};

    std::vector<GpuProcessStats> result;
    result.reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
        if (samples[i].smUtil > 0)
            result.push_back({samples[i].pid, samples[i].smUtil});
    }
    return result;
}
