#include "mouse_hook.h"
#include "scroll_engine.h"
#include "wheel_scheduler.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace smoothwheel {

MouseHook* MouseHook::s_instance_ = nullptr;

MouseHook::MouseHook(ScrollEngine& engine, WheelScheduler& scheduler)
    : engine_(engine), scheduler_(scheduler) {}

MouseHook::~MouseHook() {
    uninstall();
}

bool MouseHook::install() {
    if (hook_) return true;
    s_instance_ = this;
    hook_ = SetWindowsHookExW(WH_MOUSE_LL, lowLevelMouseProc, GetModuleHandleW(nullptr), 0);
    if (!hook_) {
        s_instance_ = nullptr;
        return false;
    }
    return true;
}

void MouseHook::uninstall() {
    if (hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

bool MouseHook::isForegroundExcluded() {
    const auto cfg = engine_.getConfig();
    if (cfg.excludedProcesses.empty()) {
        return false;
    }

    HWND fg = GetForegroundWindow();
    if (!fg) return false;

    if (fg != cachedHwnd_) {
        cachedHwnd_ = fg;
        cachedProcNameLower_.clear();

        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid != 0) {
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (proc) {
                wchar_t pathBuf[MAX_PATH * 2]{};
                DWORD size = static_cast<DWORD>(std::size(pathBuf));
                if (QueryFullProcessImageNameW(proc, 0, pathBuf, &size) && size > 0) {
                    std::wstring fname = std::filesystem::path(pathBuf).filename().wstring();
                    std::string ascii;
                    ascii.reserve(fname.size());
                    for (wchar_t wc : fname) {
                        if (wc < 128) {
                            ascii.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(wc))));
                        }
                    }
                    cachedProcNameLower_ = std::move(ascii);
                }
                CloseHandle(proc);
            }
        }
    }

    if (cachedProcNameLower_.empty()) return false;
    const auto excluded = cfg.parsedExcludedProcesses();
    return std::find(excluded.begin(), excluded.end(), cachedProcNameLower_) != excluded.end();
}

LRESULT CALLBACK MouseHook::lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == WM_MOUSEWHEEL && s_instance_) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        // Never intercept our own injected events or other software-injected wheel events
        if ((ms->flags & LLMHF_INJECTED) == 0 && ms->dwExtraInfo != kInjectedMagic) {
            if (!s_instance_->isForegroundExcluded()) {
                const int delta = static_cast<short>(HIWORD(ms->mouseData));
                const bool ctrlPressed = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                const double now = steadyNowSec();

                if (s_instance_->engine_.onWheelEvent(delta, now, ctrlPressed) == InputAction::Intercepted) {
                    s_instance_->scheduler_.notify();
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

} // namespace smoothwheel
