@echo off
rem Solo-mines Q512 (QuantumX proof of work, RandomX-based) against the
rem local node. Edit the three settings below, then double-click.
setlocal EnableExtensions
cd /d "%~dp0"

rem Your 64-hex ownership_commitment from: q512-wallet.exe address --wallet=...
set "PAYOUT=PUT_YOUR_64_HEX_OWNERSHIP_COMMITMENT_HERE"

rem Mining threads. Leave empty to use every logical CPU.
set "THREADS="

rem CPU priority: low (idle), belownormal, or normal.
rem low/belownormal keep the PC responsive; Windows gives other apps the CPU first.
set "PRIORITY=belownormal"

rem Extra miner options, e.g. --light to force the small-memory mode, or
rem --no-large-pages. Fast mode (about 2.3 GB RAM, ~10x faster) is the default
rem whenever 2.5 GB of RAM is free.
set "EXTRA="

if "%PAYOUT%"=="PUT_YOUR_64_HEX_OWNERSHIP_COMMITMENT_HERE" (
  echo Edit start-miner.bat and set PAYOUT to your ownership_commitment first.
  pause
  exit /b 1
)
set "THREADARG="
if defined THREADS set "THREADARG=--threads=%THREADS%"
set "RPCPORT=51213"
if exist "q512.conf" (
  for /f "usebackq eol=# tokens=1,* delims==" %%A in ("q512.conf") do (
    if /i "%%A"=="rpcport" set "RPCPORT=%%B"
  )
)
echo Mining at %PRIORITY% priority against 127.0.0.1:%RPCPORT% ...
start "Q512 miner" /%PRIORITY% /b /wait q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=%RPCPORT% %THREADARG% %EXTRA% --payout-commitment=%PAYOUT%
echo.
echo Miner stopped (exit code %ERRORLEVEL%).
pause
