#include "tests/cpp/test_harness.hpp"
#include "core/os_abstraction/os_governor.hpp"
#include "core/telemetry/telemetry.hpp"

using namespace aidu;

AIDU_TEST(os_budget_group_creation_and_termination) {
    os::MemoryBudget b;
    b.unit_name = "aidu_test_budget";
    b.soft_ram_mb = 64;
    b.hard_ram_mb = 128;
    b.cpu_cap_percent = 50;
    std::string err;
    auto handle = os::create_budget_group(b, err);
    AIDU_ASSERT(handle != nullptr);
    AIDU_ASSERT(handle->terminate_all(0));
}

AIDU_TEST(readonly_telemetry_returns_system_ram_and_processes) {
    auto mem = telemetry::query_system_memory();
    AIDU_ASSERT(mem.total_ram_mb > 512);
    auto procs = telemetry::enumerate_processes(32);
    AIDU_ASSERT(!procs.empty());
    // GPU query is strictly read-only (0 MB VRAM allocated)
    auto gpu = telemetry::query_gpu_readonly();
    (void)gpu;
}
