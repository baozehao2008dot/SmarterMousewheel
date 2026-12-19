#include "scroll_engine.h"

#include <algorithm>
#include <cmath>

namespace smoothwheel {

ScrollEngine::ScrollEngine(const ScrollConfig& cfg)
    : config_(cfg) {
    config_.clamp();
    lastActiveTauMs_ = config_.crispTauMs;
}

void ScrollEngine::setConfig(const ScrollConfig& cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = cfg;
    config_.clamp();
    if (!config_.enabled) {
        pendingDelta_ = 0;
        deferredDebt_ = 0;
        targetPos_ = emittedPos_;
        catchupMode_ = false;
        fracAccum_ = 0.0;
        hasNextFire_ = false;
        hasLastTick_ = false;
        predictedRateHz_ = 0.0;
        generation_.fetch_add(1, std::memory_order_release);
        predictor_.resetSequence();
    }
}

ScrollConfig ScrollEngine::getConfig() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

double ScrollEngine::computeSilkiness(double speedNotchesPerSec, const ScrollConfig& cfg) {
    // Pure Weber-Fechner logarithmic curve with 0..+inf reference speed & tunable exponent:
    // - kneeSpeed == 0   -> always 1.0 (full max damping) once moving
    // - kneeSpeed == inf -> always 0.0 (full min damping)
    if (speedNotchesPerSec <= 0.0) return 0.0;
    if (std::isinf(cfg.kneeSpeed)) return 0.0;
    if (cfg.kneeSpeed <= 0.0) return 1.0;

    const double v0 = 3.0;
    const double vMax = std::max(0.1, cfg.kneeSpeed * 3.0);
    const double baseLog = std::clamp(std::log1p(speedNotchesPerSec / v0) / std::log1p(vMax / v0), 0.0, 1.0);
    return std::pow(baseLog, cfg.kneeSteepness);
}

double ScrollEngine::computeEffectiveSpeedLocked(double nowSec) const {
    if (!hasLastTick_ || predictedRateHz_ <= 0.0) {
        return 0.0;
    }
    const double elapsed = std::max(0.0, nowSec - lastTickTimeSec_);
    if (elapsed >= kIdleStopSec) {
        return 0.0;
    }
    // Natural 1/e decay if next physical tick has not arrived past predicted interval
    if (elapsed > 1e-4) {
        return std::min(predictedRateHz_, 1.0 / elapsed);
    }
    return predictedRateHz_;
}

InputAction ScrollEngine::onWheelEvent(int delta, double nowSec, bool ctrlPressed) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!config_.enabled || delta == 0) {
        return InputAction::PassThrough;
    }

    if (config_.bypassWithCtrl && ctrlPressed) {
        return InputAction::PassThrough;
    }

    // Auto-bypass precision touchpads & hardware Hi-Res wheels (non-multiple of 120)
    if (config_.autoBypassPrecision && (std::abs(delta) % kWheelDelta != 0)) {
        return InputAction::PassThrough;
    }

    const int dir = (delta > 0) ? 1 : -1;
    const int notches = std::max(1, std::abs(delta) / kWheelDelta);
    targetPos_ += delta;

    const bool wasIdle = (pendingDelta_ == 0);
    const bool isReversal = hasLastTick_ && (dir != lastDirection_);

    if (isReversal) {
        // Zero-latency reversal:
        // - If braking from heavy inertia (|pendingDelta_| > 1 notch), immediately drop stale coasting
        //   backlog and emit the FULL new-direction tick (delta) at ultra-fast 8ms catch-up!
        // - If rapidly toggling small steps (|pendingDelta_| <= 1 notch), keep exact algebraic sum
        //   (pendingDelta_ += delta) so down+up cancels to exact 0 with zero dropped clicks and zero debt boomerang!
        generation_.fetch_add(1, std::memory_order_release);
        predictor_.resetSequence();
        fracAccum_ = 0.0;
        hasNextFire_ = false;
        predictedRateHz_ = 0.0;
        catchupMode_ = true;
        deferredDebt_ = 0;

        hasLastTick_ = true;
        lastTickTimeSec_ = nowSec;
        lastDirection_ = dir;

        if (std::abs(pendingDelta_) > kWheelDelta) {
            pendingDelta_ = delta;
            targetPos_ = emittedPos_ + delta;
        } else {
            pendingDelta_ += delta;
        }
    } else if (!hasLastTick_ || (nowSec - lastTickTimeSec_) >= kIdleStopSec) {
        // Fresh gesture (or >= 0.5s idle): stop old prediction, reset sequence
        predictor_.resetSequence();
        hasLastTick_ = true;
        lastTickTimeSec_ = nowSec;
        lastDirection_ = dir;
        predictedRateHz_ = 0.0;
        catchupMode_ = false;
        deferredDebt_ = 0;
        pendingDelta_ += delta;
    } else {
        // Same-direction continuation
        const double dtSec = std::max(1e-4, nowSec - lastTickTimeSec_);
        lastTickTimeSec_ = nowSec;
        lastDirection_ = dir;
        const double predNextDt = predictor_.observeAndPredict(dtSec, dir, notches, config_.enableLearning);
        predictedRateHz_ = static_cast<double>(notches) / predNextDt;
        catchupMode_ = false;
        pendingDelta_ += delta;
    }

    // Wake immediately on the exact arrival millisecond if idle or reversing
    if (wasIdle || isReversal || !hasNextFire_) {
        lastPollTimeSec_ = nowSec;
        nextFireTimeSec_ = nowSec;
        hasNextFire_ = true;
    }

    return InputAction::Intercepted;
}

PollResult ScrollEngine::poll(double nowSec) {
    std::lock_guard<std::mutex> lock(mutex_);

    PollResult res;
    res.generation = generation_.load(std::memory_order_acquire);

    // Idle >= 0.5s cleanup: stop prediction cleanly
    if (hasLastTick_ && (nowSec - lastTickTimeSec_) >= kIdleStopSec) {
        predictor_.resetSequence();
        predictedRateHz_ = 0.0;
        if (pendingDelta_ == 0) {
            hasLastTick_ = false;
        }
    }

    if (pendingDelta_ == 0) {
        hasNextFire_ = false;
        return res;
    }

    const double framePeriodSec = 1.0 / static_cast<double>(config_.targetFps);
    constexpr double kEmitToleranceSec = 0.0002;

    if (hasNextFire_ && nowSec + kEmitToleranceSec < nextFireTimeSec_) {
        res.hasPending = true;
        res.nextFireTimeSec = nextFireTimeSec_;
        return res;
    }

    // Compute elapsed dt for exact frame-rate-independent exponential integration
    const double dtFrame = std::clamp(
        (nowSec > lastPollTimeSec_) ? (nowSec - lastPollTimeSec_) : framePeriodSec,
        0.5 * framePeriodSec,
        0.050);
    lastPollTimeSec_ = nowSec;

    // Smooth logarithmic curve mapping effective speed -> smoothing time constant tau(v)
    // In catchupMode_ (just reversed direction), use ultra-fast 8ms tau for instant tactile turnaround!
    const double vEff = computeEffectiveSpeedLocked(nowSec);
    const double s = catchupMode_ ? 0.0 : computeSilkiness(vEff, config_);
    const double tauMs = catchupMode_ ? 8.0 : (config_.crispTauMs + s * (config_.silkyTauMs - config_.crispTauMs));
    const double tauSec = std::max(0.001, tauMs * 0.001);

    lastSilkiness_ = s;
    lastActiveTauMs_ = tauMs;

    // Continuous velocity-aligned release: dP/dt = -P / tau -> exact step = P * (1 - exp(-dt / tau))
    const double alpha = 1.0 - std::exp(-dtFrame / tauSec);
    const double idealStep = static_cast<double>(pendingDelta_) * alpha + fracAccum_;

    int emit = static_cast<int>(std::trunc(idealStep));
    fracAccum_ = idealStep - static_cast<double>(emit);

    // Ensure progress and clean snap-to-zero on tiny residual tails (no endless 1-unit crawl)
    if (emit == 0 && std::abs(pendingDelta_) > 0) {
        if (std::abs(pendingDelta_) <= 4) {
            emit = pendingDelta_;
            fracAccum_ = 0.0;
        } else {
            emit = (pendingDelta_ > 0) ? 1 : -1;
            fracAccum_ = 0.0;
        }
    }

    // Never overshoot pendingDelta_
    if ((pendingDelta_ > 0 && emit > pendingDelta_) || (pendingDelta_ < 0 && emit < pendingDelta_)) {
        emit = pendingDelta_;
        fracAccum_ = 0.0;
    }

    // Snap tiny tail (< 3 units) cleanly to zero when speed has decayed
    if (std::abs(pendingDelta_ - emit) <= 2 && vEff < config_.kneeSpeed * 0.5) {
        emit = pendingDelta_;
        fracAccum_ = 0.0;
    }

    pendingDelta_ -= emit;
    emittedPos_ += emit;
    res.emitDelta = emit;
    lastEmitStep_ = std::abs(emit);
    if (emit != 0) {
        recentEmitTimes_.push_back(nowSec);
        while (!recentEmitTimes_.empty() && (nowSec - recentEmitTimes_.front()) > 0.25) {
            recentEmitTimes_.pop_front();
        }
    }

    if (pendingDelta_ != 0) {
        nextFireTimeSec_ = nowSec + framePeriodSec;
        hasNextFire_ = true;
        res.hasPending = true;
        res.nextFireTimeSec = nextFireTimeSec_;
    } else {
        fracAccum_ = 0.0;
        catchupMode_ = false;
        hasNextFire_ = false;
        res.hasPending = false;
    }

    return res;
}

void ScrollEngine::resetModel() {
    std::lock_guard<std::mutex> lock(mutex_);
    predictor_.resetModel();
    pendingDelta_ = 0;
    deferredDebt_ = 0;
    targetPos_ = emittedPos_;
    catchupMode_ = false;
    fracAccum_ = 0.0;
    hasNextFire_ = false;
    hasLastTick_ = false;
    predictedRateHz_ = 0.0;
    generation_.fetch_add(1, std::memory_order_release);
}

bool ScrollEngine::saveModel(const std::filesystem::path& filePath) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return predictor_.saveWeights(filePath);
}

bool ScrollEngine::loadModel(const std::filesystem::path& filePath) {
    std::lock_guard<std::mutex> lock(mutex_);
    return predictor_.loadWeights(filePath);
}

EngineTelemetry ScrollEngine::getTelemetry(double nowSec) const {
    std::lock_guard<std::mutex> lock(mutex_);
    EngineTelemetry t;
    t.enabled = config_.enabled;
    const bool timedOut = (nowSec >= 0.0) && hasLastTick_ && ((nowSec - lastTickTimeSec_) >= kIdleStopSec);
    t.idleStopped = !hasLastTick_ || timedOut;
    const double vEff = (nowSec >= 0.0) ? computeEffectiveSpeedLocked(nowSec) : (t.idleStopped ? 0.0 : predictedRateHz_);
    t.hardwareSpeedNotchesPerSec = vEff;
    t.silkiness = t.idleStopped ? 0.0 : computeSilkiness(vEff, config_);
    t.activeTauMs = config_.crispTauMs + t.silkiness * (config_.silkyTauMs - config_.crispTauMs);
    if (nowSec >= 0.0) {
        size_t recentCount = 0;
        for (double ts : recentEmitTimes_) {
            if ((nowSec - ts) <= 0.25) {
                ++recentCount;
            }
        }
        t.totalFps = static_cast<double>(recentCount) / 0.25;
    } else {
        t.totalFps = t.idleStopped ? 0.0 : static_cast<double>(config_.targetFps);
    }
    t.lastEmitStep = t.idleStopped ? 0 : lastEmitStep_;
    t.pendingDelta = pendingDelta_;
    t.predictor = predictor_.getMetrics();
    return t;
}

} // namespace smoothwheel
