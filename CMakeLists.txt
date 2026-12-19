cmake_minimum_required(VERSION 3.16)
project(SmoothWheel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Core pure-C++ library (zero Win32 dependencies, fully unit-testable)
add_library(smoothwheel_core STATIC
    src/config.cpp
    src/timing_predictor.cpp
    src/scroll_engine.cpp
)

target_include_directories(smoothwheel_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(smoothwheel_core PRIVATE
    -O2 -Wall -Wextra -Wpedantic
)

# Windows system-wide tray application
add_executable(SmoothWheel WIN32
    src/main.cpp
    src/mouse_hook.cpp
    src/wheel_scheduler.cpp
    src/tray_ui.cpp
)

target_link_libraries(SmoothWheel PRIVATE
    smoothwheel_core
    user32
    shell32
    comctl32
    comdlg32
    winmm
    gdi32
    uxtheme
    advapi32
)

target_compile_definitions(SmoothWheel PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

target_compile_options(SmoothWheel PRIVATE
    -O2 -Wall -Wextra
)

target_link_options(SmoothWheel PRIVATE
    -static
    -static-libgcc
    -static-libstdc++
)

# Automated unit test runner
add_executable(test_scroll_engine
    tests/test_scroll_engine.cpp
)

target_link_libraries(test_scroll_engine PRIVATE
    smoothwheel_core
)

target_compile_options(test_scroll_engine PRIVATE
    -O2 -Wall -Wextra
)

target_link_options(test_scroll_engine PRIVATE
    -static
    -static-libgcc
    -static-libstdc++
)
