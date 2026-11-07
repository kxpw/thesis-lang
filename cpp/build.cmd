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

call "E:\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" > "%TEMP%\vcvars.log" 2>&1
if errorlevel 1 exit /b 1
set PATH=%PATH%;E:\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja
if "%LLVM_ROOT%"=="" set LLVM_ROOT=F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc

cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR=%LLVM_ROOT%\lib\cmake\llvm
if errorlevel 1 exit /b 1
ninja -C build %*
if errorlevel 1 exit /b 1
