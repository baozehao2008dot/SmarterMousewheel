#include "mouse_hook.h"
#include "scroll_engine.h"
#include "wheel_scheduler.h"

#include <cctype>
#include <filesystem>
#include <iterator>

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

bool MouseHook::isCursorWindowExcluded(POINT pt) {
    // Lock-free fast path: zero Win32 calls when exclusion list is empty
    if (!engine_.hasExcludedProcesses()) {
        return false;
    }

    HWND wnd = WindowFromPoint(pt);
    if (!wnd) return false;
    HWND root = GetAncestor(wnd, GA_ROOT);
    if (!root) root = wnd;

    if (root != cachedRootHwnd_) {
        cachedRootHwnd_ = root;
        cachedProcNameLower_.clear();

        DWORD pid = 0;
        GetWindowThreadProcessId(root, &pid);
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

    return engine_.isProcessExcluded(cachedProcNameLower_);
}

LRESULT CALLBACK MouseHook::lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == WM_MOUSEWHEEL && s_instance_) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        // Never intercept our own injected events or other software-injected wheel events
        if ((ms->flags & LLMHF_INJECTED) == 0 && ms->dwExtraInfo != kInjectedMagic) {
            if (!s_instance_->isCursorWindowExcluded(ms->pt)) {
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
