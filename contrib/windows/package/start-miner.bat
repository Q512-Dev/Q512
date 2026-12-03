@echo off
rem Solo-mines Q512 (QuantumX proof of work, RandomX-based) against the
rem local node started with start-node.bat.
rem
rem You MUST set your own payout first. This script never creates a wallet
rem and never picks a payout for you. See README-WINDOWS.txt (section
rem "Mining") or the README on the project's GitHub page.
setlocal EnableExtensions
cd /d "%~dp0"

rem Your q51... address, or a 64-hex ownership_commitment. Example:
rem     set "PAYOUT=q51xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
set "PAYOUT="

rem Mining threads. Leave empty to use every logical CPU.
set "THREADS="

rem CPU priority: low (idle), belownormal, or normal.
set "PRIORITY=belownormal"

rem Extra miner options, e.g. --light or --no-large-pages.
set "EXTRA="

if not exist "q512-miner.exe" (
  echo q512-miner.exe is not in this folder. Unzip the Q512 Windows package and run this script from there.
  goto fail
)

if not defined PAYOUT (
  echo No payout is set, so the miner was not started.
  echo.
  echo Set PAYOUT in this file to your own q51... address:
  echo   1. Create a wallet once:   q512-wallet.exe create --wallet=my.q5w
  echo   2. Show its address:       q512-wallet.exe address --wallet=my.q5w
  echo   3. Right-click start-miner.bat, Edit, and fill in:  set "PAYOUT=q51..."
  echo.
  echo Full steps: README-WINDOWS.txt in this folder, or the README on the project's GitHub page.
  goto fail
)

set "PAYOUT_ARG="
if /i "%PAYOUT:~0,3%"=="q51" set "PAYOUT_ARG=--payout-address=%PAYOUT%"
if not defined PAYOUT_ARG set "PAYOUT_ARG=--payout-commitment=%PAYOUT%"

set "THREADARG="
if defined THREADS set "THREADARG=--threads=%THREADS%"
set "RPCPORT=51213"
if exist "q512.conf" (
  for /f "usebackq eol=# tokens=1,* delims== " %%A in ("q512.conf") do (
    if /i "%%A"=="rpcport" set "RPCPORT=%%B"
  )
)
echo Mining to %PAYOUT% at %PRIORITY% priority against 127.0.0.1:%RPCPORT% ...
echo Back up your wallet file. It is the only way to spend mined coins.
q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=%RPCPORT% --priority=%PRIORITY% %THREADARG% %EXTRA% %PAYOUT_ARG%
if errorlevel 1 (
  echo.
  echo The miner refused to start. If it says "invalid arguments", check that
  echo PAYOUT is a full q51... address or exactly 64 hex characters.
)
echo.
echo Miner stopped.
pause
exit /b 0

:fail
echo.
pause
exit /b 1
