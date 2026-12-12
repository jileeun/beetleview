@echo off
rem Builds the BeetleView MSI: build\installer\BeetleView-VERSION.msi
rem Needs: Visual Studio 2022 C++ tools (for the exe) and the .NET SDK (WiX is restored from NuGet).
setlocal
cd /d "%~dp0.."

call "%CD%\build.bat" || exit /b 1

for /f "usebackq tokens=*" %%v in (`powershell -NoProfile -Command "$h = Get-Content 'src\version.h' -Raw; $m = [regex]::Matches($h, 'VERSION_(MAJOR|MINOR|PATCH) (\d+)'); ($m | ForEach-Object { $_.Groups[2].Value }) -join '.'"`) do set "VER=%%v"
if not defined VER (
    echo [error] could not read the version from src\version.h
    exit /b 1
)

dotnet build installer\BeetleView.Installer.wixproj -c Release -p:ProductVersion=%VER% -nologo -v:minimal || exit /b 1
rem WiX puts localized builds in a culture folder; there is only one language, so move it up.
move /y "build\installer\ko-KR\BeetleView-%VER%.msi" "build\installer\" >nul || exit /b 1
rem Keep only the MSI just built.
for %%f in ("build\installer\BeetleView-*.msi") do if /i not "%%~nxf"=="BeetleView-%VER%.msi" del "%%f"

echo.
echo Built: build\installer\BeetleView-%VER%.msi
