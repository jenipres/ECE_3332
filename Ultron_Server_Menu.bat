@echo off
setlocal EnableExtensions
chcp 65001 >nul

rem ============================================================
rem ULTRON SMART GLASSES - WINDOWS SERVER MENU
rem Save in the same folder as ultron_pc_server.py, OR edit SERVER_DIR.
rem ============================================================
set "SERVER_DIR=%~dp0"
if not exist "%SERVER_DIR%ultron_pc_server.py" (
    set "SERVER_DIR=%USERPROFILE%\OneDrive\Documents\Arduino\FINAL\"
)
if not exist "%SERVER_DIR%ultron_pc_server.py" (
    set "SERVER_DIR=%USERPROFILE%\Documents\Arduino\FINAL\"
)

set "TRANSLATE_BACKEND=tesseract_nodered"
set "NODE_RED_URL=http://127.0.0.1:1880/ultron-translate"

:MENU
cls
color 2
echo ====================================================
echo             ULTRON SMART GLASSES
echo                SERVER LAUNCHER
echo ====================================================
echo.
echo   [1] Start Python / Vosk / Tesseract server
 echo   [2] Start Node-RED translation server
 echo   [3] Start BOTH servers
 echo   [4] Open Node-RED editor and Ultron dashboard
 echo   [5] Show configured Python server folder
 echo   [0] Exit
 echo.
set /p "CHOICE=Select an option: "
if "%CHOICE%"=="1" goto PYTHON
if "%CHOICE%"=="2" goto NODERED
if "%CHOICE%"=="3" goto BOTH
if "%CHOICE%"=="4" goto OPEN
if "%CHOICE%"=="5" goto PATHINFO
if "%CHOICE%"=="0" goto END
echo Invalid option.
timeout /t 2 >nul
goto MENU

:CHECKPY
if not exist "%SERVER_DIR%ultron_pc_server.py" (
    echo.
    echo ERROR: ultron_pc_server.py not found.
    echo Expected: "%SERVER_DIR%ultron_pc_server.py"
    echo Move this BAT file next to ultron_pc_server.py or edit SERVER_DIR at the top.
    pause
    exit /b 1
)
where py >nul 2>&1
if not errorlevel 1 (set "PYTHON_CMD=py" & exit /b 0)
where python >nul 2>&1
if not errorlevel 1 (set "PYTHON_CMD=python" & exit /b 0)
echo ERROR: Python launcher 'py' or 'python' was not found.
pause
exit /b 1

:CHECKRED
where node-red >nul 2>&1
if not errorlevel 1 exit /b 0
echo ERROR: Node-RED was not found on PATH.
echo Install with: npm install -g node-red
pause
exit /b 1

:PYTHON
call :CHECKPY
if errorlevel 1 goto MENU
echo Opening Python server in a new Command Prompt...
start "Ultron Python Server" /D "%SERVER_DIR%" cmd /k "set ULTRON_TRANSLATE_BACKEND=%TRANSLATE_BACKEND%&& set ULTRON_NODE_RED_URL=%NODE_RED_URL%&& %PYTHON_CMD% ultron_pc_server.py"
goto RETURN

:NODERED
call :CHECKRED
if errorlevel 1 goto MENU
echo Opening Node-RED in a new Command Prompt...
start "Ultron Node-RED Server" cmd /k "node-red"
goto RETURN

:BOTH
call :CHECKPY
if errorlevel 1 goto MENU
call :CHECKRED
if errorlevel 1 goto MENU
echo Opening Node-RED and Python in separate windows...
start "Ultron Node-RED Server" cmd /k "node-red"
start "Ultron Python Server" /D "%SERVER_DIR%" cmd /k "set ULTRON_TRANSLATE_BACKEND=%TRANSLATE_BACKEND%&& set ULTRON_NODE_RED_URL=%NODE_RED_URL%&& %PYTHON_CMD% ultron_pc_server.py"
goto RETURN

:OPEN
start "" "http://127.0.0.1:1880"
start "" "http://192.168.4.1"
goto RETURN

:PATHINFO
echo.
echo Python server folder:
echo %SERVER_DIR%
echo.
echo Node-RED endpoint:
echo %NODE_RED_URL%
goto RETURN

:RETURN
echo.
echo The server windows will stay open until you close them.
echo Launching a server twice may cause a port-in-use error.
pause
goto MENU

:END
endlocal
exit /b 0
