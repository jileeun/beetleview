@echo off
rem Build BeetleView with MSVC (no CMake required).
rem Usage: build.bat [debug]
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [error] vswhere.exe not found. Install Visual Studio 2022 with "Desktop development with C++".
    exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo [error] MSVC C++ build tools not found.
    exit /b 1
)
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

cd /d "%~dp0"
if not exist build mkdir build

set "OPT=/O2 /DNDEBUG"
if /i "%~1"=="debug" set "OPT=/Od /Zi /D_DEBUG"

rc /nologo /i assets /fo build\beetleview.res src\beetleview.rc
if errorlevel 1 exit /b 1

cl /nologo /std:c++17 /EHsc /W4 /permissive- /utf-8 %OPT% ^
   /DUNICODE /D_UNICODE ^
   src\main.cpp src\capture.cpp src\recorder.cpp src\annotate.cpp src\duration.cpp src\hotkeys.cpp src\trim.cpp build\beetleview.res ^
   /Fo"build\\" /Fd"build\\" /Fe"build\BeetleView.exe" ^
   /link /SUBSYSTEM:WINDOWS
if errorlevel 1 exit /b 1

echo.
echo Built: build\BeetleView.exe
