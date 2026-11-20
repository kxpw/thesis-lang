@echo off
rem Keep compiler dependency prefixes and CMake detection in the same encoding.
chcp 65001 >nul
set VSLANG=1033
rem Configure and build with MSVC Build Tools plus the CMake/Ninja shipped inside VS.
rem The official LLVM prebuilt package uses exactly this toolchain and ABI, so MinGW will not link.
rem Keep this file ASCII-only: cmd.exe reads it with the OEM codepage and mangles UTF-8 comments.
rem
rem   build.cmd            everything (library + thesis + the three test binaries)
rem   build.cmd thesis     only the CLI
rem   build.cmd unit_tests
rem
rem Point LLVM_ROOT at the LLVM package, or configure yourself with cmake -DLLVM_DIR=...

rem ---- Toolchain discovery (ROADMAP 2.7: no hardcoded local paths) ----
rem vswhere ships with the VS installer and lives at a fixed place; ask it where Build Tools is.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo vswhere.exe not found. Install Visual Studio Build Tools with the C++ workload. 1>&2
  exit /b 1
)
set "VS_INSTALL="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_INSTALL=%%i"
if not defined VS_INSTALL (
  echo No Visual Studio installation with the C++ workload was found. 1>&2
  exit /b 1
)
rem Keep environment setup inside this shell; a shared temporary log races with
rem builds in other worktrees and can prevent the batch file from running.
call "%VS_INSTALL%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
if not defined INCLUDE (
  echo MSVC environment initialization did not set INCLUDE. 1>&2
  exit /b 1
)
rem Prefer the CMake/Ninja that ships inside VS so users need not install another copy.
set "PATH=%PATH%;%VS_INSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VS_INSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"

rem LLVM: LLVM_ROOT first, then .llvm\* inside the repo, then llvm-config on PATH.
if not defined LLVM_ROOT (
  for /d %%d in ("%~dp0..\.llvm\clang+llvm-*") do set "LLVM_ROOT=%%~fd"
)
if not defined LLVM_ROOT (
  for /f "usebackq tokens=*" %%i in (`where llvm-config 2^>nul`) do (
    for %%p in ("%%i") do set "LLVM_ROOT=%%~dp.."
  )
)
if not defined LLVM_ROOT (
  echo LLVM not found. Set LLVM_ROOT to the unpacked clang+llvm-* directory. 1>&2
  exit /b 1
)

set "LLVM_DIR=%LLVM_ROOT%\lib\cmake\llvm"
if exist "%LLVM_DIR%\LLVMConfig.cmake" goto :have_llvm
set "LLVM_DIR=%LLVM_ROOT%"
:have_llvm
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR=%LLVM_DIR%
if errorlevel 1 exit /b 1
ninja -C build %*
if errorlevel 1 exit /b 1
