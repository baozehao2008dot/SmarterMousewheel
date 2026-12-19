#pragma once

#include <filesystem>

namespace smoothwheel {

struct ScrollConfig {
    bool enabled = true;
    bool autoBypassPrecision = true; // Auto-bypass touchpads / Hi-Res wheels (|delta| % 120 != 0)
    bool bypassWithCtrl = true;      // Auto-bypass Ctrl+Wheel zoom
    bool enableLearning = true;      // Enable Online NLMS + Tiny GRU timing predictor

    int targetFps = 120;             // Constant steady interpolation FPS (60..240 Hz)
    double kneeSpeed = 12.0;         // Log reference speed (notches/s); full 100% at ~3x this (4..25)
    double kneeSteepness = 1.0;      // Curve slope exponent (0.40..2.50): <1 steeper early, 1 pure log, >1 steeper late
    double crispTauMs = 15.0;        // Min damping tau_min in ms (10..40)
    double silkyTauMs = 100.0;       // Max damping tau_max in ms (40..180)

    void clamp();
};

bool saveConfig(const ScrollConfig& cfg, const std::filesystem::path& filePath);
bool loadConfig(ScrollConfig& cfg, const std::filesystem::path& filePath);

} // namespace smoothwheel
