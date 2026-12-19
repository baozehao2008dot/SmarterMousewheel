#include "config.h"
#include "scroll_engine.h"
#include "timing_predictor.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <vector>

using namespace smoothwheel;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const char* name) {
    if (cond) {
        ++g_passed;
        std::cout << "[PASS] " << name << "\n";
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << name << "\n";
    }
}

std::vector<std::pair<double, int>> drainQueue(ScrollEngine& engine, double startTime, double maxEndTime) {
    std::vector<std::pair<double, int>> emitted;
    double t = startTime;
    while (t <= maxEndTime) {
        PollResult r = engine.poll(t);
        if (r.emitDelta != 0) {
            emitted.push_back({t, r.emitDelta});
        }
        if (!r.hasPending) break;
        t = std::max(t + 1e-6, r.nextFireTimeSec);
    }
    return emitted;
}

// 1. Always interpolating at constant high FPS, and >=0.5s idle stops prediction cleanly
void testAlwaysInterpolatingAndIdleStop() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.minTauMs = 20.0;
    cfg.maxTauMs = 100.0;
    ScrollEngine engine(cfg);

    // First tick ever -> intercepted, crisp short delivery (~20ms tau), exact -120
    auto a0 = engine.onWheelEvent(-120, 1.00, false);
    auto e0 = drainQueue(engine, 1.00, 1.30);
    int sum0 = 0;
    for (const auto& [ts, d] : e0) sum0 += d;
    const double dur0 = e0.empty() ? 999.0 : (e0.back().first - e0.front().first);

    // Idle >= 0.5s -> prediction stopped
    check(engine.getTelemetry(1.55).idleStopped, "1a. Idle >= 0.5s stops prediction");
    check(a0 == InputAction::Intercepted && e0.size() >= 3 && sum0 == -120 && dur0 < 0.12,
          "1b. Always-on crisp high-FPS interpolation finishes rapidly with exact -120 conservation");
}

// 2. Pure Weber-Fechner logarithmic curve from 0 Hz up to ~36 Hz (no deadzone, no early 100%)
void testSteepKneeSigmoidCurve() {
    ScrollConfig cfg;
    cfg.logRefSpeed = 12.0;

    const double s1 = ScrollEngine::computeSilkiness(1.0, cfg);
    const double s3 = ScrollEngine::computeSilkiness(3.0, cfg);
    const double s5 = ScrollEngine::computeSilkiness(5.0, cfg);
    const double s10 = ScrollEngine::computeSilkiness(10.0, cfg);
    const double s15 = ScrollEngine::computeSilkiness(15.0, cfg);
    const double s25 = ScrollEngine::computeSilkiness(25.0, cfg);

    std::cout << "   [INFO] Pure Log s(v): 1Hz=" << s1 << ", 3Hz=" << s3 << ", 5Hz=" << s5
              << ", 10Hz=" << s10 << ", 15Hz=" << s15 << ", 25Hz=" << s25 << "\n";

    check(s1 > 0.08 && s1 < s3 && s3 < s5 && s5 < s10 && s10 < s15 && s15 < s25 && s25 < 0.95,
          "2a. Pure logarithmic curve rises smoothly from 1Hz to 25Hz+ with no deadzone or early 100%");

    // Verify 0 and +inf boundary modes
    ScrollConfig cfgZero = cfg;
    cfgZero.logRefSpeed = 0.0;
    ScrollConfig cfgInf = cfg;
    cfgInf.logRefSpeed = std::numeric_limits<double>::infinity();
    check(ScrollEngine::computeSilkiness(1.0, cfgZero) == 1.0 &&
          ScrollEngine::computeSilkiness(50.0, cfgInf) == 0.0,
          "2b. logRefSpeed=0 gives 100% silkiness and logRefSpeed=+inf gives 0% silkiness");
}

// 3. Exact total displacement conservation over 80-tick jittered free-spin sequence
void testTotalDeltaConservation() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.enableLearning = true;
    ScrollEngine engine(cfg);

    double t = 0.0;
    int totalInput = 0;
    int totalOutput = 0;

    for (int i = 0; i < 80; ++i) {
        const double jitter = (i % 3 == 0) ? 0.92 : ((i % 3 == 1) ? 1.07 : 1.00);
        const double dt = (0.018 * std::pow(1.032, i)) * jitter;
        const double nextTickTime = t + dt;

        while (true) {
            PollResult r = engine.poll(t);
            totalOutput += r.emitDelta;
            if (!r.hasPending || r.nextFireTimeSec > nextTickTime) break;
            t = r.nextFireTimeSec;
        }
        t = nextTickTime;

        const int delta = -120;
        totalInput += delta;
        if (engine.onWheelEvent(delta, t, false) == InputAction::PassThrough) {
            totalOutput += delta;
        }
    }

    auto tail = drainQueue(engine, t, t + 2.0);
    for (const auto& [ts, d] : tail) {
        totalOutput += d;
    }

    check(totalOutput == totalInput && totalInput == -80 * 120,
          "3. Exact total displacement conservation over 80-tick jittered free-spin sequence");
}

// 4. Velocity-aligned steady fast scrolling (constant 120 Hz output, output velocity matches 120*v)
void testVelocityAlignedHighSpeed() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.logRefSpeed = 7.0;
    cfg.minTauMs = 20.0;
    cfg.maxTauMs = 100.0;
    cfg.enableLearning = false;
    ScrollEngine engine(cfg);

    // Steady 15 notches/s -> expected velocity = 1800 units/s
    const double dt = 1.0 / 15.0;
    double t = 0.0;
    int emittedDuringSteady = 0;
    int steadyFrames = 0;

    for (int i = 0; i < 30; ++i) {
        const double nextT = t + dt;
        while (true) {
            PollResult r = engine.poll(t);
            if (i >= 15 && r.emitDelta != 0) {
                emittedDuringSteady += std::abs(r.emitDelta);
                ++steadyFrames;
            }
            if (!r.hasPending || r.nextFireTimeSec > nextT) break;
            t = r.nextFireTimeSec;
        }
        t = nextT;
        engine.onWheelEvent(-120, t, false);
    }

    // 15 ticks at 15 Hz = 1.0 second -> emittedDuringSteady should be very close to 1800 and ~120 frames
    std::cout << "   [INFO] Steady 15Hz (1.0s): emitted=" << emittedDuringSteady
              << " units (expected ~1800), frames=" << steadyFrames << " (target ~120)\n";

    check(std::abs(emittedDuringSteady - 1800) < 120 && steadyFrames >= 100 && steadyFrames <= 135,
          "4. High-speed continuous integrator aligns smoothly to velocity at steady 120Hz");
}

// 5. Long-horizon free-spin coasting convergence for Online NLMS + Persistent Tiny GRU
void testPredictorLongCoastConvergence() {
    TimingPredictor predictor;

    auto runCoastEpoch = [&](double& sumAbsErrMs, int& count) {
        predictor.resetSequence();
        double dt = 0.015;
        double prevPred = 0.0;
        for (int k = 0; k < 60; ++k) {
            if (k > 0) {
                sumAbsErrMs += std::abs(prevPred - dt) * 1000.0;
                ++count;
            }
            prevPred = predictor.observeAndPredict(dt, -1, 1, true);
            if (!std::isfinite(prevPred)) {
                sumAbsErrMs = 1e9;
                return;
            }
            dt *= 1.035;
        }
    };

    double earlyErr = 0.0;
    int earlyCnt = 0;
    runCoastEpoch(earlyErr, earlyCnt);
    const double earlyMae = earlyErr / std::max(1, earlyCnt);

    for (int ep = 0; ep < 15; ++ep) {
        double dummy = 0.0;
        int dummyCnt = 0;
        runCoastEpoch(dummy, dummyCnt);
    }

    double lateErr = 0.0;
    int lateCnt = 0;
    runCoastEpoch(lateErr, lateCnt);
    const double lateMae = lateErr / std::max(1, lateCnt);
    const auto m = predictor.getMetrics();

    std::cout << "   [INFO] 60-tick coast MAE: early=" << earlyMae << " ms -> late=" << lateMae
              << " ms (NLMS=" << m.linearMaeMs << " ms, GRU=" << m.gruMaeMs
              << " ms, gruWeight=" << (m.gruWeight * 100.0) << "%)\n";

    check(std::isfinite(lateMae) && lateMae < earlyMae && lateMae < 2.0,
          "5. Online NLMS + Persistent Tiny GRU converges on 60-tick free-spin deceleration curve");
}

// 6. Model persistence save/load produces bit-exact predictions
void testModelPersistence() {
    const std::filesystem::path tmpPath = std::filesystem::temp_directory_path() / L"smoothwheel_test_weights.bin";

    TimingPredictor p1;
    double dt = 0.025;
    for (int k = 0; k < 80; ++k) {
        p1.observeAndPredict(dt, -1, 1, true);
        dt = std::min(0.25, dt * 1.02);
    }
    const bool saved = p1.saveWeights(tmpPath);

    TimingPredictor p2;
    const bool loaded = p2.loadWeights(tmpPath);

    p1.resetSequence();
    p2.resetSequence();
    const double pred1 = p1.observeAndPredict(0.030, -1, 1, false);
    const double pred2 = p2.observeAndPredict(0.030, -1, 1, false);

    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);

    check(saved && loaded && std::abs(pred1 - pred2) < 1e-12,
          "6. Learned model weights save/load preserves exact predictions");
}

// 7. Reversal gives instant kick on 1st tick & reconciles exact distance on 2nd tick (never drops clicks)
void testDirectionReversalCancellation() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.enableLearning = false;
    ScrollEngine engine(cfg);

    // Scroll down 3 notches (-360) with ~120Hz polling so ~-220 has emitted before reversing
    int totalOut = 0;
    double t = 1.00;
    for (int i = 0; i < 3; ++i) {
        engine.onWheelEvent(-120, t, false);
        const double endT = t + 0.04;
        while (t < endT) {
            PollResult r = engine.poll(t);
            totalOut += r.emitDelta;
            if (!r.hasPending || r.nextFireTimeSec >= endT) break;
            t = r.nextFireTimeSec;
        }
        t = endT;
    }
    check(engine.getTelemetry(t).pendingDelta < -60,
          "7a. Fast downward scroll accumulates pending displacement");

    const uint64_t genBefore = engine.currentGeneration();
    // 1st upward reversal tick (+120): immediately halts old coast & emits strong instant upward response!
    auto aRev1 = engine.onWheelEvent(+120, t, false);
    const int revEmit = engine.poll(t).emitDelta;
    check(aRev1 == InputAction::Intercepted && revEmit >= 60 && engine.currentGeneration() > genBefore,
          "7b. Reversal from fast coast immediately halts old direction & emits strong instant upward response");

    // Repeated rapid oscillation (DOWN -> UP -> DOWN -> UP) must never lag or boomerang old debt
    ScrollEngine oscEng(cfg);
    int netOut = 0;
    double ot = 1.00;
    for (int cycle = 0; cycle < 4; ++cycle) {
        oscEng.onWheelEvent(-120, ot, false);
        netOut += oscEng.poll(ot).emitDelta;
        ot += 0.025;
        oscEng.onWheelEvent(+120, ot, false);
        netOut += oscEng.poll(ot).emitDelta;
        ot += 0.025;
    }
    auto tail = drainQueue(oscEng, ot, ot + 0.5);
    for (const auto& [ts, d] : tail) netOut += d;
    check(netOut == 0, "7c. Repeated rapid down/up oscillation preserves exact net-zero displacement with zero lag");
}

// 8. Touchpad / hardware micro-steps & Ctrl+Wheel auto-bypass
void testPrecisionAndCtrlBypass() {
    ScrollConfig cfg;
    cfg.autoBypassPrecision = true;
    cfg.bypassWithCtrl = true;
    ScrollEngine engine(cfg);

    engine.onWheelEvent(-120, 1.00, false);
    engine.onWheelEvent(-120, 1.05, false);

    auto p1 = engine.onWheelEvent(-15, 1.06, false);
    auto p2 = engine.onWheelEvent(24, 1.07, false);
    auto p3 = engine.onWheelEvent(-60, 1.08, false);
    auto c1 = engine.onWheelEvent(-120, 1.09, true);

    check(p1 == InputAction::PassThrough &&
          p2 == InputAction::PassThrough &&
          p3 == InputAction::PassThrough &&
          c1 == InputAction::PassThrough,
          "8. Precision touchpad / Hi-Res wheel & Ctrl+Wheel auto-bypass");
}

} // namespace

int main() {
    testAlwaysInterpolatingAndIdleStop();
    testSteepKneeSigmoidCurve();
    testTotalDeltaConservation();
    testVelocityAlignedHighSpeed();
    testPredictorLongCoastConvergence();
    testModelPersistence();
    testDirectionReversalCancellation();
    testPrecisionAndCtrlBypass();

    std::cout << "\nSummary: " << g_passed << " passed, " << g_failed << " failed.\n";
    return (g_failed == 0) ? 0 : 1;
}
