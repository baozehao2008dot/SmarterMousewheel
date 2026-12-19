$ErrorActionPreference = "Stop"
Push-Location $PSScriptRoot
try {
    if (-not (Test-Path "build")) {
        New-Item -ItemType Directory -Path "build" | Out-Null
    }

    $commonFlags = @("-std=c++20", "-O2", "-Wall", "-Wextra", "-finput-charset=UTF-8", "-Isrc")
    $coreSrc = @("src/config.cpp", "src/timing_predictor.cpp", "src/scroll_engine.cpp")

    Write-Host "[1/2] Building SmoothWheel.exe ..." -ForegroundColor Cyan
    $appSrc = $coreSrc + @("src/main.cpp", "src/mouse_hook.cpp", "src/wheel_scheduler.cpp", "src/tray_ui.cpp")
    $appFlags = $commonFlags + @(
        "-DUNICODE", "-D_UNICODE", "-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
        "-mwindows", "-static", "-static-libgcc", "-static-libstdc++"
    )
    $appLibs = @("-luser32", "-lshell32", "-lcomctl32", "-lcomdlg32", "-lwinmm", "-lgdi32", "-luxtheme", "-ladvapi32")

    & g++ @appFlags @appSrc -o "build/SmoothWheel.exe" @appLibs
    if ($LASTEXITCODE -ne 0) { throw "Failed to build SmoothWheel.exe" }

    Write-Host "[2/2] Building test_scroll_engine.exe ..." -ForegroundColor Cyan
    $testSrc = $coreSrc + @("tests/test_scroll_engine.cpp")
    $testFlags = $commonFlags + @("-static", "-static-libgcc", "-static-libstdc++")
    & g++ @testFlags @testSrc -o "build/test_scroll_engine.exe"
    if ($LASTEXITCODE -ne 0) { throw "Failed to build test_scroll_engine.exe" }

    Write-Host "Build succeeded!" -ForegroundColor Green
}
finally {
    Pop-Location
}
