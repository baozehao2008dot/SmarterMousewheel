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
    targetFps = std::clamp(targetFps, 30, 360);
    if (std::isnan(kneeSpeed) || kneeSpeed < 0.0) {
        kneeSpeed = 0.0;
    } else if (std::isinf(kneeSpeed)) {
        kneeSpeed = std::numeric_limits<double>::infinity();
    }
    kneeSteepness = std::clamp(kneeSteepness, 0.10, 5.00);
    crispTauMs = std::clamp(crispTauMs, 1.0, 150.0);
    silkyTauMs = std::clamp(silkyTauMs, crispTauMs, 500.0);
}

std::vector<std::string> ScrollConfig::parsedExcludedProcesses() const {
    std::vector<std::string> list;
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
            list.push_back(std::move(clean));
        }
    }
    return list;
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
    out << "enableLearning=" << (cfg.enableLearning ? 1 : 0) << "\n";
    out << "targetFps=" << cfg.targetFps << "\n";
    if (std::isinf(cfg.kneeSpeed)) {
        out << "kneeSpeed=inf\n";
    } else {
        out << "kneeSpeed=" << cfg.kneeSpeed << "\n";
    }
    out << "kneeSteepness=" << cfg.kneeSteepness << "\n";
    out << "crispTauMs=" << cfg.crispTauMs << "\n";
    out << "silkyTauMs=" << cfg.silkyTauMs << "\n";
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
            else if (key == "enableLearning") cfg.enableLearning = (std::stoi(val) != 0);
            else if (key == "targetFps") cfg.targetFps = std::stoi(val);
            else if (key == "kneeSpeed") {
                if (val == "inf" || val == "INF" || val == "+inf") {
                    cfg.kneeSpeed = std::numeric_limits<double>::infinity();
                } else {
                    cfg.kneeSpeed = std::stod(val);
                }
            }
            else if (key == "kneeSteepness") cfg.kneeSteepness = std::stod(val);
            else if (key == "crispTauMs") cfg.crispTauMs = std::stod(val);
            else if (key == "silkyTauMs") cfg.silkyTauMs = std::stod(val);
            else if (key == "excludedProcesses") cfg.excludedProcesses = val;
        } catch (...) {
            // Ignore malformed or legacy entries
        }
    }
    cfg.clamp();
    return true;
}

} // namespace smoothwheel
