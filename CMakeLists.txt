cmake_minimum_required(VERSION 3.14)
project(syspeek LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# --- Fetch FTXUI ---
include(FetchContent)

FetchContent_Declare(
  ftxui
  GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI
  GIT_TAG        v5.0.0
  GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(ftxui)

# --- Executable ---
add_executable(syspeek
  src/main.cpp
  src/monitor.cpp
  src/gpu.cpp
  src/ui.cpp
)

target_include_directories(syspeek PRIVATE src)

target_link_libraries(syspeek PRIVATE
  ftxui::component
  dl       # dlopen/dlsym for runtime NVML loading
)
