#include "tray_ui.h"
#include "mouse_hook.h"
#include "scroll_engine.h"

#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <commdlg.h>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <limits>
#include <string>

namespace smoothwheel {

namespace {

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT_PTR kTimerTelemetryId = 1;
constexpr UINT_PTR kTimerAutosaveId = 2;

constexpr int ID_CHK_ENABLED = 101;
constexpr int ID_CHK_AUTOBYPASS = 102;
constexpr int ID_CHK_BYPASSCTRL = 103;
constexpr int ID_CHK_LEARNING = 104;
constexpr int ID_CHK_AUTOSTART = 105;

constexpr int ID_SLD_TARGETFPS = 201;
constexpr int ID_SLD_KNEESPEED = 202;
constexpr int ID_SLD_STEEPNESS = 203;
constexpr int ID_SLD_CRISPTAU = 204;
constexpr int ID_SLD_SILKYTAU = 205;

constexpr int ID_DEC_TARGETFPS = 211;
constexpr int ID_INC_TARGETFPS = 212;
constexpr int ID_DEC_KNEESPEED = 213;
constexpr int ID_INC_KNEESPEED = 214;
constexpr int ID_DEC_STEEPNESS = 215;
constexpr int ID_INC_STEEPNESS = 216;
constexpr int ID_DEC_CRISPTAU = 217;
constexpr int ID_INC_CRISPTAU = 218;
constexpr int ID_DEC_SILKYTAU = 219;
constexpr int ID_INC_SILKYTAU = 220;

constexpr int ID_EDT_TARGETFPS = 231;
constexpr int ID_EDT_KNEESPEED = 232;
constexpr int ID_EDT_STEEPNESS = 233;
constexpr int ID_EDT_CRISPTAU = 234;
constexpr int ID_EDT_SILKYTAU = 235;
constexpr int ID_EDT_EXCLUDED = 236;

constexpr int ID_BTN_EXPORT_CFG = 251;
constexpr int ID_BTN_IMPORT_CFG = 252;
constexpr int ID_BTN_BLIND_A = 253;
constexpr int ID_BTN_BLIND_B = 254;
constexpr int ID_BTN_BLIND_REVEAL = 255;

constexpr int ID_BTN_RESET_MODEL = 301;
constexpr int ID_BTN_RESET_CFG = 302;
constexpr int ID_BTN_HIDE = 303;
constexpr int ID_BTN_EXIT = 304;

constexpr int ID_MENU_TOGGLE = 401;
constexpr int ID_MENU_SETTINGS = 402;
constexpr int ID_MENU_RESET_MODEL = 403;
constexpr int ID_MENU_EXIT = 404;

constexpr wchar_t kWindowClassName[] = L"SmoothWheelSettingsWnd";
constexpr wchar_t kRunRegKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunRegValue[] = L"SmoothWheel";

// Non-linear 0..100 slider <-> 0..+inf logRefSpeed mapping
// Wide sweet-spot around 4..28 notches/s in the middle (pos 30..65)
double sliderPosToLogRefSpeed(int pos) {
    if (pos <= 0) return 0.0;
    if (pos >= 100) return std::numeric_limits<double>::infinity();
    const double t = static_cast<double>(pos) / 100.0;
    return 12.0 * std::pow(t / (1.0 - t), 1.35);
}

int logRefSpeedToSliderPos(double speed) {
    if (std::isnan(speed) || speed <= 0.0) return 0;
    if (std::isinf(speed)) return 100;
    const double ratio = std::pow(12.0 / speed, 1.0 / 1.35);
    const double t = 1.0 / (1.0 + ratio);
    return std::clamp(static_cast<int>(std::llround(t * 100.0)), 1, 99);
}

int getWindowDpiSafe(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        auto fn = reinterpret_cast<GetDpiForWindowFn>(reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForWindow")));
        if (fn && hwnd) {
            UINT d = fn(hwnd);
            if (d >= 96) return static_cast<int>(d);
        }
    }
    HDC hdc = GetDC(hwnd);
    int d = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    return (d >= 96) ? d : 96;
}

} // namespace

TrayUI::TrayUI(HINSTANCE hInstance,
               ScrollEngine& engine,
               const std::filesystem::path& configPath,
               const std::filesystem::path& modelPath)
    : hInstance_(hInstance),
      engine_(engine),
      configPath_(configPath),
      modelPath_(modelPath) {}

TrayUI::~TrayUI() {
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        trayAdded_ = false;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    if (boldFont_) {
        DeleteObject(boldFont_);
        boldFont_ = nullptr;
    }
    if (iconActive_) {
        DestroyIcon(iconActive_);
        iconActive_ = nullptr;
    }
    if (iconPaused_) {
        DestroyIcon(iconPaused_);
        iconPaused_ = nullptr;
    }
}

int TrayUI::scaleDpi(int px) const {
    return MulDiv(px, dpi_, 96);
}

HICON TrayUI::createStatusIcon(bool active) const {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!colorBmp || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* pixels = static_cast<uint32_t*>(bits);
    const uint32_t bgColor = active ? 0xFF16A34Au : 0xFF6B7280u; // Green active / Gray paused
    const uint32_t rimColor = active ? 0xFF15803Du : 0xFF4B5563u;
    const uint32_t wheelColor = 0xFFFFFFFFu;

    const float cx = (kSize - 1) * 0.5f;
    const float cy = (kSize - 1) * 0.5f;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const float dx = x - cx;
            const float dy = y - cy;
            const float r2 = dx * dx + dy * dy;
            uint32_t col = 0x00000000u;
            if (r2 <= 14.5f * 14.5f) {
                col = (r2 >= 12.2f * 12.2f) ? rimColor : bgColor;
                // Draw a crisp mouse scroll wheel capsule in the center
                if (std::abs(dx) <= 3.0f && std::abs(dy) <= 7.0f) {
                    col = wheelColor;
                }
            }
            pixels[y * kSize + x] = col;
        }
    }

    HBITMAP maskBmp = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = maskBmp;
    ii.hbmColor = colorBmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(maskBmp);
    DeleteObject(colorBmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

bool TrayUI::create(bool showInitially) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    iconActive_ = createStatusIcon(true);
    iconPaused_ = createStatusIcon(false);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInstance_;
    wc.hIcon = iconActive_;
    wc.hIconSm = iconActive_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClassName;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kWindowClassName,
        L"SmoothWheel — 自适应滚轮插帧设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 480, 460,
        nullptr, nullptr, hInstance_, this);
    if (!hwnd_) return false;

    dpi_ = getWindowDpiSafe(hwnd_);
    const int winW = scaleDpi(545);
    const int winH = scaleDpi(615);
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int posX = workArea.right - winW - scaleDpi(24);
    const int posY = workArea.bottom - winH - scaleDpi(24);
    SetWindowPos(hwnd_, nullptr, posX, posY, winW, winH, SWP_NOZORDER);

    font_ = CreateFontW(
        -scaleDpi(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    boldFont_ = CreateFontW(
        -scaleDpi(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

    createControls();
    syncControlsFromConfig();

    // Add system tray icon
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = WM_TRAYICON;
    updateTrayIcon();
    trayAdded_ = (Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE);

    SetTimer(hwnd_, kTimerTelemetryId, 100, nullptr);
    SetTimer(hwnd_, kTimerAutosaveId, 60000, nullptr);
    lastSavedSamples_ = engine_.getTelemetry().predictor.sampleCount;

    if (showInitially) {
        showSettings();
    }
    return true;
}

void TrayUI::createControls() {
    auto s = [this](int px) { return scaleDpi(px); };
    auto setFont = [this](HWND ctrl, bool bold = false) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : font_), TRUE);
    };

    int y = s(12);
    const int x = s(16);
    const int fullW = s(496);

    // Checkboxes
    chkEnabled_ = CreateWindowExW(0, L"BUTTON", L"启用全局滚轮插帧接管",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, x, y, fullW, s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_CHK_ENABLED), hInstance_, nullptr);
    setFont(chkEnabled_, true);
    y += s(26);

    chkAutoBypass_ = CreateWindowExW(0, L"BUTTON", L"自动放行触控板 / 硬件高分辨率微步 (非 120 整数倍)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, x, y, fullW, s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_CHK_AUTOBYPASS), hInstance_, nullptr);
    setFont(chkAutoBypass_);
    y += s(24);

    chkBypassCtrl_ = CreateWindowExW(0, L"BUTTON", L"按住 Ctrl 缩放时自动放行",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, x, y, fullW, s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_CHK_BYPASSCTRL), hInstance_, nullptr);
    setFont(chkBypassCtrl_);
    y += s(24);

    chkEnableLearning_ = CreateWindowExW(0, L"BUTTON", L"启用在线学习模型 (NLMS + 持续隐状态 GRU 预测速度)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, x, y, fullW, s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_CHK_LEARNING), hInstance_, nullptr);
    setFont(chkEnableLearning_);
    y += s(24);

    chkAutoStart_ = CreateWindowExW(0, L"BUTTON", L"开机自动启动 (静默运行在系统托盘)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, x, y, fullW, s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_CHK_AUTOSTART), hInstance_, nullptr);
    setFont(chkAutoStart_);
    y += s(28);

    // Config profile row: Default + Import / Export custom config
    HWND lblPreset = CreateWindowExW(0, L"STATIC", L"配置管理:", WS_CHILD | WS_VISIBLE,
        x, y + s(4), s(96), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblPreset, true);

    const int pBtnW = s(126);
    const int pBtnH = s(24);
    HWND bDefault = CreateWindowExW(0, L"BUTTON", L"恢复默认", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_RESET_CFG), hInstance_, nullptr);
    setFont(bDefault);
    HWND bImport = CreateWindowExW(0, L"BUTTON", L"导入配置...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100) + pBtnW + s(8), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_IMPORT_CFG), hInstance_, nullptr);
    setFont(bImport);
    HWND bExport = CreateWindowExW(0, L"BUTTON", L"导出配置...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100) + 2 * (pBtnW + s(8)), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_EXPORT_CFG), hInstance_, nullptr);
    setFont(bExport);
    y += s(30);

    // EMA vs GRU A/B blind test row
    HWND lblBlind = CreateWindowExW(0, L"STATIC", L"EMA/GRU盲测:", WS_CHILD | WS_VISIBLE,
        x, y + s(4), s(96), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblBlind, true);

    HWND bBlindA = CreateWindowExW(0, L"BUTTON", L"盲测方案 A", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_BLIND_A), hInstance_, nullptr);
    setFont(bBlindA);
    HWND bBlindB = CreateWindowExW(0, L"BUTTON", L"盲测方案 B", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100) + pBtnW + s(8), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_BLIND_B), hInstance_, nullptr);
    setFont(bBlindB);
    HWND bReveal = CreateWindowExW(0, L"BUTTON", L"揭晓 A/B 答案", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x + s(100) + 2 * (pBtnW + s(8)), y, pBtnW, pBtnH, hwnd_, reinterpret_cast<HMENU>(ID_BTN_BLIND_REVEAL), hInstance_, nullptr);
    setFont(bReveal);
    y += s(32);

    // High-precision sliders with - / + fine-nudge buttons AND direct editable numeric boxes
    auto addSliderRow = [&](const wchar_t* title, const wchar_t* unit,
                            int sldId, int decId, int incId, int edtId,
                            int minVal, int maxVal, int pageSize, HWND& sldOut, HWND& edtOut) {
        HWND lbl = CreateWindowExW(0, L"STATIC", title, WS_CHILD | WS_VISIBLE,
            x, y + s(4), s(140), s(20), hwnd_, nullptr, hInstance_, nullptr);
        setFont(lbl);

        HWND btnDec = CreateWindowExW(0, L"BUTTON", L"-", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            x + s(142), y + s(1), s(22), s(22), hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(decId)), hInstance_, nullptr);
        setFont(btnDec, true);

        sldOut = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
            WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
            x + s(166), y, s(196), s(26), hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(sldId)), hInstance_, nullptr);
        SendMessageW(sldOut, TBM_SETRANGEMIN, FALSE, minVal);
        SendMessageW(sldOut, TBM_SETRANGEMAX, TRUE, maxVal);
        SendMessageW(sldOut, TBM_SETLINESIZE, 0, 1);
        SendMessageW(sldOut, TBM_SETPAGESIZE, 0, pageSize);

        HWND btnInc = CreateWindowExW(0, L"BUTTON", L"+", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            x + s(364), y + s(1), s(22), s(22), hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(incId)), hInstance_, nullptr);
        setFont(btnInc, true);

        edtOut = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_RIGHT | ES_AUTOHSCROLL,
            x + s(390), y + s(1), s(66), s(22), hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(edtId)), hInstance_, nullptr);
        setFont(edtOut, true);
        SetWindowSubclass(edtOut, editSubclassProc, static_cast<UINT_PTR>(edtId), reinterpret_cast<DWORD_PTR>(this));

        HWND lblUnit = CreateWindowExW(0, L"STATIC", unit, WS_CHILD | WS_VISIBLE,
            x + s(460), y + s(4), s(36), s(20), hwnd_, nullptr, hInstance_, nullptr);
        setFont(lblUnit);
        y += s(32);
    };

    // Wide-range, exact 1-unit resolution sliders + direct input boxes
    addSliderRow(L"目标插帧帧率:", L"Hz", ID_SLD_TARGETFPS, ID_DEC_TARGETFPS, ID_INC_TARGETFPS, ID_EDT_TARGETFPS, 30, 360, 10, sldTargetFps_, edtTargetFps_);
    addSliderRow(L"对数参考速度:", L"格/s", ID_SLD_KNEESPEED, ID_DEC_KNEESPEED, ID_INC_KNEESPEED, ID_EDT_KNEESPEED, 0, 100, 5, sldLogRefSpeed_, edtLogRefSpeed_);
    addSliderRow(L"曲线斜率指数:", L"", ID_SLD_STEEPNESS, ID_DEC_STEEPNESS, ID_INC_STEEPNESS, ID_EDT_STEEPNESS, 2, 100, 5, sldCurveExp_, edtCurveExp_);
    addSliderRow(L"最小阻尼 τ_min:", L"ms", ID_SLD_CRISPTAU, ID_DEC_CRISPTAU, ID_INC_CRISPTAU, ID_EDT_CRISPTAU, 1, 150, 5, sldMinTau_, edtMinTau_);
    addSliderRow(L"最大阻尼 τ_max:", L"ms", ID_SLD_SILKYTAU, ID_DEC_SILKYTAU, ID_INC_SILKYTAU, ID_EDT_SILKYTAU, 10, 500, 10, sldMaxTau_, edtMaxTau_);

    // Excluded processes row (for games / CAD / remote desktop)
    HWND lblExcl = CreateWindowExW(0, L"STATIC", L"排除进程 (逗号分隔):", WS_CHILD | WS_VISIBLE,
        x, y + s(4), s(140), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblExcl);
    edtExcluded_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        x + s(142), y + s(1), fullW - s(142), s(22), hwnd_,
        reinterpret_cast<HMENU>(ID_EDT_EXCLUDED), hInstance_, nullptr);
    setFont(edtExcluded_);
    SetWindowSubclass(edtExcluded_, editSubclassProc, static_cast<UINT_PTR>(ID_EDT_EXCLUDED), reinterpret_cast<DWORD_PTR>(this));
    y += s(32);

    y += s(4);

    // Live Telemetry Group
    HWND grp = CreateWindowExW(0, L"BUTTON", L"实时遥测与在线模型状态",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX, x, y, fullW, s(96), hwnd_, nullptr, hInstance_, nullptr);
    setFont(grp, true);

    lblTelemetry1_ = CreateWindowExW(0, L"STATIC", L"状态: 待机",
        WS_CHILD | WS_VISIBLE, x + s(12), y + s(22), fullW - s(24), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblTelemetry1_);

    lblTelemetry2_ = CreateWindowExW(0, L"STATIC", L"总帧率: -- Hz | 等分数 M: 1 | 单步: 120",
        WS_CHILD | WS_VISIBLE, x + s(12), y + s(44), fullW - s(24), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblTelemetry2_);

    lblTelemetry3_ = CreateWindowExW(0, L"STATIC", L"预测下步: -- ms | MAE: -- ms | GRU权重: 0%",
        WS_CHILD | WS_VISIBLE, x + s(12), y + s(66), fullW - s(24), s(20), hwnd_, nullptr, hInstance_, nullptr);
    setFont(lblTelemetry3_);

    y += s(108);

    // Action buttons (clean 3-button bottom row)
    const int btnW = s(160);
    const int btnH = s(28);
    const int gap = s(8);

    HWND bResetModel = CreateWindowExW(0, L"BUTTON", L"重置学习模型",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, x, y, btnW, btnH, hwnd_,
        reinterpret_cast<HMENU>(ID_BTN_RESET_MODEL), hInstance_, nullptr);
    setFont(bResetModel);

    HWND bHide = CreateWindowExW(0, L"BUTTON", L"隐藏到托盘",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, x + (btnW + gap), y, btnW, btnH, hwnd_,
        reinterpret_cast<HMENU>(ID_BTN_HIDE), hInstance_, nullptr);
    setFont(bHide);

    HWND bExit = CreateWindowExW(0, L"BUTTON", L"退出程序",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, x + 2 * (btnW + gap), y, btnW, btnH, hwnd_,
        reinterpret_cast<HMENU>(ID_BTN_EXIT), hInstance_, nullptr);
    setFont(bExit);
}

LRESULT CALLBACK TrayUI::editSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                          UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        auto* self = reinterpret_cast<TrayUI*>(dwRefData);
        if (self) {
            if (static_cast<int>(uIdSubclass) == ID_EDT_EXCLUDED) {
                self->applyExcludedProcessesFromUi();
            } else {
                self->applyEditBoxToEngine(static_cast<int>(uIdSubclass));
            }
            SetFocus(self->hwnd_); // Commit cleanly without system beep
        }
        return 0;
    }
    if (msg == WM_CHAR && wParam == VK_RETURN) {
        return 0; // Suppress default beep on Enter in single-line EDIT
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void TrayUI::updateValueLabels(const ScrollConfig& cfg) {
    updatingControls_ = true;
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%d", cfg.targetFps);
    SetWindowTextW(edtTargetFps_, buf);

    if (std::isinf(cfg.logRefSpeed)) {
        SetWindowTextW(edtLogRefSpeed_, L"∞");
    } else if (cfg.logRefSpeed <= 0.0) {
        SetWindowTextW(edtLogRefSpeed_, L"0");
    } else if (cfg.logRefSpeed >= 100.0) {
        std::swprintf(buf, 64, L"%.0f", cfg.logRefSpeed);
        SetWindowTextW(edtLogRefSpeed_, buf);
    } else {
        std::swprintf(buf, 64, L"%.1f", cfg.logRefSpeed);
        SetWindowTextW(edtLogRefSpeed_, buf);
    }

    std::swprintf(buf, 64, L"%.2f", cfg.curveExponent);
    SetWindowTextW(edtCurveExp_, buf);

    std::swprintf(buf, 64, L"%.0f", cfg.minTauMs);
    SetWindowTextW(edtMinTau_, buf);

    std::swprintf(buf, 64, L"%.0f", cfg.maxTauMs);
    SetWindowTextW(edtMaxTau_, buf);
    updatingControls_ = false;
}

void TrayUI::applyEditBoxToEngine(int editId) {
    if (updatingControls_) return;

    HWND edt = nullptr;
    switch (editId) {
    case ID_EDT_TARGETFPS: edt = edtTargetFps_; break;
    case ID_EDT_KNEESPEED: edt = edtLogRefSpeed_; break;
    case ID_EDT_STEEPNESS: edt = edtCurveExp_; break;
    case ID_EDT_CRISPTAU:  edt = edtMinTau_; break;
    case ID_EDT_SILKYTAU:  edt = edtMaxTau_; break;
    default: return;
    }

    wchar_t buf[64]{};
    GetWindowTextW(edt, buf, 63);
    std::wstring s(buf);
    // Trim whitespace
    const auto b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) {
        syncControlsFromConfig();
        return;
    }
    const auto e = s.find_last_not_of(L" \t\r\n");
    s = s.substr(b, e - b + 1);

    ScrollConfig cfg = engine_.getConfig();
    try {
        if (editId == ID_EDT_KNEESPEED &&
            (s == L"∞" || s == L"inf" || s == L"INF" || s == L"+inf" || s == L"Inf")) {
            cfg.logRefSpeed = std::numeric_limits<double>::infinity();
        } else {
            const double v = std::stod(s);
            switch (editId) {
            case ID_EDT_TARGETFPS: cfg.targetFps = static_cast<int>(std::llround(v)); break;
            case ID_EDT_KNEESPEED: cfg.logRefSpeed = v; break;
            case ID_EDT_STEEPNESS: cfg.curveExponent = v; break;
            case ID_EDT_CRISPTAU:  cfg.minTauMs = v; break;
            case ID_EDT_SILKYTAU:  cfg.maxTauMs = v; break;
            default: break;
            }
        }
        cfg.clamp();
        engine_.setConfig(cfg);
        saveConfig(cfg, configPath_);
    } catch (...) {
        // Invalid text -> revert to current config cleanly
    }
    syncControlsFromConfig();
}

void TrayUI::applyExcludedProcessesFromUi() {
    if (updatingControls_) return;
    wchar_t buf[512]{};
    GetWindowTextW(edtExcluded_, buf, 511);
    std::string ascii;
    for (size_t i = 0; buf[i] != L'\0'; ++i) {
        if (buf[i] < 128) ascii.push_back(static_cast<char>(buf[i]));
    }
    ScrollConfig cfg = engine_.getConfig();
    cfg.excludedProcesses = ascii;
    engine_.setConfig(cfg);
    saveConfig(cfg, configPath_);
}

void TrayUI::exportConfigDialog() {
    wchar_t fileBuf[MAX_PATH * 2] = L"smoothwheel_custom.ini";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"INI 配置文件 (*.ini)\0*.ini\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
    ofn.lpstrDefExt = L"ini";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

    if (GetSaveFileNameW(&ofn)) {
        const bool ok = saveConfig(engine_.getConfig(), std::filesystem::path(fileBuf));
        MessageBoxW(hwnd_,
                    ok ? L"当前自定义配置已成功导出。" : L"导出配置失败，请检查目标路径权限。",
                    L"SmoothWheel", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONERROR));
    }
}

void TrayUI::importConfigDialog() {
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"INI 配置文件 (*.ini)\0*.ini\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn)) {
        ScrollConfig imported;
        if (loadConfig(imported, std::filesystem::path(fileBuf))) {
            engine_.setConfig(imported);
            saveConfig(imported, configPath_);
            syncControlsFromConfig();
            MessageBoxW(hwnd_, L"自定义配置已导入并立即生效。", L"SmoothWheel", MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(hwnd_, L"无法读取所选配置文件。", L"SmoothWheel", MB_OK | MB_ICONERROR);
        }
    }
}

void TrayUI::selectBlindArm(bool armA) {
    if (!blindTestActive_) {
        blindTestActive_ = true;
        // Randomize A/B assignment using high-res counter low bit
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        blindArmAIsGru_ = ((qpc.QuadPart & 1) != 0);
    }
    blindCurrentIsA_ = armA;
    const bool useGru = armA ? blindArmAIsGru_ : !blindArmAIsGru_;
    ScrollConfig cfg = engine_.getConfig();
    cfg.enableLearning = useGru;
    engine_.setConfig(cfg);
    syncControlsFromConfig();
    refreshTelemetry();
}

void TrayUI::revealBlindTest() {
    if (!blindTestActive_) {
        MessageBoxW(hwnd_, L"请先点击「盲测方案 A」和「盲测方案 B」分别滚动体验，再点揭晓答案。",
                    L"EMA vs GRU 盲测", MB_OK | MB_ICONINFORMATION);
        return;
    }
    blindTestActive_ = false;
    const wchar_t* msg = blindArmAIsGru_
        ? L"盲测答案揭晓：\n\n• 方案 A = NLMS + GRU 在线学习模型\n• 方案 B = 纯 EMA 基线"
        : L"盲测答案揭晓：\n\n• 方案 A = 纯 EMA 基线\n• 方案 B = NLMS + GRU 在线学习模型";
    MessageBoxW(hwnd_, msg, L"EMA vs GRU 盲测结果", MB_OK | MB_ICONINFORMATION);
    syncControlsFromConfig();
    refreshTelemetry();
}

void TrayUI::syncControlsFromConfig() {
    updatingControls_ = true;
    const ScrollConfig cfg = engine_.getConfig();

    SendMessageW(chkEnabled_, BM_SETCHECK, cfg.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkAutoBypass_, BM_SETCHECK, cfg.autoBypassPrecision ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkBypassCtrl_, BM_SETCHECK, cfg.bypassWithCtrl ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkEnableLearning_, BM_SETCHECK,
                 blindTestActive_ ? BST_INDETERMINATE : (cfg.enableLearning ? BST_CHECKED : BST_UNCHECKED), 0);
    EnableWindow(chkEnableLearning_, !blindTestActive_);
    SendMessageW(chkAutoStart_, BM_SETCHECK, isAutoStartEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);

    SendMessageW(sldTargetFps_, TBM_SETPOS, TRUE, static_cast<LPARAM>(cfg.targetFps));
    SendMessageW(sldLogRefSpeed_, TBM_SETPOS, TRUE, static_cast<LPARAM>(logRefSpeedToSliderPos(cfg.logRefSpeed)));
    SendMessageW(sldCurveExp_, TBM_SETPOS, TRUE, static_cast<LPARAM>(std::llround(cfg.curveExponent * 20.0)));
    SendMessageW(sldMinTau_, TBM_SETPOS, TRUE, static_cast<LPARAM>(std::llround(cfg.minTauMs)));
    SendMessageW(sldMaxTau_, TBM_SETPOS, TRUE, static_cast<LPARAM>(std::llround(cfg.maxTauMs)));

    updateValueLabels(cfg);

    std::wstring exclW(cfg.excludedProcesses.begin(), cfg.excludedProcesses.end());
    SetWindowTextW(edtExcluded_, exclW.c_str());

    updatingControls_ = false;
    updateTrayIcon();
}

void TrayUI::nudgeSlider(HWND sld, int delta) {
    const int minV = static_cast<int>(SendMessageW(sld, TBM_GETRANGEMIN, 0, 0));
    const int maxV = static_cast<int>(SendMessageW(sld, TBM_GETRANGEMAX, 0, 0));
    const int cur = static_cast<int>(SendMessageW(sld, TBM_GETPOS, 0, 0));
    const int next = std::clamp(cur + delta, minV, maxV);
    SendMessageW(sld, TBM_SETPOS, TRUE, static_cast<LPARAM>(next));
    applyControlsToEngine(false);
}

void TrayUI::applyControlsToEngine(bool fromSliderDrag) {
    if (updatingControls_) return;

    ScrollConfig cfg = engine_.getConfig();
    cfg.enabled = (SendMessageW(chkEnabled_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.autoBypassPrecision = (SendMessageW(chkAutoBypass_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.bypassWithCtrl = (SendMessageW(chkBypassCtrl_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (!blindTestActive_) {
        cfg.enableLearning = (SendMessageW(chkEnableLearning_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    }

    cfg.targetFps = static_cast<int>(SendMessageW(sldTargetFps_, TBM_GETPOS, 0, 0));
    cfg.logRefSpeed = sliderPosToLogRefSpeed(static_cast<int>(SendMessageW(sldLogRefSpeed_, TBM_GETPOS, 0, 0)));
    cfg.curveExponent = static_cast<double>(SendMessageW(sldCurveExp_, TBM_GETPOS, 0, 0)) * 0.05;
    cfg.minTauMs = static_cast<double>(SendMessageW(sldMinTau_, TBM_GETPOS, 0, 0));
    cfg.maxTauMs = static_cast<double>(SendMessageW(sldMaxTau_, TBM_GETPOS, 0, 0));
    cfg.clamp();

    engine_.setConfig(cfg);
    saveConfig(cfg, configPath_);
    if (fromSliderDrag) {
        // Never call TBM_SETPOS while user is dragging; only update numeric readouts!
        updateValueLabels(cfg);
        updateTrayIcon();
    } else {
        syncControlsFromConfig();
    }
}

void TrayUI::refreshTelemetry() {
    if (!IsWindowVisible(hwnd_)) return;

    const EngineTelemetry t = engine_.getTelemetry(steadyNowSec());
    const wchar_t* stateStr = !t.enabled
        ? L"已暂停"
        : (t.idleStopped ? L"待机 (0.5s静止，已停止预测)" : L"连续对数插帧中");

    wchar_t buf[192];
    std::swprintf(buf, 192, L"状态: %ls   |   速度: %.1f 格/s   |   余量: %d",
                  stateStr, t.hardwareSpeedNotchesPerSec, t.pendingDelta);
    SetWindowTextW(lblTelemetry1_, buf);

    std::swprintf(buf, 192, L"实测帧率: %.0f Hz | 丝滑度: %.0f%% | 阻尼 τ: %.0f ms | 单步: %d",
                  t.measuredFps, t.silkiness * 100.0, t.activeTauMs, t.lastEmitStep);
    SetWindowTextW(lblTelemetry2_, buf);

    if (blindTestActive_) {
        std::swprintf(buf, 192, L"[A/B 盲测进行中] 当前正在测试: 方案 %ls (已隐藏模型细节)",
                      blindCurrentIsA_ ? L"A" : L"B");
    } else {
        std::swprintf(buf, 192, L"预测下步: %.1f ms | MAE: %.1f ms | GRU权重: %.0f%% | 样本: %llu",
                      t.predictor.predictedNextDtSec * 1000.0,
                      t.predictor.blendedMaeMs,
                      t.predictor.gruWeight * 100.0,
                      static_cast<unsigned long long>(t.predictor.sampleCount));
    }
    SetWindowTextW(lblTelemetry3_, buf);
}

void TrayUI::updateTrayIcon() {
    const bool enabled = engine_.getConfig().enabled;
    nid_.hIcon = enabled ? iconActive_ : iconPaused_;
    std::wcsncpy(nid_.szTip, enabled ? L"SmoothWheel (运行中)" : L"SmoothWheel (已暂停)", 127);
    nid_.szTip[127] = L'\0';
    if (trayAdded_) {
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }
    if (hwnd_) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(nid_.hIcon));
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(nid_.hIcon));
    }
}

void TrayUI::showSettings() {
    syncControlsFromConfig();
    refreshTelemetry();
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void TrayUI::hideSettings() {
    ShowWindow(hwnd_, SW_HIDE);
}

bool TrayUI::isAutoStartEnabled() const {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    const bool exists = (RegQueryValueExW(key, kRunRegValue, nullptr, &type, nullptr, &size) == ERROR_SUCCESS);
    RegCloseKey(key);
    return exists;
}

void TrayUI::setAutoStartEnabled(bool enable) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        wchar_t exePath[MAX_PATH * 4]{};
        GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
        std::wstring cmd = L"\"";
        cmd += exePath;
        cmd += L"\" --minimized";
        RegSetValueExW(key, kRunRegValue, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunRegValue);
    }
    RegCloseKey(key);
}

void TrayUI::showTrayContextMenu() {
    HMENU menu = CreatePopupMenu();
    const bool enabled = engine_.getConfig().enabled;
    AppendMenuW(menu, MF_STRING, ID_MENU_TOGGLE, enabled ? L"暂停接管" : L"启用接管");
    AppendMenuW(menu, MF_STRING, ID_MENU_SETTINGS, L"打开设置面板...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_MENU_RESET_MODEL, L"重置学习模型");
    AppendMenuW(menu, MF_STRING, ID_MENU_EXIT, L"退出 SmoothWheel");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK TrayUI::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayUI* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<TrayUI*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TrayUI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayUI::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_TRAYICON:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            if (IsWindowVisible(hwnd_)) hideSettings();
            else showSettings();
        } else if (lParam == WM_RBUTTONUP) {
            showTrayContextMenu();
        }
        return 0;

    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        if (code == EN_KILLFOCUS && id >= ID_EDT_TARGETFPS && id <= ID_EDT_SILKYTAU) {
            applyEditBoxToEngine(id);
            return 0;
        }
        if (code == EN_KILLFOCUS && id == ID_EDT_EXCLUDED) {
            applyExcludedProcessesFromUi();
            return 0;
        }
        switch (id) {
        case ID_CHK_ENABLED:
        case ID_CHK_AUTOBYPASS:
        case ID_CHK_BYPASSCTRL:
        case ID_CHK_LEARNING:
            applyControlsToEngine(false);
            break;
        case ID_CHK_AUTOSTART:
            setAutoStartEnabled(SendMessageW(chkAutoStart_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            break;
        case ID_BTN_IMPORT_CFG:
            importConfigDialog();
            break;
        case ID_BTN_EXPORT_CFG:
            exportConfigDialog();
            break;
        case ID_BTN_BLIND_A:
            selectBlindArm(true);
            break;
        case ID_BTN_BLIND_B:
            selectBlindArm(false);
            break;
        case ID_BTN_BLIND_REVEAL:
            revealBlindTest();
            break;
        case ID_DEC_TARGETFPS: nudgeSlider(sldTargetFps_, -1); break;
        case ID_INC_TARGETFPS: nudgeSlider(sldTargetFps_, +1); break;
        case ID_DEC_KNEESPEED: nudgeSlider(sldLogRefSpeed_, -1); break;
        case ID_INC_KNEESPEED: nudgeSlider(sldLogRefSpeed_, +1); break;
        case ID_DEC_STEEPNESS: nudgeSlider(sldCurveExp_, -1); break;
        case ID_INC_STEEPNESS: nudgeSlider(sldCurveExp_, +1); break;
        case ID_DEC_CRISPTAU:  nudgeSlider(sldMinTau_, -1); break;
        case ID_INC_CRISPTAU:  nudgeSlider(sldMinTau_, +1); break;
        case ID_DEC_SILKYTAU:  nudgeSlider(sldMaxTau_, -1); break;
        case ID_INC_SILKYTAU:  nudgeSlider(sldMaxTau_, +1); break;
        case ID_BTN_RESET_MODEL:
        case ID_MENU_RESET_MODEL:
            engine_.resetModel();
            engine_.saveModel(modelPath_);
            lastSavedSamples_ = 0;
            refreshTelemetry();
            break;
        case ID_BTN_RESET_CFG: {
            ScrollConfig def;
            engine_.setConfig(def);
            saveConfig(def, configPath_);
            syncControlsFromConfig();
            break;
        }
        case ID_BTN_HIDE:
            hideSettings();
            break;
        case ID_MENU_TOGGLE: {
            ScrollConfig cfg = engine_.getConfig();
            cfg.enabled = !cfg.enabled;
            engine_.setConfig(cfg);
            saveConfig(cfg, configPath_);
            syncControlsFromConfig();
            break;
        }
        case ID_MENU_SETTINGS:
            showSettings();
            break;
        case ID_BTN_EXIT:
        case ID_MENU_EXIT:
            PostQuitMessage(0);
            break;
        default:
            break;
        }
        return 0;
    }

    case WM_HSCROLL:
        applyControlsToEngine(true);
        return 0;

    case WM_TIMER:
        if (wParam == kTimerTelemetryId) {
            refreshTelemetry();
        } else if (wParam == kTimerAutosaveId) {
            const uint64_t samples = engine_.getTelemetry().predictor.sampleCount;
            if (samples > lastSavedSamples_) {
                engine_.saveModel(modelPath_);
                lastSavedSamples_ = samples;
            }
        }
        return 0;

    case WM_CLOSE:
        hideSettings();
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd_, kTimerTelemetryId);
        KillTimer(hwnd_, kTimerAutosaveId);
        return 0;

    default:
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

} // namespace smoothwheel
