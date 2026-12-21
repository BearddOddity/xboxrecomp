@echo off
rem auto_recomp launcher (test tool). Double-click it, or run with arguments:
rem   auto_recomp.bat --game-dir "D:\games\My Game" --repo "D:\repos\my-game-recomp"
setlocal
where py >nul 2>nul && (set "PY=py -3") || (set "PY=python")
%PY% "%~dp0auto_recomp.py" %*
set "CODE=%ERRORLEVEL%"
echo.
if "%CODE%"=="0" (echo auto_recomp: goal reached) else (echo auto_recomp: exit code %CODE% - see the report above)
pause
exit /b %CODE%
