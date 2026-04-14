# syspeek

A real-time terminal system monitor. Tracks CPU, memory, disk I/O, network, and processes. GPU support via NVML (NVIDIA only).

![syspeek](assets/syspeek.png)

## Features

- Per-core CPU usage with color-coded gauges
- Memory and swap usage
- Disk and network I/O rates
- Process list with CPU, memory, and GPU usage
- Sort processes by CPU, memory, PID, name, or GPU
- Filter processes by name
- Kill processes with `k`
- Selection stays locked to a process across refreshes

## Dependencies

- CMake 3.14+
- A C++17 compiler
- [FTXUI](https://github.com/ArthurSonzogni/FTXUI) (fetched automatically)
- `libnvidia-ml` for GPU stats (optional, detected at runtime)

## Build

```sh
cmake -B build
cmake --build build
```

## Run

```sh
./build/syspeek
```

## Controls

| Key | Action |
|-----|--------|
| `↑` / `↓` | Navigate processes |
| `c` | Sort by CPU |
| `m` | Sort by memory |
| `p` | Sort by PID |
| `n` | Sort by name |
| `g` | Sort by GPU |
| `/` | Filter by name |
| `k` | Kill selected process (SIGTERM) |
| `q` | Quit |
