@echo off
rem Build script for the Auric module (local convenience wrapper)
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "C:\Users\b.jm021\Documents\KyberSWBF\Auric"
"C:\Program Files\CMake\bin\cmake.exe" -S . -B build || exit /b 1
"C:\Program Files\CMake\bin\cmake.exe" --build build --config Release --parallel
