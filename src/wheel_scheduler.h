#pragma once

#include <atomic>
#include <thread>
#include <windows.h>

namespace smoothwheel {

class ScrollEngine;

class WheelScheduler {
public:
    explicit WheelScheduler(ScrollEngine& engine);
    ~WheelScheduler();

    bool start();
    void stop();
    void notify();

private:
    void threadMain();
    static void injectWheel(int delta);

    ScrollEngine& engine_;
    std::atomic<bool> running_{false};
    std::thread worker_;

    HANDLE wakeEvent_ = nullptr;
    HANDLE timer_ = nullptr;
    bool timerPeriodRaised_ = false;
};

} // namespace smoothwheel
