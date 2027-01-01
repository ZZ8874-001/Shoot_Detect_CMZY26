@echo off
rem Shared-folder launcher for the single-shot waveform recorder GUI.
rem pushd "%~dp0" maps UNC paths to a temporary drive and keeps it alive until popd.
setlocal EnableExtensions
pushd "%~dp0" || exit /b 1
set "PYTHONDONTWRITEBYTECODE=1"
set "PYTHONUTF8=1"
set "RECORDER_PY="

rem 1) Optional explicit override: RECORDER_PYTHON environment variable.
if defined RECORDER_PYTHON set "RECORDER_PY=%RECORDER_PYTHON%"

rem 2) Shared per-computer settings config\<computer>\settings.json "python_path"
if not defined RECORDER_PY set "CFG_FILE=config\%COMPUTERNAME%\settings.json"
if not defined RECORDER_PY if exist "%CFG_FILE%" (
  for /f "usebackq delims=" %%P in (`powershell -NoProfile -Command "try { $p = (Get-Content -Raw -Encoding UTF8 '%CFG_FILE%' | ConvertFrom-Json).python_path; if ($p) { Write-Output $p } } catch { }"`) do set "RECORDER_PY=%%P"
)

rem 3) Validate 64-bit; otherwise fall back to "py -3" (no local venv, no installs).
if defined RECORDER_PY (
  "%RECORDER_PY%" -B -c "import struct,sys; sys.exit(0 if struct.calcsize('P')*8==64 else 1)" >nul 2>nul
  if errorlevel 1 set "RECORDER_PY="
)
if defined RECORDER_PY (
  "%RECORDER_PY%" -B recorder_gui.py %*
) else (
  py -3 -B recorder_gui.py %*
)
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" (
  echo.
  echo [waveform recorder] startup/run failed, exit code %RC%.
  echo See logs\startup_errors.log in the tool directory for details.
  echo.
  pause
)
popd
exit /b %RC%
