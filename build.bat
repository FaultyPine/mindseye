@echo off
cls
@REM Invoke this with no arguments for a standard debug build
@REM Add 'release' at the end, like `build.bat release` for a release build
@REM Add 'asan' or 'tsan' to enable AddressSanitizer/ThreadSanitizer (e.g. `build.bat asan` or `build.bat release tsan`)
@REM External libraries are compiled seperately. They will be compiled if they don't exist in the build folder,
@REM but if you need to build them manually `build.bat libs` will rebuild them.


setlocal EnableDelayedExpansion

set root=%~dp0
:: remove trailing backslash
set root=%root:~0,-1%
:: working dir should be project root (same dir as this script)
pushd %root%

set "start=%TIME: =0%"

@REM Set up x64 build environment to avoid x86/x64 library conflicts
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath`) do (
    if not defined VSCMD_VER call "%%i\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul 2>&1
)

if not exist "build" mkdir "build"
if not exist "tools\clang\bin\clang.exe" (
    echo [First time setup] downloading clang binaries...
    call "tools\download_clang.bat"
    IF %ERRORLEVEL% NEQ 0 (echo Error:%ERRORLEVEL% && exit /b)
)

set compile_exe="%root%\tools\clang\bin\clang.exe"

if not exist "tools/me_build.exe" (
    pushd tools
	%compile_exe% %root%/me_build.cpp -o me_build.exe -std=c++20 -g
    IF %ERRORLEVEL% NEQ 0 (echo Error:%ERRORLEVEL% && exit /b)
    popd
)
"tools/me_build.exe" %compile_exe% %root% %*
IF %ERRORLEVEL% NEQ 0 (echo Error:%ERRORLEVEL% && exit /b)
:: windows weirdness, tmp file stays locked and isn't properly deleted in nob, ensure it here
del /f /q me_build.exe.old >nul 2>&1

popd

set "end=%TIME: =0%"
set /a "start_cs=(1%start:~0,2%-100)*360000 + (1%start:~3,2%-100)*6000 + (1%start:~6,2%-100)*100 + (1%start:~9,2%-100)"
set /a "end_cs=(1%end:~0,2%-100)*360000 + (1%end:~3,2%-100)*6000 + (1%end:~6,2%-100)*100 + (1%end:~9,2%-100)"
set /a "diff=end_cs - start_cs"
set /a "sec=diff / 100"
set /a "cs=diff %% 100"
if %cs% lss 10 set "cs=0%cs%"
echo Build took %sec%.%cs% seconds

popd
endlocal