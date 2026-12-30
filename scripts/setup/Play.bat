@echo off
rem Starts Splatoon Raiders PC (spr-recomp.exe) from the install folder this file sits in.
rem Setup-Raiders-PC.ps1 drops this beside the executable.
cd /d "%~dp0"
start "" "spr-recomp.exe" --boot
