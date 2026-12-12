#ifdef _WIN32

#include "ui/panels/taskbar/taskbar_backend.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>

namespace aidu::ui {

namespace {

BOOL CALLBACK enum_win_cb(HWND hwnd, LPARAM lparam) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindowTextLengthW(hwnd) == 0) return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked != 0) return TRUE;

    LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;

    auto* out = reinterpret_cast<QVector<HostWindowEntry>*>(lparam);
    wchar_t title[256]{};
    GetWindowTextW(hwnd, title, 255);

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    QString app;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (proc) {
        wchar_t exe[MAX_PATH]{};
        if (GetModuleBaseNameW(proc, nullptr, exe, MAX_PATH)) {
            app = QString::fromWCharArray(exe);
        }
        CloseHandle(proc);
    }

    HostWindowEntry e;
    e.handle = reinterpret_cast<uint64_t>(hwnd);
    e.pid = static_cast<uint32_t>(pid);
    e.title = QString::fromWCharArray(title);
    e.app_name = app;
    e.active = (GetForegroundWindow() == hwnd);
    e.minimized = IsIconic(hwnd) != FALSE;
    out->push_back(std::move(e));
    return TRUE;
}

class Win32Backend final : public HostWindowBackend {
public:
    QString capability_badge() const override { return "Win32 + DWM"; }
    bool supports_window_focus() const override { return true; }

    QVector<HostWindowEntry> list_windows() const override {
        QVector<HostWindowEntry> list;
        EnumWindows(enum_win_cb, reinterpret_cast<LPARAM>(&list));
        return list;
    }

    bool activate_window(uint64_t handle) const override {
        HWND hwnd = reinterpret_cast<HWND>(handle);
        if (!IsWindow(hwnd)) return false;
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        return SetForegroundWindow(hwnd) != FALSE;
    }

    bool close_window(uint64_t handle) const override {
        HWND hwnd = reinterpret_cast<HWND>(handle);
        return PostMessageW(hwnd, WM_CLOSE, 0, 0) != FALSE;
    }
};

} // namespace

std::unique_ptr<HostWindowBackend> create_host_window_backend(const QString&) {
    return std::make_unique<Win32Backend>();
}

} // namespace aidu::ui

#endif
