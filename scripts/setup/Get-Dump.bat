@echo off
rem Double-click to download the Splatoon Raiders game files (about 13 GB) from this project's
rem GitHub release and unpack them, then continue to the setup window. The window hides this console.
powershell -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0Get-Dump.ps1" %*
if errorlevel 1 (
  echo.
  echo The game-files window could not start (see the message above).
  pause
)
