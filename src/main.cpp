#include "config.h"
#include "mouse_hook.h"
#include "scroll_engine.h"
#include "tray_ui.h"
#include "wheel_scheduler.h"

#include <cwchar>
#include <filesystem>
#include <iterator>
#include <windows.h>

namespace {

std::filesystem::path getExeDirectory() {
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

void enablePerMonitorDpiAwareness() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto fn = reinterpret_cast<SetDpiCtxFn>(reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
    if (fn) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    enablePerMonitorDpiAwareness();

    // Prevent duplicate instances
    HANDLE singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\SmoothWheel_SingleInstance_Mutex");
    if (!singleMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (singleMutex) CloseHandle(singleMutex);
        MessageBoxW(nullptr, L"SmoothWheel 已经在系统托盘运行中。", L"SmoothWheel", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    const std::filesystem::path exeDir = getExeDirectory();
    const std::filesystem::path configPath = exeDir / L"smoothwheel.ini";
    const std::filesystem::path modelPath = exeDir / L"model_weights.bin";

    smoothwheel::ScrollConfig cfg;
    smoothwheel::loadConfig(cfg, configPath);

    smoothwheel::ScrollEngine engine(cfg);
    engine.loadModel(modelPath);

    smoothwheel::WheelScheduler scheduler(engine);
    if (!scheduler.start()) {
        MessageBoxW(nullptr, L"无法启动高精度定时器调度线程。", L"SmoothWheel 错误", MB_OK | MB_ICONERROR);
        CloseHandle(singleMutex);
        return 1;
    }

    smoothwheel::MouseHook hook(engine, scheduler);
    if (!hook.install()) {
        scheduler.stop();
        MessageBoxW(nullptr, L"无法安装全局鼠标滚轮钩子 (WH_MOUSE_LL)。", L"SmoothWheel 错误", MB_OK | MB_ICONERROR);
        CloseHandle(singleMutex);
        return 1;
    }

    const wchar_t* cmdLine = GetCommandLineW();
    const bool startMinimized = (cmdLine && wcsstr(cmdLine, L"--minimized") != nullptr);

    smoothwheel::TrayUI ui(hInstance, engine, configPath, modelPath);
    if (!ui.create(!startMinimized)) {
        hook.uninstall();
        scheduler.stop();
        CloseHandle(singleMutex);
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Graceful shutdown: unhook first, stop injector, save config & learned weights
    hook.uninstall();
    scheduler.stop();
    smoothwheel::saveConfig(engine.getConfig(), configPath);
    engine.saveModel(modelPath);

    CloseHandle(singleMutex);
    return 0;
}
