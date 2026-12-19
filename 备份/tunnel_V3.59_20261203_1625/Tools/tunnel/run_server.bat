@echo off
rem ============================================================
rem  Tunnel server - runs on the PUBLIC server (Windows PC).
rem  Edit the variables below, then double-click this file.
rem
rem  Ports that must be reachable from outside:
rem    TUNNEL_PORT          device (MCU) connects here
rem    WEB_PORT             browser -> device's own web page or a camera, chosen by the
rem                         "forward target" saved on the device web page (one port only;
rem                         the camera ports 8081~8086 were removed 2026-11-30)
rem ============================================================
setlocal

set PY=python
set TUNNEL_PORT=7000
set WEB_PORT=8080

rem device token: must match the token on the device web page ("tunnel config")
rem generate: python -c "import secrets;print(secrets.token_hex(6))"
set TOKEN=9f3c7a1e5b2d

rem browser-side login. Leave WEB_USER empty to disable (NOT recommended on the internet).
rem camera addresses are not configured here: the device forwards to the cameras set on its own web page.
set WEB_USER=admin
set WEB_PASS=TESTfnwlw

cd /d "%~dp0"

%PY% tunnel_server.py ^
  --tunnel-port %TUNNEL_PORT% ^
  --web-port %WEB_PORT% ^
  --token %TOKEN% ^
  --web-user %WEB_USER% ^
  --web-pass %WEB_PASS%

echo.
echo server exited, press any key to close
pause >nul
