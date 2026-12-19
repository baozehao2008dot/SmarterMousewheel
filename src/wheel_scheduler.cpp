#include "wheel_scheduler.h"
#include "mouse_hook.h"
#include "scroll_engine.h"

#include <algorithm>
#include <mmsystem.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace smoothwheel {

WheelScheduler::WheelScheduler(ScrollEngine& engine)
    : engine_(engine) {}

WheelScheduler::~WheelScheduler() {
    stop();
}

bool WheelScheduler::start() {
    if (running_.load()) return true;

    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wakeEvent_) return false;

    // Prefer Windows 10 1803+ high-resolution waitable timer; fall back to standard timer + timeBeginPeriod(1)
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_) {
        timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (timeBeginPeriod(1) == TIMERR_NOERROR) {
            timerPeriodRaised_ = true;
        }
    }
    if (!timer_) {
        CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
        return false;
    }

    running_.store(true);
    worker_ = std::thread(&WheelScheduler::threadMain, this);
    // Slightly elevate scheduler priority so sub-frame pacing stays silky under load
    SetThreadPriority(worker_.native_handle(), THREAD_PRIORITY_ABOVE_NORMAL);
    return true;
}

void WheelScheduler::stop() {
    if (!running_.exchange(false)) return;

    if (wakeEvent_) {
        SetEvent(wakeEvent_);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (timer_) {
        CloseHandle(timer_);
        timer_ = nullptr;
    }
    if (wakeEvent_) {
        CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
    }
    if (timerPeriodRaised_) {
        timeEndPeriod(1);
        timerPeriodRaised_ = false;
    }
}

void WheelScheduler::notify() {
    if (wakeEvent_) {
        SetEvent(wakeEvent_);
    }
}

bool WheelScheduler::injectWheel(int delta) {
    if (delta == 0) return true;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(delta);
    input.mi.dwExtraInfo = kInjectedMagic;
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

void WheelScheduler::threadMain() {
    HANDLE waitHandles[2] = { wakeEvent_, timer_ };

    while (running_.load()) {
        const double now = steadyNowSec();
        const PollResult res = engine_.poll(now);

        if (res.emitDelta != 0) {
            if (res.generation == engine_.currentGeneration()) {
                if (!injectWheel(res.emitDelta)) {
                    engine_.refundEmitIfCurrent(res.emitDelta, res.generation);
                }
            }
        }

        if (!res.hasPending) {
            // Zero-CPU idle wait until a new intercepted wheel event arrives
            WaitForSingleObject(wakeEvent_, INFINITE);
            continue;
        }

        const double waitSec = res.nextFireTimeSec - steadyNowSec();
        if (waitSec <= 0.00025) {
            // Due almost immediately; loop without sleeping
            continue;
        }

        // Set relative timer in 100-nanosecond intervals (negative = relative)
        const double clampedWait = std::min(waitSec, 0.5);
        LARGE_INTEGER dueTime{};
        dueTime.QuadPart = -static_cast<LONGLONG>(clampedWait * 10000000.0);
        SetWaitableTimer(timer_, &dueTime, 0, nullptr, nullptr, FALSE);

        WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
    }
}

} // namespace smoothwheel
