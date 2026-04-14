#include "ui.h"
#include "monitor.h"
#include "gpu.h"

#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <csignal>
#include <sys/types.h>

#include "ftxui/component/screen_interactive.hpp"
#include "ftxui/component/component.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/terminal.hpp"

using namespace ftxui;
using namespace std::chrono_literals;

static Color color_for_pct(double pct) {
    if (pct < 60.0) return Color::Green;
    if (pct < 85.0) return Color::Yellow;
    return Color::Red;
}

static std::string fmt_mem(uint64_t kb) {
    if (kb >= 1024ULL * 1024) {
        double gb = kb / (1024.0 * 1024.0);
        std::ostringstream o;
        o << std::fixed << std::setprecision(1) << gb << "G";
        return o.str();
    }
    if (kb >= 1024) return std::to_string(kb / 1024) + "M";
    return std::to_string(kb) + "K";
}

static std::string fmt_rate(uint64_t bps) {
    if (bps >= 1024ULL * 1024) {
        double mb = bps / (1024.0 * 1024.0);
        std::ostringstream o;
        o << std::fixed << std::setprecision(1) << mb << "MB/s";
        return o.str();
    }
    if (bps >= 1024) return std::to_string(bps / 1024) + "KB/s";
    return std::to_string(bps) + " B/s";
}

struct RateEntry { std::string label; uint64_t bps; };

struct DataState {
    std::vector<CpuUsage>        cpu;
    MemInfo                      mem{};
    std::vector<RateEntry>       disk_read, disk_write;
    std::vector<RateEntry>       net_rx,    net_tx;
    std::vector<ProcessInfo>     processes;
    std::vector<GpuProcessStats> gpu_procs;
};

enum class SortBy { CPU, MEM, PID, NAME, GPU };

static Element render_cpu(const std::vector<CpuUsage>& cpu) {
    if (cpu.empty()) return window(text(" CPU "), text("no data"));

    Elements rows;
    for (const auto& c : cpu) {
        double pct = std::clamp(c.percent, 0.0, 100.0);

        std::ostringstream pct_str;
        pct_str << std::fixed << std::setprecision(1) << std::setw(5) << pct << "%";

        rows.push_back(hbox({
            text(c.label)       | size(WIDTH, EQUAL, 5),
            text(" "),
            gauge(pct / 100.0)  | color(color_for_pct(pct)) | flex,
            text(" "),
            text(pct_str.str()) | size(WIDTH, EQUAL, 7),
        }));
    }
    return window(text(" CPU "), vbox(std::move(rows)));
}

static Element render_mem(const MemInfo& m) {
    uint64_t used_kb = m.total_kb > m.available_kb
                     ? m.total_kb - m.available_kb : 0;
    uint64_t swap_used_kb = m.swap_total_kb > m.swap_free_kb
                          ? m.swap_total_kb - m.swap_free_kb : 0;

    double mem_pct = m.total_kb       > 0 ? 100.0 * used_kb      / m.total_kb       : 0.0;
    double swp_pct = m.swap_total_kb  > 0 ? 100.0 * swap_used_kb / m.swap_total_kb  : 0.0;

    auto mem_info = " " + fmt_mem(used_kb) + " / " + fmt_mem(m.total_kb);
    auto swp_info = " " + fmt_mem(swap_used_kb) + " / " + fmt_mem(m.swap_total_kb);

    return window(text(" Memory "), vbox({
        hbox({
            text("MEM") | size(WIDTH, EQUAL, 4),
            text(" "),
            gauge(mem_pct / 100.0) | color(color_for_pct(mem_pct)) | flex,
            text(mem_info) | size(WIDTH, EQUAL, 16),
        }),
        hbox({
            text("SWP") | size(WIDTH, EQUAL, 4),
            text(" "),
            gauge(swp_pct / 100.0) | color(color_for_pct(swp_pct)) | flex,
            text(swp_info) | size(WIDTH, EQUAL, 16),
        }),
    }));
}

static Element render_io(
    const std::vector<RateEntry>& disk_read,
    const std::vector<RateEntry>& disk_write,
    const std::vector<RateEntry>& net_rx,
    const std::vector<RateEntry>& net_tx)
{
    Elements lines;

    for (size_t i = 0; i < std::max(disk_read.size(), disk_write.size()); ++i) {
        const std::string& dev  = i < disk_read.size() ? disk_read[i].label  : disk_write[i].label;
        uint64_t rd = i < disk_read.size()  ? disk_read[i].bps  : 0;
        uint64_t wr = i < disk_write.size() ? disk_write[i].bps : 0;
        lines.push_back(hbox({
            text("DISK") | bold | color(Color::Cyan) | size(WIDTH, EQUAL, 5),
            text(dev)                                | size(WIDTH, EQUAL, 12),
            text("R: " + fmt_rate(rd))               | size(WIDTH, EQUAL, 14),
            text("W: " + fmt_rate(wr)),
        }));
    }

    for (size_t i = 0; i < std::max(net_rx.size(), net_tx.size()); ++i) {
        const std::string& ifc = i < net_rx.size() ? net_rx[i].label : net_tx[i].label;
        uint64_t rx = i < net_rx.size() ? net_rx[i].bps : 0;
        uint64_t tx = i < net_tx.size() ? net_tx[i].bps : 0;
        lines.push_back(hbox({
            text("NET") | bold | color(Color::Cyan) | size(WIDTH, EQUAL, 5),
            text(ifc)                               | size(WIDTH, EQUAL, 12),
            text("↓ " + fmt_rate(rx))               | size(WIDTH, EQUAL, 14),
            text("↑ " + fmt_rate(tx)),
        }));
    }

    if (lines.empty()) lines.push_back(text("no data"));
    return window(text(" I/O "), vbox(std::move(lines)));
}

static std::vector<const ProcessInfo*> visible_processes(
    const std::vector<ProcessInfo>& procs,
    const std::string& filter,
    SortBy sort_by)
{
    std::vector<const ProcessInfo*> v;
    v.reserve(procs.size());
    for (const auto& p : procs)
        if (filter.empty() || p.name.find(filter) != std::string::npos)
            v.push_back(&p);

    std::stable_sort(v.begin(), v.end(), [&](const ProcessInfo* a, const ProcessInfo* b) {
        switch (sort_by) {
            case SortBy::CPU:  return a->cpu_percent > b->cpu_percent;
            case SortBy::MEM:  return a->mem_kb      > b->mem_kb;
            case SortBy::PID:  return a->pid         < b->pid;
            case SortBy::NAME: return a->name        < b->name;
            case SortBy::GPU:  return a->gpu_percent > b->gpu_percent;
        }
        return false;
    });
    return v;
}

static Element render_processes(
    const std::vector<ProcessInfo>& procs,
    const std::vector<GpuProcessStats>& gpu_procs,
    const std::string& filter,
    SortBy sort_by,
    int selected,
    int max_rows)
{
    std::unordered_map<uint32_t, uint32_t> gpu_map;
    for (const auto& g : gpu_procs)
        gpu_map[g.pid] = g.sm_percent;
    const bool show_gpu = !gpu_procs.empty();

    auto v = visible_processes(procs, filter, sort_by);

    selected = std::clamp(selected, 0, std::max(0, (int)v.size() - 1));
    int start = std::clamp(selected - max_rows / 2, 0,
                           std::max(0, (int)v.size() - max_rows));

    Elements rows;
    {
        Elements hdr = {
            text("  PID")   | bold | size(WIDTH, EQUAL,  7),
            text(" USER")   | bold | size(WIDTH, EQUAL, 10),
            text(" CPU%")   | bold | size(WIDTH, EQUAL,  7),
            text(" MEM  ")  | bold | size(WIDTH, EQUAL,  8),
            text(" S")      | bold | size(WIDTH, EQUAL,  3),
        };
        if (show_gpu)
            hdr.push_back(text(" GPU%") | bold | size(WIDTH, EQUAL, 6));
        hdr.push_back(text("  NAME") | bold);
        rows.push_back(hbox(std::move(hdr)));
    }
    rows.push_back(separator());

    int end = std::min((int)v.size(), start + max_rows);
    for (int i = start; i < end; ++i) {
        const auto& p = *v[i];

        std::ostringstream cpu_s;
        cpu_s << std::fixed << std::setprecision(1) << p.cpu_percent;

        Elements cols = {
            text(std::to_string(p.pid))         | size(WIDTH, EQUAL,  7),
            text(" " + p.user.substr(0, 8))     | size(WIDTH, EQUAL, 10),
            text(" " + cpu_s.str())
                | color(color_for_pct(p.cpu_percent)) | size(WIDTH, EQUAL, 7),
            text(" " + fmt_mem(p.mem_kb))       | size(WIDTH, EQUAL,  8),
            text(" " + std::string(1, p.state)) | size(WIDTH, EQUAL,  3),
        };

        if (show_gpu) {
            auto it = gpu_map.find(static_cast<uint32_t>(p.pid));
            if (it != gpu_map.end()) {
                cols.push_back(
                    text(" " + std::to_string(it->second) + "%")
                    | color(color_for_pct(it->second))
                    | size(WIDTH, EQUAL, 6));
            } else {
                cols.push_back(text("      ") | size(WIDTH, EQUAL, 6));
            }
        }

        cols.push_back(text("  " + p.name));

        auto row = hbox(std::move(cols));
        if (i == selected) row = row | inverted;
        rows.push_back(std::move(row));
    }

    return window(text(" Processes "), vbox(std::move(rows)));
}

static Element render_footer(bool filter_mode, const std::string& filter, SortBy sort_by) {
    auto sort_label = [&](SortBy s, const std::string& key, const std::string& rest) -> Element {
        bool active = (sort_by == s);
        return hbox({
            text(active ? "[" : " "),
            text(key) | (active ? bold : nothing),
            text(active ? "]" : " "),
            text(rest + "  "),
        });
    };

    auto controls = hbox({
        text("q") | bold | color(Color::Red), text(" quit   "),
        text("/") | bold | color(Color::Yellow), text(" filter   "),
        text("k") | bold | color(Color::Red), text(" kill   "),
        text("sort: ") | color(Color::GrayLight),
        sort_label(SortBy::CPU,  "c", "pu"),
        sort_label(SortBy::MEM,  "m", "em"),
        sort_label(SortBy::PID,  "p", "id"),
        sort_label(SortBy::NAME, "n", "ame"),
        sort_label(SortBy::GPU,  "g", "pu"),
    });

    if (filter_mode) {
        return hbox({
            controls | flex,
            text(" filter: ") | color(Color::Yellow),
            text(filter)      | bold,
            text("▌")         | color(Color::Yellow),
        });
    }
    return controls;
}

static Element render_gpu(const GpuInfo& g) {
    if (!g.available)
        return window(text(" GPU "), text("unavailable"));

    double gpu_pct = static_cast<double>(g.gpu_percent);
    double mem_pct = g.mem_total_mb > 0
                   ? 100.0 * g.mem_used_mb / g.mem_total_mb : 0.0;

    std::ostringstream temp_s;
    temp_s << g.temp_c << "°C";

    return window(text(" GPU "), vbox({
        hbox({
            text("CORE") | size(WIDTH, EQUAL, 4),
            text(" "),
            gauge(gpu_pct / 100.0) | color(color_for_pct(gpu_pct)) | flex,
            text(" "),
            text([&]{ std::ostringstream o; o << std::fixed << std::setprecision(0) << gpu_pct << "%"; return o.str(); }())
                | size(WIDTH, EQUAL, 5),
        }),
        hbox({
            text("VRAM") | size(WIDTH, EQUAL, 4),
            text(" "),
            gauge(mem_pct / 100.0) | color(color_for_pct(mem_pct)) | flex,
            text(" "),
            text(std::to_string(g.mem_used_mb) + "/" + std::to_string(g.mem_total_mb) + "M")
                | size(WIDTH, EQUAL, 14),
        }),
        hbox({
            text("TEMP ") | color(Color::GrayLight),
            text(temp_s.str()) | color(g.temp_c > 80 ? Color::Red
                                     : g.temp_c > 65 ? Color::Yellow
                                                     : Color::Green),
        }),
    }));
}

void run_ui() {
    auto screen = ScreenInteractive::Fullscreen();

    GpuMonitor  gpu_monitor;
    GpuInfo     gpu_info;

    DataState   data;
    std::mutex  data_mtx;

    SortBy      sort_by      = SortBy::CPU;
    int         selected     = 0;
    int         selected_pid = -1;  // tracks selection by PID so it survives re-sorts
    std::string filter;
    bool        filter_mode  = false;

    std::atomic<bool> quit{false};

    std::thread refresh([&] {
        SystemSnapshot prev = read_snapshot();

        while (!quit) {
            std::this_thread::sleep_for(1s);
            if (quit) break;

            SystemSnapshot curr = read_snapshot();

            auto cpu_usage = compute_cpu_usage(prev, curr);
            auto procs     = compute_process_cpu(prev, curr);

            // sectors × 512 = bytes
            std::vector<RateEntry> dr, dw;
            for (const auto& cd : curr.disks) {
                for (const auto& pd : prev.disks) {
                    if (cd.device != pd.device) continue;
                    dr.push_back({cd.device, (cd.read_sectors  - pd.read_sectors)  * 512});
                    dw.push_back({cd.device, (cd.write_sectors - pd.write_sectors) * 512});
                    break;
                }
            }

            std::vector<RateEntry> nr, nt;
            for (const auto& cn : curr.networks) {
                for (const auto& pn : prev.networks) {
                    if (cn.interface != pn.interface) continue;
                    nr.push_back({cn.interface, cn.rx_bytes - pn.rx_bytes});
                    nt.push_back({cn.interface, cn.tx_bytes - pn.tx_bytes});
                    break;
                }
            }

            auto gpu       = gpu_monitor.read();
            auto gpu_procs = gpu_monitor.read_process_stats();

            {
                std::unordered_map<uint32_t, uint32_t> gmap;
                for (const auto& g : gpu_procs)
                    gmap[g.pid] = g.sm_percent;
                for (auto& proc : procs)
                    proc.gpu_percent = gmap.count(proc.pid) ? gmap.at(proc.pid) : 0.0;
            }

            {
                std::lock_guard<std::mutex> lk(data_mtx);
                data.cpu        = std::move(cpu_usage);
                data.mem        = curr.mem;
                data.disk_read  = std::move(dr);
                data.disk_write = std::move(dw);
                data.net_rx     = std::move(nr);
                data.net_tx     = std::move(nt);
                data.processes  = std::move(procs);
                data.gpu_procs  = std::move(gpu_procs);
                gpu_info        = gpu;
            }

            screen.PostEvent(Event::Custom);
            prev = std::move(curr);
        }
    });

    auto renderer = Renderer([&] {
        DataState snap;
        GpuInfo   gpu;
        {
            std::lock_guard<std::mutex> lk(data_mtx);
            snap = data;
            gpu  = gpu_info;
        }

        auto top = hbox({
            render_cpu(snap.cpu) | flex,
            vbox({
                render_mem(snap.mem),
                render_io(snap.disk_read, snap.disk_write, snap.net_rx, snap.net_tx),
                render_gpu(gpu),
            }) | flex,
        });

        // Keep the highlighted row locked to the same PID across refreshes.
        {
            auto v = visible_processes(snap.processes, filter, sort_by);
            if (selected_pid != -1) {
                bool found = false;
                for (int i = 0; i < (int)v.size(); ++i) {
                    if (v[i]->pid == selected_pid) { selected = i; found = true; break; }
                }
                if (!found) selected_pid = -1;
            } else if (!v.empty()) {
                selected     = std::clamp(selected, 0, (int)v.size() - 1);
                selected_pid = v[selected]->pid;
            }
        }

        auto dims      = Terminal::Size();
        int  top_rows  = std::max(1, dims.dimy / 2);
        int  proc_rows = std::max(3, dims.dimy - top_rows - 3);

        return vbox({
            top | size(HEIGHT, LESS_THAN, top_rows),
            render_processes(snap.processes, snap.gpu_procs, filter, sort_by, selected, proc_rows) | flex,
            separator(),
            render_footer(filter_mode, filter, sort_by),
        });
    });

    auto component = CatchEvent(renderer, [&](Event e) -> bool {

        if (filter_mode) {
            if (e == Event::Escape || e == Event::Return) {
                filter_mode = false;
                return true;
            }
            if (e == Event::Backspace) {
                if (!filter.empty()) filter.pop_back();
                return true;
            }
            if (e.is_character()) {
                filter += e.character();
                return true;
            }
            return false;
        }

        if (e == Event::Character('q'))  { screen.ExitLoopClosure()(); return true; }
        if (e == Event::Character('/'))  { filter_mode = true; filter.clear(); return true; }
        if (e == Event::Character('c'))  { sort_by = SortBy::CPU;  return true; }
        if (e == Event::Character('m'))  { sort_by = SortBy::MEM;  return true; }
        if (e == Event::Character('p'))  { sort_by = SortBy::PID;  return true; }
        if (e == Event::Character('n'))  { sort_by = SortBy::NAME; return true; }
        if (e == Event::Character('g'))  { sort_by = SortBy::GPU;  return true; }

        if (e == Event::ArrowDown || e == Event::ArrowUp) {
            if (e == Event::ArrowDown) ++selected;
            else                       selected = std::max(0, selected - 1);
            std::lock_guard<std::mutex> lk(data_mtx);
            auto v = visible_processes(data.processes, filter, sort_by);
            selected     = std::clamp(selected, 0, std::max(0, (int)v.size() - 1));
            selected_pid = v.empty() ? -1 : v[selected]->pid;
            return true;
        }

        if (e == Event::Character('k')) {
            if (selected_pid != -1)
                ::kill(static_cast<pid_t>(selected_pid), SIGTERM);
            return true;
        }

        return false;
    });

    screen.Loop(component);

    quit = true;
    refresh.join();
}
