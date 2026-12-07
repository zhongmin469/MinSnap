@echo off
rem ============================================================
rem  Screenshotool build script
rem  usage: build.cmd           build only
rem         build.cmd run       build + run in background (tray)
rem         build.cmd selftest  build + self test (capture -> clipboard -> exit)
rem  Requires: VS2022 Build Tools (MSVC) + Windows SDK (rc.exe)
rem ============================================================
setlocal enabledelayedexpansion

set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" goto :novcvars

call "%VCVARS%" >nul
if errorlevel 1 goto :vcfail

if not exist build mkdir build

rem ---------- locate rc.exe ----------
set "RCEXE="
for /f "delims=" %%I in ('where rc 2^>nul') do if not defined RCEXE set "RCEXE=%%I"
if defined RCEXE goto :have_rc
for /d %%D in ("%ProgramFiles(x86)%\Windows Kits\10\bin\10.*") do (
    if not defined RCEXE if exist "%%D\x64\rc.exe" set "RCEXE=%%D\x64\rc.exe"
)
if not defined RCEXE goto :norc

:have_rc
echo [1/3] compiling resources...
"%RCEXE%" /nologo /fo build\app.res src\res\app.rc
if errorlevel 1 goto :buildfail

echo [2/3] compiling sources...
cl /nologo /O2 /Gy /Gw /GR- /MT /EHsc /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE ^
   src\*.cpp /Fo:build\ /Fe:build\Screenshotool.exe ^
   /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO /OPT:REF /OPT:ICF /MANIFEST:NO ^
   build\app.res ^
   user32.lib gdi32.lib shell32.lib psapi.lib msimg32.lib dwmapi.lib ^
   ole32.lib oleaut32.lib windowscodecs.lib uuid.lib advapi32.lib
if errorlevel 1 goto :buildfail

echo [3/3] built: build\Screenshotool.exe
for %%F in (build\Screenshotool.exe) do echo size: %%~zF bytes

if /i "%1"=="run"      start "" build\Screenshotool.exe
if /i "%1"=="selftest" build\Screenshotool.exe --selftest
goto :ok

:novcvars
echo [ERROR] vcvars64.bat not found
exit /b 1

:vcfail
echo [ERROR] vcvars64 failed
exit /b 1

:norc
echo [ERROR] rc.exe not found in Windows SDK
exit /b 1

:buildfail
echo [ERROR] build failed
exit /b 1

:ok
endlocal
exit /b 0
