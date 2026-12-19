#pragma once

#include <string>
#include <windows.h>

namespace smoothwheel {

constexpr ULONG_PTR kInjectedMagic = 0x534D5748u; // 'SMWH'

// Shared monotonic high-resolution clock in seconds (QueryPerformanceCounter)
inline double steadyNowSec() {
    static const double kInvFreq = []() {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        return (freq.QuadPart > 0) ? (1.0 / static_cast<double>(freq.QuadPart)) : 1e-7;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * kInvFreq;
}

class ScrollEngine;
class WheelScheduler;

class MouseHook {
public:
    MouseHook(ScrollEngine& engine, WheelScheduler& scheduler);
    ~MouseHook();

    bool install();
    void uninstall();

private:
    static LRESULT CALLBACK lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam);
    bool isCursorWindowExcluded(POINT pt);

    ScrollEngine& engine_;
    WheelScheduler& scheduler_;
    HHOOK hook_ = nullptr;

    HWND cachedRootHwnd_ = nullptr;
    std::string cachedProcNameLower_;

    static MouseHook* s_instance_;
};

} // namespace smoothwheel
