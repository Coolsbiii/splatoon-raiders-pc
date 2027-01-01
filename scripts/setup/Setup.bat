@echo off
rem Double-click to set up Splatoon Raiders PC: a window asks for your dump folder, builds the game
rem with the bundled installer and shows the progress. The setup window hides this console itself.
powershell -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0Setup-Wizard.ps1" %*
if errorlevel 1 (
  echo.
  echo The setup window could not start (see the message above).
  pause
)
