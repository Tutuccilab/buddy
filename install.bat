@echo off
rem Double-click this file to install buddy on Windows (what it does: install.ps1, INSTALL.md).
title Install buddy
if not exist "%~dp0install.ps1" (
    echo Please unpack the whole zip file first: right-click it, "Extract All...", then open install.bat in the new folder.
    pause
    exit /b 1
)
echo Installing buddy: 5 to 15 minutes. It is finished when you read "Done".
echo If this window closes earlier, buddy is NOT installed: open install.bat again, it continues where it stopped.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
set RESULT=%ERRORLEVEL%
if not defined BUDDY_NO_PAUSE pause
exit /b %RESULT%
