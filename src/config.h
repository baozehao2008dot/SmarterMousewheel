#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace smoothwheel {

struct ScrollConfig {
    bool enabled = true;
    bool autoBypassPrecision = true; // Auto-bypass touchpads / Hi-Res wheels (|delta| % 120 != 0)
    bool bypassWithCtrl = true;      // Auto-bypass Ctrl+Wheel zoom
    bool enableLearning = true;      // Enable Online NLMS + Tiny GRU timing predictor

    int targetFps = 120;             // Constant steady interpolation FPS (30..360 Hz)
    double kneeSpeed = 12.0;         // Log reference speed (0..+inf notches/s); 0 = always 100%, inf = always 0%
    double kneeSteepness = 1.0;      // Curve slope exponent (0.10..5.00): <1 steeper early, 1 pure log, >1 steeper late
    double crispTauMs = 15.0;        // Min damping tau_min in ms (1..150)
    double silkyTauMs = 100.0;       // Max damping tau_max in ms (10..500)

    // Comma-separated lowercase process names to auto-bypass (e.g. "cs2.exe,blender.exe")
    std::string excludedProcesses;

    void clamp();
    std::vector<std::string> parsedExcludedProcesses() const;
};

bool saveConfig(const ScrollConfig& cfg, const std::filesystem::path& filePath);
bool loadConfig(ScrollConfig& cfg, const std::filesystem::path& filePath);

} // namespace smoothwheel
