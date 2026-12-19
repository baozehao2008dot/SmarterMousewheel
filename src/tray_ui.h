#pragma once

#include "config.h"

#include <cstdint>
#include <filesystem>
#include <windows.h>
#include <shellapi.h>

namespace smoothwheel {

class ScrollEngine;

class TrayUI {
public:
    TrayUI(HINSTANCE hInstance,
           ScrollEngine& engine,
           const std::filesystem::path& configPath,
           const std::filesystem::path& modelPath);
    ~TrayUI();

    bool create(bool showInitially = true);
    void showSettings();
    void hideSettings();

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void createControls();
    void syncControlsFromConfig();
    void updateValueLabels(const ScrollConfig& cfg);
    void applyControlsToEngine(bool fromSliderDrag = false);
    void applyEditBoxToEngine(int editId);
    void applyExcludedProcessesFromUi();
    void exportConfigDialog();
    void importConfigDialog();
    void nudgeSlider(HWND sld, int delta);
    static LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
    void refreshTelemetry();
    void updateTrayIcon();
    void showTrayContextMenu();
    bool isAutoStartEnabled() const;
    void setAutoStartEnabled(bool enable);
    HICON createStatusIcon(bool active) const;
    int scaleDpi(int px) const;

    HINSTANCE hInstance_ = nullptr;
    ScrollEngine& engine_;
    std::filesystem::path configPath_;
    std::filesystem::path modelPath_;

    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    HFONT boldFont_ = nullptr;
    HICON iconActive_ = nullptr;
    HICON iconPaused_ = nullptr;
    NOTIFYICONDATAW nid_{};
    bool trayAdded_ = false;
    int dpi_ = 96;
    bool updatingControls_ = false;
    uint64_t lastSavedSamples_ = 0;

    // Controls
    HWND chkEnabled_ = nullptr;
    HWND chkAutoBypass_ = nullptr;
    HWND chkBypassCtrl_ = nullptr;
    HWND chkEnableLearning_ = nullptr;
    HWND chkAutoStart_ = nullptr;

    HWND sldTargetFps_ = nullptr;
    HWND edtTargetFps_ = nullptr;
    HWND sldKneeSpeed_ = nullptr;
    HWND edtKneeSpeed_ = nullptr;
    HWND sldSteepness_ = nullptr;
    HWND edtSteepness_ = nullptr;
    HWND sldCrispTau_ = nullptr;
    HWND edtCrispTau_ = nullptr;
    HWND sldSilkyTau_ = nullptr;
    HWND edtSilkyTau_ = nullptr;

    HWND edtExcluded_ = nullptr;

    HWND lblTelemetry1_ = nullptr;
    HWND lblTelemetry2_ = nullptr;
    HWND lblTelemetry3_ = nullptr;
};

} // namespace smoothwheel
