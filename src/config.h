#pragma once

#include <filesystem>
#include <string>
#include <unordered_set>

namespace smoothwheel {

struct ScrollConfig {
    bool enabled = true;
    bool autoBypassPrecision = true; // Auto-bypass touchpads / Hi-Res wheels (|delta| % 120 != 0)
    bool bypassWithCtrl = true;      // Auto-bypass Ctrl+Wheel zoom
    bool reverseDirection = false;   // Invert mouse wheel direction (natural scrolling)

    double speedMultiplier = 1.0;    // Base scroll speed multiplier (0.20..5.00x)
    int targetFps = 120;             // Constant steady interpolation FPS (30..360 Hz)
    double logRefSpeed = 12.0;       // Log reference speed (0..+inf notches/s); 0 = always 100%, inf = always 0%
    double curveExponent = 1.0;      // Curve slope exponent (0.10..5.00): <1 steeper early, 1 pure log, >1 steeper late
    double minTauMs = 15.0;          // Min damping tau_min in ms (1..150)
    double maxTauMs = 100.0;         // Max damping tau_max in ms (10..500)

    // Comma-separated lowercase process names to auto-bypass (e.g. "notepad.exe,systemsettings.exe")
    std::string excludedProcesses = "notepad.exe,systemsettings.exe";

    void clamp();
    std::unordered_set<std::string> buildExcludedProcessSet() const;
};

bool saveConfig(const ScrollConfig& cfg, const std::filesystem::path& filePath);
bool loadConfig(ScrollConfig& cfg, const std::filesystem::path& filePath);

} // namespace smoothwheel
