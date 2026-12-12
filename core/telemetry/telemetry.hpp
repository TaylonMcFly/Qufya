#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aidu::telemetry {

struct GpuSnapshot {
    bool available = false;
    std::string name;
    uint64_t total_vram_mb = 0;
    uint64_t used_vram_mb = 0;
    uint64_t free_vram_mb = 0;
    double temperature_c = 0.0;
    std::string backend; // "nvml" | "dxgi" | "sysfs" | "none"
};

struct SystemMemorySnapshot {
    uint64_t total_ram_mb = 0;
    uint64_t available_ram_mb = 0;
    uint64_t used_ram_mb = 0;
};

struct ProcessSample {
    uint32_t pid = 0;
    std::string name;
    uint64_t ram_mb = 0;
    double cpu_percent = 0.0;
};

// Strictly read-only queries (never initialize CUDA/OpenCL contexts -> 0 MB VRAM impact)
GpuSnapshot query_gpu_readonly();
SystemMemorySnapshot query_system_memory();
std::vector<ProcessSample> enumerate_processes(size_t max_count = 256);

} // namespace aidu::telemetry
