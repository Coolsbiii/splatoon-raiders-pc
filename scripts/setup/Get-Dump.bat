@echo off
rem Same window as Setup.bat: get the game files if needed, build the game, play.
powershell -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0Setup-Wizard.ps1" %*
if errorlevel 1 (
  echo.
  echo The setup window could not start (see the message above).
  pause
)
