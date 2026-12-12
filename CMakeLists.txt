cmake_minimum_required(VERSION 3.20)
project(BeetleView LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(BeetleView WIN32
    src/main.cpp src/capture.cpp src/capture.h src/recorder.cpp src/recorder.h src/recaudio.h src/duration.cpp src/duration.h src/hotkeys.cpp src/hotkeys.h src/trim.cpp src/trim.h src/annotate.cpp src/annotate.h src/theme.h src/version.h src/beetleview.rc)

target_compile_definitions(BeetleView PRIVATE UNICODE _UNICODE)

# The .rc names the icon without a path, and the generators don't see that it uses the file.
target_include_directories(BeetleView PRIVATE assets)
set_source_files_properties(src/beetleview.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/beetleview.ico)

if(MSVC)
    target_compile_options(BeetleView PRIVATE /utf-8 /W4 /permissive-)
endif()

target_link_libraries(BeetleView PRIVATE
    d2d1 dwrite windowscodecs mfplat mfreadwrite mfuuid winmm shlwapi ole32 oleaut32 shell32 user32 gdi32 dwmapi dcomp shcore imm32 advapi32)
