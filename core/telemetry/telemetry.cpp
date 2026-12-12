#include "core/telemetry/telemetry.hpp"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <tlhelp32.h>
#else
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <sys/sysinfo.h>
#endif

namespace aidu::telemetry {

namespace {

// Minimal NVML ABI (dynamically loaded; zero CUDA context allocation)
struct NvmlMemory {
    uint64_t total;
    uint64_t free;
    uint64_t used;
};

using NvmlInitFn = int (*)();
using NvmlShutdownFn = int (*)();
using NvmlDeviceGetHandleByIndexFn = int (*)(unsigned int, void**);
using NvmlDeviceGetNameFn = int (*)(void*, char*, unsigned int);
using NvmlDeviceGetMemoryInfoFn = int (*)(void*, NvmlMemory*);
using NvmlDeviceGetTemperatureFn = int (*)(void*, int, unsigned int*);

bool try_nvml(GpuSnapshot& out) {
#ifdef _WIN32
    HMODULE mod = LoadLibraryW(L"nvml.dll");
    if (!mod) return false;
    auto sym = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(mod, n)); };
#else
    void* mod = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
    if (!mod) return false;
    auto sym = [&](const char* n) { return dlsym(mod, n); };
#endif
    auto init = reinterpret_cast<NvmlInitFn>(sym("nvmlInit_v2"));
    if (!init) init = reinterpret_cast<NvmlInitFn>(sym("nvmlInit"));
    auto shutdown = reinterpret_cast<NvmlShutdownFn>(sym("nvmlShutdown"));
    auto get_dev = reinterpret_cast<NvmlDeviceGetHandleByIndexFn>(sym("nvmlDeviceGetHandleByIndex_v2"));
    if (!get_dev) get_dev = reinterpret_cast<NvmlDeviceGetHandleByIndexFn>(sym("nvmlDeviceGetHandleByIndex"));
    auto get_name = reinterpret_cast<NvmlDeviceGetNameFn>(sym("nvmlDeviceGetName"));
    auto get_mem = reinterpret_cast<NvmlDeviceGetMemoryInfoFn>(sym("nvmlDeviceGetMemoryInfo"));
    auto get_temp = reinterpret_cast<NvmlDeviceGetTemperatureFn>(sym("nvmlDeviceGetTemperature"));

    bool ok = false;
    if (init && get_dev && get_mem && init() == 0) {
        void* dev = nullptr;
        if (get_dev(0, &dev) == 0 && dev != nullptr) {
            NvmlMemory mem{};
            if (get_mem(dev, &mem) == 0) {
                out.available = true;
                out.total_vram_mb = mem.total / (1024ULL * 1024ULL);
                out.used_vram_mb = mem.used / (1024ULL * 1024ULL);
                out.free_vram_mb = mem.free / (1024ULL * 1024ULL);
                out.backend = "nvml";
                char name[96]{};
                if (get_name && get_name(dev, name, sizeof(name)) == 0) {
                    out.name = name;
                }
                unsigned int temp = 0;
                if (get_temp && get_temp(dev, 0, &temp) == 0) {
                    out.temperature_c = static_cast<double>(temp);
                }
                ok = true;
            }
        }
        if (shutdown) shutdown();
    }
#ifdef _WIN32
    FreeLibrary(mod);
#else
    dlclose(mod);
#endif
    return ok;
}

#ifdef _WIN32
bool try_dxgi(GpuSnapshot& out) {
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory)))) {
        return false;
    }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            adapter->Release();
            continue;
        }
        IDXGIAdapter3* a3 = nullptr;
        if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&a3)))) {
            DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
            if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                out.available = true;
                out.total_vram_mb = desc.DedicatedVideoMemory / (1024ULL * 1024ULL);
                out.used_vram_mb = vmi.CurrentUsage / (1024ULL * 1024ULL);
                out.free_vram_mb = out.total_vram_mb > out.used_vram_mb
                                       ? (out.total_vram_mb - out.used_vram_mb)
                                       : 0;
                out.backend = "dxgi";
                char name_buf[256]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name_buf, sizeof(name_buf), nullptr, nullptr);
                out.name = name_buf;
                a3->Release();
                adapter->Release();
                factory->Release();
                return true;
            }
            a3->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return false;
}
#endif

} // namespace

GpuSnapshot query_gpu_readonly() {
    GpuSnapshot snap;
    if (try_nvml(snap)) return snap;
#ifdef _WIN32
    if (try_dxgi(snap)) return snap;
#else
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
        auto dev = entry.path() / "device";
        auto total_p = dev / "mem_info_vram_total";
        auto used_p = dev / "mem_info_vram_used";
        if (std::filesystem::exists(total_p, ec) && std::filesystem::exists(used_p, ec)) {
            std::ifstream ft(total_p), fu(used_p);
            uint64_t tot = 0, used = 0;
            if (ft >> tot && fu >> used) {
                snap.available = true;
                snap.total_vram_mb = tot / (1024ULL * 1024ULL);
                snap.used_vram_mb = used / (1024ULL * 1024ULL);
                snap.free_vram_mb = snap.total_vram_mb > snap.used_vram_mb
                                        ? (snap.total_vram_mb - snap.used_vram_mb) : 0;
                snap.backend = "sysfs";
                snap.name = entry.path().filename().string();
                return snap;
            }
        }
    }
#endif
    snap.backend = "none";
    return snap;
}

SystemMemorySnapshot query_system_memory() {
    SystemMemorySnapshot mem;
#ifdef _WIN32
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) {
        mem.total_ram_mb = st.ullTotalPhys / (1024ULL * 1024ULL);
        mem.available_ram_mb = st.ullAvailPhys / (1024ULL * 1024ULL);
        mem.used_ram_mb = mem.total_ram_mb - mem.available_ram_mb;
    }
#else
    struct sysinfo si{};
    if (::sysinfo(&si) == 0) {
        mem.total_ram_mb = (static_cast<uint64_t>(si.totalram) * si.mem_unit) / (1024ULL * 1024ULL);
        mem.available_ram_mb = (static_cast<uint64_t>(si.freeram + si.bufferram) * si.mem_unit) / (1024ULL * 1024ULL);
        mem.used_ram_mb = mem.total_ram_mb > mem.available_ram_mb
                              ? (mem.total_ram_mb - mem.available_ram_mb) : 0;
    }
#endif
    return mem;
}

std::vector<ProcessSample> enumerate_processes(size_t max_count) {
    std::vector<ProcessSample> out;
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (out.size() >= max_count) break;
            ProcessSample ps;
            ps.pid = pe.th32ProcessID;
            char name_buf[260]{};
            WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name_buf, sizeof(name_buf), nullptr, nullptr);
            ps.name = name_buf;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
            if (proc) {
                PROCESS_MEMORY_COUNTERS pmc{};
                if (GetProcessMemoryInfo(proc, &pmc, sizeof(pmc))) {
                    ps.ram_mb = pmc.WorkingSetSize / (1024ULL * 1024ULL);
                }
                CloseHandle(proc);
            }
            out.push_back(std::move(ps));
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
#else
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        if (out.size() >= max_count) break;
        const auto fname = entry.path().filename().string();
        if (fname.empty() || !std::all_of(fname.begin(), fname.end(), ::isdigit)) continue;
        ProcessSample ps;
        ps.pid = static_cast<uint32_t>(std::stoul(fname));
        std::ifstream comm(entry.path() / "comm");
        std::getline(comm, ps.name);
        std::ifstream statm(entry.path() / "statm");
        uint64_t pages = 0, rss = 0;
        if (statm >> pages >> rss) {
            ps.ram_mb = (rss * 4096ULL) / (1024ULL * 1024ULL);
        }
        out.push_back(std::move(ps));
    }
#endif
    return out;
}

} // namespace aidu::telemetry
