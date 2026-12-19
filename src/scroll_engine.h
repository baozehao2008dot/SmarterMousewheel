#pragma once

#include "config.h"
#include "timing_predictor.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>

namespace smoothwheel {

enum class InputAction {
    PassThrough, // Let Windows deliver the original wheel event untouched
    Intercepted  // Swallow original event; WheelScheduler emits continuous high-FPS frames
};

struct PollResult {
    int emitDelta = 0;        // Delta to inject right now (0 if none due yet)
    bool hasPending = false;  // True if remaining displacement > 0
    double nextFireTimeSec = 0.0;
    uint64_t generation = 0;  // Direction/reset epoch to prevent stale opposite-direction SendInput
};

struct EngineTelemetry {
    bool enabled = true;
    bool idleStopped = true;     // True if wheel has been idle >= 0.5s (prediction stopped)
    double hardwareSpeedNotchesPerSec = 0.0;
    double silkiness = 0.0;      // Steep-knee sigmoid s(v) in [0, 1]
    double activeTauMs = 20.0;   // Current smoothing time constant tau(v) in ms
    double totalFps = 120.0;     // Constant target FPS
    int lastEmitStep = 0;        // Most recent |emitDelta|
    int pendingDelta = 0;        // Remaining integer displacement in integrator
    PredictorMetrics predictor{};
};

class ScrollEngine {
public:
    static constexpr int kWheelDelta = 120;
    static constexpr double kIdleStopSec = 0.500; // Stop predicting after 0.5s of no wheel movement

    explicit ScrollEngine(const ScrollConfig& cfg = ScrollConfig{});

    // Thread-safe configuration updates
    void setConfig(const ScrollConfig& cfg);
    ScrollConfig getConfig() const;

    // Called from low-level mouse hook (or unit tests)
    InputAction onWheelEvent(int delta, double nowSec, bool ctrlPressed);

    // Called from high-resolution scheduler thread (or unit tests)
    PollResult poll(double nowSec);

    // Model & state management
    void resetModel();
    bool saveModel(const std::filesystem::path& filePath) const;
    bool loadModel(const std::filesystem::path& filePath);

    // Current epoch (incremented on direction reversal / disable / reset)
    uint64_t currentGeneration() const { return generation_.load(std::memory_order_acquire); }

    // Live telemetry snapshot for UI (pass current steady clock time so >=0.5s idle is reflected)
    EngineTelemetry getTelemetry(double nowSec = -1.0) const;

    // Expose steep-knee sigmoid for testing & diagnostics
    static double computeSilkiness(double speedNotchesPerSec, const ScrollConfig& cfg);

private:
    double computeEffectiveSpeedLocked(double nowSec) const;

    mutable std::mutex mutex_;
    std::atomic<uint64_t> generation_{0};
    ScrollConfig config_;
    TimingPredictor predictor_;

    bool hasLastTick_ = false;
    double lastTickTimeSec_ = 0.0;
    int lastDirection_ = 0;
    double predictedRateHz_ = 0.0; // Predicted physical notch rate (1 / predNextDt)

    // Continuous velocity-aligned closed-loop distance controller state
    int64_t targetPos_ = 0;      // Exact cumulative physical wheel target (never drops a tick)
    int64_t emittedPos_ = 0;     // Exact cumulative emitted displacement
    int pendingDelta_ = 0;       // Active displacement to emit in current burst/coast
    int deferredDebt_ = 0;       // Un-emitted opposite-direction debt paid back on 2nd reversal tick
    bool catchupMode_ = false;   // Ultra-fast 8ms tau immediately after direction reversal
    double fracAccum_ = 0.0;
    double lastPollTimeSec_ = 0.0;
    double nextFireTimeSec_ = 0.0;
    bool hasNextFire_ = false;

    // Telemetry state
    double lastSilkiness_ = 0.0;
    double lastActiveTauMs_ = 20.0;
    int lastEmitStep_ = 0;
    std::deque<double> recentEmitTimes_;
};

} // namespace smoothwheel
