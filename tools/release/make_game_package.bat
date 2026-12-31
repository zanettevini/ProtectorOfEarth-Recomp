@echo off
rem make_game_package.bat: double-click it to make the finished game's two
rem files for a release (decision D24). See make_game_package.ps1.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0make_game_package.ps1" %*
echo.
pause
