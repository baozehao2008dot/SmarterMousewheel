#include "config.h"
#include "scroll_engine.h"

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

// 1. Always interpolating at constant high FPS, and >=0.5s idle resets speed cleanly
void testAlwaysInterpolatingAndIdleStop() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.minTauMs = 20.0;
    cfg.maxTauMs = 100.0;
    ScrollEngine engine(cfg);

    auto a0 = engine.onWheelEvent(-120, 1.00, false);
    auto e0 = drainQueue(engine, 1.00, 1.30);
    int sum0 = 0;
    for (const auto& [ts, d] : e0) sum0 += d;
    const double dur0 = e0.empty() ? 999.0 : (e0.back().first - e0.front().first);

    check(engine.getTelemetry(1.55).idleStopped, "1a. Idle >= 0.5s resets speed estimate");
    check(a0 == InputAction::Intercepted && e0.size() >= 3 && sum0 == -120 && dur0 < 0.12,
          "1b. Always-on crisp high-FPS interpolation finishes rapidly with exact -120 conservation");
}

// 2. Pure Weber-Fechner logarithmic curve + 0 and +inf boundaries
void testPureLogarithmicCurve() {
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

    ScrollConfig cfgZero = cfg;
    cfgZero.logRefSpeed = 0.0;
    ScrollConfig cfgInf = cfg;
    cfgInf.logRefSpeed = std::numeric_limits<double>::infinity();
    check(ScrollEngine::computeSilkiness(1.0, cfgZero) == 1.0 &&
          ScrollEngine::computeSilkiness(50.0, cfgInf) == 0.0,
          "2b. logRefSpeed=0 gives 100% silkiness and logRefSpeed=+inf gives 0% silkiness");
}

// 3. Exact same-direction displacement conservation over 80-tick jittered free-spin sequence
void testSameDirectionConservation() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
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
          "3. Exact same-direction displacement conservation over 80-tick jittered free-spin sequence");
}

// 4. Velocity-aligned steady fast scrolling at 120Hz
void testVelocityAlignedHighSpeed() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    cfg.logRefSpeed = 7.0;
    cfg.minTauMs = 20.0;
    cfg.maxTauMs = 100.0;
    ScrollEngine engine(cfg);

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

    std::cout << "   [INFO] Steady 15Hz (1.0s): emitted=" << emittedDuringSteady
              << " units (expected ~1800), frames=" << steadyFrames << " (target ~120)\n";

    check(std::abs(emittedDuringSteady - 1800) < 120 && steadyFrames >= 100 && steadyFrames <= 135,
          "4. High-speed continuous integrator aligns smoothly to velocity at steady 120Hz");
}

// 5. Reversal responsiveness & rapid oscillation zero-drift
void testDirectionReversalAndOscillation() {
    ScrollConfig cfg;
    cfg.targetFps = 120;
    ScrollEngine engine(cfg);

    double t = 1.00;
    for (int i = 0; i < 3; ++i) {
        engine.onWheelEvent(-120, t, false);
        const double endT = t + 0.04;
        while (t < endT) {
            PollResult r = engine.poll(t);
            if (!r.hasPending || r.nextFireTimeSec >= endT) break;
            t = r.nextFireTimeSec;
        }
        t = endT;
    }
    check(engine.getTelemetry(t).pendingDelta < -60,
          "5a. Fast downward scroll accumulates pending displacement");

    const uint64_t genBefore = engine.currentGeneration();
    auto aRev1 = engine.onWheelEvent(+120, t, false);
    const int revEmit = engine.poll(t).emitDelta;
    check(aRev1 == InputAction::Intercepted && revEmit >= 60 && engine.currentGeneration() > genBefore,
          "5b. Reversal from fast coast immediately halts old direction & emits strong instant upward response");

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
    check(netOut == 0, "5c. Repeated rapid down/up oscillation preserves exact net-zero displacement");
}

// 6. Emit refund on failed delivery & pre-parsed excluded process hash set
void testRefundAndExclusionSet() {
    ScrollConfig cfg;
    cfg.excludedProcesses = " CS2.EXE , blender.exe , mstsc.exe ";
    ScrollEngine engine(cfg);

    check(engine.hasExcludedProcesses() &&
          engine.isProcessExcluded("cs2.exe") &&
          engine.isProcessExcluded("blender.exe") &&
          !engine.isProcessExcluded("chrome.exe"),
          "6a. Pre-parsed excluded process unordered_set matches case-insensitively");

    engine.onWheelEvent(-120, 1.00, false);
    PollResult r = engine.poll(1.00);
    const int afterPoll = engine.getTelemetry(1.00).pendingDelta;
    engine.refundEmitIfCurrent(r.emitDelta, r.generation);
    const int afterRefund = engine.getTelemetry(1.00).pendingDelta;
    check(afterRefund == afterPoll + r.emitDelta && afterRefund == -120,
          "6b. refundEmitIfCurrent restores undelivered emitDelta when generation matches");
}

// 7. Touchpad / hardware micro-steps & Ctrl+Wheel auto-bypass + INI roundtrip (including inf)
void testBypassAndConfigPersistence() {
    ScrollConfig cfg;
    cfg.autoBypassPrecision = true;
    cfg.bypassWithCtrl = true;
    ScrollEngine engine(cfg);

    engine.onWheelEvent(-120, 1.00, false);
    engine.onWheelEvent(-120, 1.05, false);

    check(engine.onWheelEvent(-15, 1.06, false) == InputAction::PassThrough &&
          engine.onWheelEvent(24, 1.07, false) == InputAction::PassThrough &&
          engine.onWheelEvent(-120, 1.08, true) == InputAction::PassThrough,
          "7a. Precision touchpad / Hi-Res wheel & Ctrl+Wheel auto-bypass");

    const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"smoothwheel_test_cfg.ini";
    ScrollConfig outCfg;
    outCfg.logRefSpeed = std::numeric_limits<double>::infinity();
    outCfg.curveExponent = 1.45;
    outCfg.excludedProcesses = "cs2.exe,blender.exe";
    saveConfig(outCfg, tmpIni);

    ScrollConfig inCfg;
    const bool loaded = loadConfig(inCfg, tmpIni);
    std::error_code ec;
    std::filesystem::remove(tmpIni, ec);

    check(loaded && std::isinf(inCfg.logRefSpeed) &&
          std::abs(inCfg.curveExponent - 1.45) < 1e-6 &&
          inCfg.excludedProcesses == "cs2.exe,blender.exe",
          "7b. Config INI save/load preserves inf logRefSpeed, curveExponent & excludedProcesses");
}

// 8. Base speed multiplier & direction inversion (natural scrolling)
void testSpeedMultiplierAndReverse() {
    ScrollConfig cfg;
    cfg.speedMultiplier = 2.0;
    cfg.reverseDirection = true;
    ScrollEngine engine(cfg);

    engine.onWheelEvent(-120, 1.00, false);
    auto emitted = drainQueue(engine, 1.00, 1.50);
    int sum = 0;
    for (const auto& [ts, d] : emitted) sum += d;

    check(sum == +240, "8. Speed multiplier (2.0x) and reverse direction invert & scale displacement accurately");
}

} // namespace

int main() {
    testAlwaysInterpolatingAndIdleStop();
    testPureLogarithmicCurve();
    testSameDirectionConservation();
    testVelocityAlignedHighSpeed();
    testDirectionReversalAndOscillation();
    testRefundAndExclusionSet();
    testBypassAndConfigPersistence();
    testSpeedMultiplierAndReverse();

    std::cout << "\nSummary: " << g_passed << " passed, " << g_failed << " failed.\n";
    return (g_failed == 0) ? 0 : 1;
}
