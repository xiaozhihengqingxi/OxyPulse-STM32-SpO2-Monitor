@echo off
cd /d "%~dp0"
if exist "OxyPulse_MAX30102_Monitor.exe" (
    start "" "OxyPulse_MAX30102_Monitor.exe"
    exit /b 0
)
python main.py
if errorlevel 1 pause
