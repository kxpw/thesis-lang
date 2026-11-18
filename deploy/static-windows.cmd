@echo off
rem Static build -> dependency audit -> run (ROADMAP 6.6).
rem
rem   deploy\static-windows.cmd <project dir>
rem
rem The project dir needs thesis.toml and src/. The artifact lands in
rem <project>\build\<dirname>.exe. The audit only allows system DLLs; a hit on
rem VCRUNTIME140.dll or api-ms-win-crt-* fails. Needs Git Bash for check-deps.sh.
rem Keep this file ASCII-only: cmd.exe reads it with the OEM codepage.
setlocal
set "ROOT=%~dp0.."
set "PROJECT=%~1"
if "%PROJECT%"=="" (
  echo usage: deploy\static-windows.cmd ^<project dir^> 1>&2
  exit /b 2
)
if not exist "%PROJECT%\thesis.toml" (
  echo "%PROJECT%" has no thesis.toml 1>&2
  exit /b 2
)
if not defined THESIS_LLVM_BIN if defined LLVM_ROOT set "THESIS_LLVM_BIN=%LLVM_ROOT%\bin"
set "THESIS=%ROOT%\cpp\build\bin\thesis.exe"
if not exist "%THESIS%" (
  echo build the compiler first: cpp\build.cmd thesis 1>&2
  exit /b 2
)

"%THESIS%" build --static "%PROJECT%"
if errorlevel 1 exit /b 1

set "EXE=%PROJECT%\build\%~nx1.exe"
if not exist "%EXE%" (
  echo artifact not found: "%EXE%" 1>&2
  exit /b 1
)
bash "%ROOT%\deploy\check-deps.sh" "%EXE%"
if errorlevel 1 exit /b 1

"%EXE%"
exit /b %errorlevel%
