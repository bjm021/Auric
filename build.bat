@echo off
rem Build script for the Auric module (local convenience wrapper)
rem Finds Visual Studio with vswhere and CMake on PATH, so it builds on any machine with them.
setlocal
rem Visual Studio (any edition, 2019 or newer, with the C++ tools) via vswhere
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo vswhere.exe not found: install Visual Studio with "Desktop development with C++"
  exit /b 1
)
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo No Visual Studio with the C++ tools found: add "Desktop development with C++" in the Visual Studio Installer
  exit /b 1
)
rem vcvars calls vswhere.exe by name
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
rem CMake: on PATH (vcvars adds Visual Studio's own when installed), else the standalone install
where cmake >nul 2>nul
if errorlevel 1 if exist "%ProgramFiles%\CMake\bin\cmake.exe" set "PATH=%ProgramFiles%\CMake\bin;%PATH%"
where cmake >nul 2>nul
if errorlevel 1 (
  echo CMake not found: install it from cmake.org, or the "C++ CMake tools" component in Visual Studio
  exit /b 1
)
cd /d "%~dp0"
cmake -S . -B build || exit /b 1
cmake --build build --config Release --parallel
