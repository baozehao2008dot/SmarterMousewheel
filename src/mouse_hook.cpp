#include "mouse_hook.h"
#include "scroll_engine.h"
#include "wheel_scheduler.h"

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

LRESULT CALLBACK MouseHook::lowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == WM_MOUSEWHEEL && s_instance_) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        // Never intercept our own injected events or other software-injected wheel events
        if ((ms->flags & LLMHF_INJECTED) == 0 && ms->dwExtraInfo != kInjectedMagic) {
            const int delta = static_cast<short>(HIWORD(ms->mouseData));
            const bool ctrlPressed = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const double now = steadyNowSec();

            if (s_instance_->engine_.onWheelEvent(delta, now, ctrlPressed) == InputAction::Intercepted) {
                s_instance_->scheduler_.notify();
                return 1; // Swallow coarse hardware tick; scheduler emits phase-locked sub-frames
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

} // namespace smoothwheel
