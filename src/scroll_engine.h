#pragma once

#include "config.h"
#include "timing_predictor.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>

namespace smoothwheel {

enum class InputAction {
    PassThrough, // Let Windows deliver the original wheel event untouched
    Intercepted  // Swallow original event; WheelScheduler emits continuous high-FPS frames
};

struct PollResult {
    int emitDelta = 0;        // Delta to inject right now (0 if none due yet)
    bool hasPending = false;  // True if remaining displacement > 0
    double nextFireTimeSec = 0.0;
    uint64_t generation = 0;  // Direction/reset epoch to guard against stale opposite-direction SendInput
};

struct EngineTelemetry {
    bool enabled = true;
    bool idleStopped = true;     // True if wheel has been idle >= 0.5s (prediction stopped)
    double hardwareSpeedNotchesPerSec = 0.0;
    double silkiness = 0.0;      // Pure log curve s(v) in [0, 1]
    double activeTauMs = 15.0;   // Current smoothing time constant tau(v) in ms
    double measuredFps = 0.0;    // Real-time sliding-window measured injection FPS
    int lastEmitStep = 0;        // Most recent |emitDelta|
    int pendingDelta = 0;        // Remaining integer displacement in integrator
    PredictorMetrics predictor{};
};

class ScrollEngine {
public:
    static constexpr int kWheelDelta = 120;
    static constexpr double kIdleStopSec = 0.500; // Stop predicting after 0.5s of no wheel movement

    explicit ScrollEngine(const ScrollConfig& cfg = ScrollConfig{});

    // Thread-safe configuration updates (pre-parses excluded process set)
    void setConfig(const ScrollConfig& cfg);
    ScrollConfig getConfig() const;

    // Fast-path hook helpers (zero allocation in hook callback)
    bool hasExcludedProcesses() const { return hasExcludedProcesses_.load(std::memory_order_acquire); }
    bool isProcessExcluded(const std::string& lowerProcName) const;

    // Called from low-level mouse hook (or unit tests)
    InputAction onWheelEvent(int delta, double nowSec, bool ctrlPressed);

    // Called from high-resolution scheduler thread (or unit tests)
    PollResult poll(double nowSec);

    // If an emit could not be delivered while still on the same generation, refund it cleanly
    void refundEmitIfCurrent(int emitDelta, uint64_t expectedGen);

    // Model & state management
    void resetModel();
    bool saveModel(const std::filesystem::path& filePath) const;
    bool loadModel(const std::filesystem::path& filePath);

    // Current epoch (incremented only on direction reversal, disable, or resetModel)
    uint64_t currentGeneration() const { return generation_.load(std::memory_order_acquire); }

    // Live telemetry snapshot for UI (pass current steady clock time so >=0.5s idle is reflected)
    EngineTelemetry getTelemetry(double nowSec = -1.0) const;

    // Pure Weber-Fechner logarithmic curve with tunable exponent
    static double computeSilkiness(double speedNotchesPerSec, const ScrollConfig& cfg);

private:
    double computeEffectiveSpeedLocked(double nowSec) const;

    mutable std::mutex mutex_;
    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> hasExcludedProcesses_{false};

    ScrollConfig config_;
    std::unordered_set<std::string> excludedProcessSet_;
    TimingPredictor predictor_;

    bool hasLastTick_ = false;
    double lastTickTimeSec_ = 0.0;
    int lastDirection_ = 0;
    double predictedRateHz_ = 0.0;

    // Continuous velocity-aligned integrator state
    int pendingDelta_ = 0;
    bool catchupMode_ = false;   // Ultra-fast 8ms tau immediately after direction reversal
    double fracAccum_ = 0.0;
    double lastPollTimeSec_ = 0.0;
    double nextFireTimeSec_ = 0.0;
    bool hasNextFire_ = false;

    // Telemetry state
    int lastEmitStep_ = 0;
    std::deque<double> recentEmitTimes_;
};

} // namespace smoothwheel
