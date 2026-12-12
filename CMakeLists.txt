cmake_minimum_required(VERSION 3.20)
project(BeetleView LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(BeetleView WIN32
    src/main.cpp src/capture.cpp src/capture.h src/recorder.cpp src/recorder.h src/annotate.cpp src/annotate.h src/version.h src/beetleview.rc)

target_compile_definitions(BeetleView PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

if(MSVC)
    target_compile_options(BeetleView PRIVATE /utf-8 /W4 /permissive-)
endif()

target_link_libraries(BeetleView PRIVATE
    d2d1 dwrite windowscodecs mfplat mfreadwrite mfuuid winmm shlwapi ole32 oleaut32 shell32 user32 gdi32 dwmapi imm32 advapi32)
