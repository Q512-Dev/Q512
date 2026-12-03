# Building Q512 for Windows x64

Windows binaries are cross-compiled on Debian/Ubuntu with mingw-w64 and are
fully static (no extra DLLs, no WSL).

```sh
sudo apt-get install mingw-w64 g++-mingw-w64-x86-64-posix cmake ninja-build \
    libboost-dev git curl perl make zip
export Q512_WIN_DEPS=$HOME/q512-win-deps
contrib/windows/build-deps.sh
contrib/windows/build-win64.sh ../q512-win-build ../q512-win-release
```

`build-win64.sh` passes extra arguments to CMake, for example
`-DQ512_ENABLE_PROVISIONAL_MAINNET=ON` for a disposable development build.
That switch also names the zip `*-devtest.zip` and bakes
`--development-allow-provisional-mainnet` into `start-node.bat` (the
production zip is left without the flag). After building, check the
archives with `contrib/check-packages.sh`.

## Portability layer

* `src/compat/net.hpp` wraps sockets. On POSIX each helper is the original
  call; on Windows it maps to Winsock 2 (`WSAStartup` runs automatically,
  `closesocket`, `ioctlsocket(FIONBIO)`, `WSAPoll`) and translates
  `WSAGetLastError()` into the errno values the callers test. Windows uses
  `SO_EXCLUSIVEADDRUSE` where POSIX uses `SO_REUSEADDR`, and listeners are
  closed (not only shut down) to wake a blocked `accept()`.
* `src/compat/fs.hpp` wraps directory creation and the data-directory owner
  lock (`flock` on POSIX, `LockFileEx` on Windows).
* The wallet's atomic save uses `_commit` + `MoveFileEx(REPLACE_EXISTING |
  WRITE_THROUGH)` on Windows; the interactive password prompt uses `_getch`.

## Not yet on Windows

* Agent-Safe IPC and `q512-wallet-agent` (AF_UNIX with Unix owner checks).
  `Q512_ENABLE_AGENT_SAFE` defaults to OFF on Windows.
* `q512-p2q512` (pool) and the Qt GUI.
