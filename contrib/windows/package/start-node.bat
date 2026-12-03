@echo off
rem Starts the Q512 node. All settings (data folder, ports, addnode peers)
rem live in q512.conf in this folder; q512d.exe reads it itself.
rem Extra flags given to this script are passed straight through, e.g.
rem     start-node.bat --addnode=203.0.113.10:51212
setlocal EnableExtensions
cd /d "%~dp0"
echo Starting q512d with q512.conf ...
q512d.exe --conf=q512.conf %*
echo.
echo q512d stopped (exit code %ERRORLEVEL%).
pause
