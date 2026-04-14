#include "monitor.h"

#include <fstream>
#include <sstream>
#include <string>
#include <stdexcept>
#include <filesystem>
#include <unordered_map>
#include <sys/types.h>
#include <pwd.h>
#include <unistd.h>

static std::vector<CpuSample> read_cpu_samples() {
    std::ifstream f("/proc/stat");
    if (!f) throw std::runtime_error("cannot open /proc/stat");

    std::vector<CpuSample> samples;
    std::string line;

    while (std::getline(f, line)) {
        if (line.rfind("cpu", 0) != 0) break;

        std::istringstream ss(line);
        CpuSample s;
        ss >> s.label
           >> s.user >> s.nice >> s.system >> s.idle
           >> s.iowait >> s.irq >> s.softirq >> s.steal;

        samples.push_back(s);
    }

    return samples;
}

static MemInfo read_meminfo() {
    std::ifstream f("/proc/meminfo");
    if (!f) throw std::runtime_error("cannot open /proc/meminfo");

    MemInfo m{};
    std::string key;
    uint64_t value;
    std::string unit;

    while (f >> key >> value) {
        f >> unit;
        if      (key == "MemTotal:")     m.total_kb       = value;
        else if (key == "MemAvailable:") m.available_kb   = value;
        else if (key == "SwapTotal:")    m.swap_total_kb  = value;
        else if (key == "SwapFree:")     m.swap_free_kb   = value;
    }

    return m;
}

static std::vector<DiskStat> read_diskstats() {
    std::ifstream f("/proc/diskstats");
    if (!f) throw std::runtime_error("cannot open /proc/diskstats");

    std::vector<DiskStat> disks;
    std::string line;

    while (std::getline(f, line)) {
        std::istringstream ss(line);
        int major, minor;
        std::string name;
        uint64_t reads, reads_merged, read_sectors, read_ms;
        uint64_t writes, writes_merged, write_sectors;

        ss >> major >> minor >> name
           >> reads >> reads_merged >> read_sectors >> read_ms
           >> writes >> writes_merged >> write_sectors;

        if (name.rfind("loop", 0) == 0) continue;
        if (name.rfind("ram",  0) == 0) continue;

        // Skip partitions: nvme0n1p1 / mmcblk0p1 style and traditional sda1 style.
        {
            bool skip = false;
            auto p = name.rfind('p');
            if (p != std::string::npos && p > 0 && std::isdigit(name[p - 1])) {
                bool all_dig = (p + 1 < name.size());
                for (size_t i = p + 1; i < name.size() && all_dig; ++i)
                    if (!std::isdigit(name[i])) all_dig = false;
                if (all_dig) skip = true;
            }
            if (!skip && std::isdigit(name.back())) {
                if (name.rfind("nvme",   0) != 0 &&
                    name.rfind("mmcblk", 0) != 0)
                    skip = true;
            }
            if (skip) continue;
        }

        disks.push_back({name, reads, writes, read_sectors, write_sectors});
    }

    return disks;
}

static std::vector<NetStat> read_netdev() {
    std::ifstream f("/proc/net/dev");
    if (!f) throw std::runtime_error("cannot open /proc/net/dev");

    std::vector<NetStat> nets;
    std::string line;

    std::getline(f, line);
    std::getline(f, line);

    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string iface;
        uint64_t rx_bytes, rx_packets, rx_errs, rx_drop, rx_fifo, rx_frame, rx_compressed, rx_multicast;
        uint64_t tx_bytes;

        ss >> iface >> rx_bytes >> rx_packets >> rx_errs >> rx_drop
           >> rx_fifo >> rx_frame >> rx_compressed >> rx_multicast
           >> tx_bytes;

        if (!iface.empty() && iface.back() == ':')
            iface.pop_back();

        if (iface == "lo") continue;

        nets.push_back({iface, rx_bytes, tx_bytes});
    }

    return nets;
}

static std::string uid_to_username(uid_t uid,
                                   std::unordered_map<uid_t, std::string>& cache) {
    auto it = cache.find(uid);
    if (it != cache.end()) return it->second;

    struct passwd* pw = getpwuid(uid);
    std::string name = pw ? pw->pw_name : std::to_string(uid);
    cache[uid] = name;
    return name;
}

static std::vector<ProcessInfo> read_processes() {
    std::vector<ProcessInfo> procs;
    std::unordered_map<uid_t, std::string> uid_cache;

    const long page_size = sysconf(_SC_PAGESIZE);

    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        const std::string dirname = entry.path().filename().string();
        if (!std::isdigit(dirname[0])) continue;

        int pid = std::stoi(dirname);

        std::ifstream f("/proc/" + dirname + "/stat");
        if (!f) continue; // process may have exited

        std::string line;
        std::getline(f, line);

        // Name is between the first '(' and last ')'; rfind handles names containing ')'.
        auto name_start = line.find('(');
        auto name_end   = line.rfind(')');
        if (name_start == std::string::npos || name_end == std::string::npos) continue;

        std::string name = line.substr(name_start + 1, name_end - name_start - 1);

        // Fields after name in /proc/[pid]/stat (see proc(5)):
        //   state(3) ppid(4) ... utime(14) stime(15) ... rss(24)
        std::istringstream ss(line.substr(name_end + 2));
        char state;
        uint64_t utime, stime, rss, skip;
        ss >> state;
        for (int i = 0; i < 10; ++i) ss >> skip;
        ss >> utime >> stime;
        ss >> skip >> skip >> skip >> skip >> skip >> skip;
        ss >> rss;

        uint64_t mem_kb = (rss * static_cast<uint64_t>(page_size)) / 1024;

        std::string username;
        {
            std::ifstream sf("/proc/" + dirname + "/status");
            std::string sline;
            while (std::getline(sf, sline)) {
                if (sline.rfind("Uid:", 0) == 0) {
                    uid_t uid;
                    std::istringstream uid_ss(sline.substr(4));
                    uid_ss >> uid;
                    username = uid_to_username(uid, uid_cache);
                    break;
                }
            }
        }

        ProcessInfo p;
        p.pid         = pid;
        p.name        = name;
        p.state       = state;
        p.cpu_percent = 0.0;
        p.gpu_percent = 0.0;
        p.mem_kb      = mem_kb;
        p.user        = username;
        p.utime       = utime;
        p.stime       = stime;
        procs.push_back(std::move(p));
    }

    return procs;
}

SystemSnapshot read_snapshot() {
    SystemSnapshot snap;
    snap.cpu_samples = read_cpu_samples();
    snap.mem         = read_meminfo();
    snap.disks       = read_diskstats();
    snap.networks    = read_netdev();
    snap.processes   = read_processes();
    return snap;
}

std::vector<CpuUsage> compute_cpu_usage(const SystemSnapshot& prev,
                                        const SystemSnapshot& curr) {
    std::vector<CpuUsage> result;

    for (size_t i = 0; i < curr.cpu_samples.size(); ++i) {
        if (i >= prev.cpu_samples.size()) break;

        const auto& p = prev.cpu_samples[i];
        const auto& c = curr.cpu_samples[i];

        uint64_t prev_total = p.user + p.nice + p.system + p.idle
                            + p.iowait + p.irq + p.softirq + p.steal;
        uint64_t curr_total = c.user + c.nice + c.system + c.idle
                            + c.iowait + c.irq + c.softirq + c.steal;

        uint64_t total_delta = curr_total - prev_total;
        uint64_t idle_delta  = c.idle - p.idle;

        double percent = 0.0;
        if (total_delta > 0)
            percent = 100.0 * (1.0 - static_cast<double>(idle_delta) / total_delta);

        result.push_back({c.label, percent});
    }

    return result;
}

std::vector<ProcessInfo> compute_process_cpu(const SystemSnapshot& prev,
                                             const SystemSnapshot& curr) {
    std::unordered_map<int, size_t> prev_index;
    for (size_t i = 0; i < prev.processes.size(); ++i)
        prev_index[prev.processes[i].pid] = i;

    uint64_t total_delta = 0;
    if (!prev.cpu_samples.empty() && !curr.cpu_samples.empty()) {
        const auto& p = prev.cpu_samples[0];
        const auto& c = curr.cpu_samples[0];
        uint64_t pt = p.user + p.nice + p.system + p.idle + p.iowait + p.irq + p.softirq + p.steal;
        uint64_t ct = c.user + c.nice + c.system + c.idle + c.iowait + c.irq + c.softirq + c.steal;
        total_delta = ct - pt;
    }

    std::vector<ProcessInfo> result = curr.processes;

    for (auto& proc : result) {
        auto it = prev_index.find(proc.pid);
        if (it == prev_index.end() || total_delta == 0) {
            proc.cpu_percent = 0.0;
            continue;
        }
        const auto& p = prev.processes[it->second];
        uint64_t proc_delta = (proc.utime + proc.stime) - (p.utime + p.stime);
        proc.cpu_percent = 100.0 * static_cast<double>(proc_delta) / total_delta;
    }

    return result;
}
