#include "config.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

namespace smoothwheel {

void ScrollConfig::clamp() {
    speedMultiplier = std::clamp(speedMultiplier, 0.20, 5.00);
    targetFps = std::clamp(targetFps, 30, 360);
    if (std::isnan(logRefSpeed) || logRefSpeed < 0.0) {
        logRefSpeed = 0.0;
    } else if (std::isinf(logRefSpeed)) {
        logRefSpeed = std::numeric_limits<double>::infinity();
    }
    curveExponent = std::clamp(curveExponent, 0.10, 5.00);
    minTauMs = std::clamp(minTauMs, 1.0, 150.0);
    maxTauMs = std::clamp(maxTauMs, minTauMs, 500.0);
}

std::unordered_set<std::string> ScrollConfig::buildExcludedProcessSet() const {
    std::unordered_set<std::string> set;
    std::stringstream ss(excludedProcesses);
    std::string item;
    while (std::getline(ss, item, ',')) {
        const auto b = item.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        const auto e = item.find_last_not_of(" \t\r\n");
        std::string clean = item.substr(b, e - b + 1);
        for (char& ch : clean) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (!clean.empty()) {
            set.insert(std::move(clean));
        }
    }
    return set;
}

bool saveConfig(const ScrollConfig& cfg, const std::filesystem::path& filePath) {
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    out << "[SmoothWheel]\n";
    out << "enabled=" << (cfg.enabled ? 1 : 0) << "\n";
    out << "autoBypassPrecision=" << (cfg.autoBypassPrecision ? 1 : 0) << "\n";
    out << "bypassWithCtrl=" << (cfg.bypassWithCtrl ? 1 : 0) << "\n";
    out << "reverseDirection=" << (cfg.reverseDirection ? 1 : 0) << "\n";
    out << "speedMultiplier=" << cfg.speedMultiplier << "\n";
    out << "targetFps=" << cfg.targetFps << "\n";
    if (std::isinf(cfg.logRefSpeed)) {
        out << "logRefSpeed=inf\n";
    } else {
        out << "logRefSpeed=" << cfg.logRefSpeed << "\n";
    }
    out << "curveExponent=" << cfg.curveExponent << "\n";
    out << "minTauMs=" << cfg.minTauMs << "\n";
    out << "maxTauMs=" << cfg.maxTauMs << "\n";
    out << "excludedProcesses=" << cfg.excludedProcesses << "\n";
    return out.good();
}

static std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool loadConfig(ScrollConfig& cfg, const std::filesystem::path& filePath) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '[' || line[0] == '#' || line[0] == ';') {
            continue;
        }
        const auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        const std::string key = trim(line.substr(0, pos));
        const std::string val = trim(line.substr(pos + 1));

        try {
            if (key == "enabled") cfg.enabled = (std::stoi(val) != 0);
            else if (key == "autoBypassPrecision") cfg.autoBypassPrecision = (std::stoi(val) != 0);
            else if (key == "bypassWithCtrl") cfg.bypassWithCtrl = (std::stoi(val) != 0);
            else if (key == "reverseDirection") cfg.reverseDirection = (std::stoi(val) != 0);
            else if (key == "speedMultiplier") cfg.speedMultiplier = std::stod(val);
            else if (key == "targetFps") cfg.targetFps = std::stoi(val);
            else if (key == "logRefSpeed" || key == "kneeSpeed") {
                if (val == "inf" || val == "INF" || val == "+inf") {
                    cfg.logRefSpeed = std::numeric_limits<double>::infinity();
                } else {
                    cfg.logRefSpeed = std::stod(val);
                }
            }
            else if (key == "curveExponent" || key == "kneeSteepness") cfg.curveExponent = std::stod(val);
            else if (key == "minTauMs" || key == "crispTauMs") cfg.minTauMs = std::stod(val);
            else if (key == "maxTauMs" || key == "silkyTauMs") cfg.maxTauMs = std::stod(val);
            else if (key == "excludedProcesses") cfg.excludedProcesses = val;
        } catch (...) {
            // Ignore malformed or legacy entries
        }
    }
    cfg.clamp();
    return true;
}

} // namespace smoothwheel
