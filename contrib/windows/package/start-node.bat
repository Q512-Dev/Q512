@echo off
rem Starts the Q512 node using the settings in q512.conf (same folder).
setlocal EnableExtensions
cd /d "%~dp0"
set "DATADIR=data"
set "PORT=51212"
set "RPCPORT=51213"
set "PEER="
if exist "q512.conf" (
  for /f "usebackq eol=# tokens=1,* delims==" %%A in ("q512.conf") do (
    if /i "%%A"=="datadir" set "DATADIR=%%B"
    if /i "%%A"=="port" set "PORT=%%B"
    if /i "%%A"=="rpcport" set "RPCPORT=%%B"
    if /i "%%A"=="addnode" set "PEER=%%B"
  )
)
set "CONNECT="
if defined PEER set "CONNECT=--connect=%PEER%"
echo Starting q512d: data=%DATADIR% p2p=%PORT% rpc=%RPCPORT% %CONNECT%
q512d.exe --data-dir=%DATADIR% --p2p-port=%PORT% --rpc-port=%RPCPORT% %CONNECT% %*
echo.
echo q512d stopped (exit code %ERRORLEVEL%).
pause
