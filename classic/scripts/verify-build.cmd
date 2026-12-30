@echo off
setlocal
cd /d "%~dp0.."
if not exist dist\RustyFilesClassic.exe (
  echo Build output not found. Run build.cmd first.
  exit /b 1
)
where dumpbin >nul 2>nul
if errorlevel 1 (
  echo dumpbin.exe not found. Open a Visual Studio Developer Command Prompt.
  exit /b 1
)

set "HEADERS=%TEMP%\RustyFilesClassic-headers-%RANDOM%.txt"
set "DEPS=%TEMP%\RustyFilesClassic-deps-%RANDOM%.txt"

echo === Checking PE architecture ===
dumpbin /headers dist\RustyFilesClassic.exe > "%HEADERS%"
if errorlevel 1 goto :dumpbin_error
findstr /i /c:"14C machine (x86)" "%HEADERS%" >nul
if errorlevel 1 (
  echo ERROR: output is not an x86 PE executable.
  goto :failed
)
echo PASS: x86 PE machine type (14C).

echo.
echo === Checking minimum subsystem version ===
findstr /i /c:"6.01 subsystem version" "%HEADERS%" >nul
if errorlevel 1 (
  echo ERROR: PE subsystem version is not set to 6.01.
  goto :failed
)
echo PASS: Windows GUI subsystem version 6.01.

echo.
echo === Checking direct runtime dependencies ===
dumpbin /dependents dist\RustyFilesClassic.exe > "%DEPS%"
if errorlevel 1 goto :dumpbin_error
type "%DEPS%"
findstr /i "VCRUNTIME MSVCP UCRTBASE API-MS-WIN-CRT" "%DEPS%" >nul
if not errorlevel 1 (
  echo ERROR: a dynamic MSVC/UCRT runtime dependency was found.
  goto :failed
)
echo PASS: no direct dynamic MSVC/UCRT runtime DLL dependency found.

del "%HEADERS%" >nul 2>nul
del "%DEPS%" >nul 2>nul
echo.
echo Static artifact checks passed. This does not prove execution on Windows 7 or Windows 10.
exit /b 0

:dumpbin_error
echo ERROR: dumpbin could not inspect the executable.
:failed
del "%HEADERS%" >nul 2>nul
del "%DEPS%" >nul 2>nul
exit /b 2
