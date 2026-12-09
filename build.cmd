@echo off
rem 编译 MinSnap，需要 VS2022 Build Tools（MSVC）和 Windows SDK 里的 rc.exe
rem   build.cmd           编译
rem   build.cmd run       编译后后台启动
rem   build.cmd selftest  编译后跑自检
setlocal enabledelayedexpansion

set "TASK=%~1"
if not defined TASK goto :build
if /i "%TASK%"=="run" goto :build
if /i "%TASK%"=="selftest" goto :build
echo unknown option: %TASK%
echo usage: build.cmd [run ^| selftest]
exit /b 1

:build
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" goto :novcvars

call "%VCVARS%" >nul
if errorlevel 1 goto :vcfail

if not exist build mkdir build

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
   src\*.cpp /Fo:build\ /Fe:build\MinSnap.exe ^
   /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO /OPT:REF /OPT:ICF /MANIFEST:NO ^
   build\app.res ^
   user32.lib gdi32.lib shell32.lib psapi.lib msimg32.lib dwmapi.lib ^
   ole32.lib oleaut32.lib windowscodecs.lib uuid.lib advapi32.lib ^
   mfplat.lib mfreadwrite.lib mfuuid.lib wmcodecdspuuid.lib propsys.lib comdlg32.lib
if errorlevel 1 goto :buildfail

echo [3/3] built: build\MinSnap.exe
for %%F in (build\MinSnap.exe) do echo size: %%~zF bytes

if /i "%TASK%"=="run" goto :run
if /i "%TASK%"=="selftest" goto :selftest
echo usage: build.cmd [run ^| selftest]
goto :ok

:run
start "" build\MinSnap.exe
goto :ok

:selftest
build\MinSnap.exe --selftest
if errorlevel 1 goto :selftestfail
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

:selftestfail
echo [ERROR] selftest failed
exit /b 1

:ok
endlocal
exit /b 0