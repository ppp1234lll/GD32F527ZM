@echo off
rem ============================================================
rem  Tunnel server - runs on the PUBLIC server (Windows PC).
rem  Edit the variables below, then double-click this file.
rem
rem  Ports that must be reachable from outside:
rem    TUNNEL_PORT   device (MCU) connects here (7100)
rem    RAW_PORT      PC helper "摄像机原生预览助手" connects here (9090);
rem                  the browser only talks to the PC helper on 127.0.0.1,
rem                  never to this server directly.
rem
rem  2026-12-05: the 8080 web port and the --web-port/--web-user/--web-pass
rem  options were removed in V2.0 ("pure B"); passing them made the server
rem  refuse to start. TUNNEL_PORT corrected 7000 -> 7100 (what the devices use).
rem ============================================================
setlocal

set PY=python
set TUNNEL_PORT=7100
set RAW_PORT=9090

rem device token: must match the token in the device firmware / web page
rem ("tunnel config"); all devices share the same one.
rem generate: python -c "import secrets;print(secrets.token_hex(6))"
set TOKEN=9f3c7a1e5b2d

rem extra options, leave empty for defaults.
rem e.g. set EXTRA=--no-compress   (disable device->server compression for all devices)
set EXTRA=

cd /d "%~dp0"

%PY% tunnel_server.py --tunnel-port %TUNNEL_PORT% --raw-port %RAW_PORT% --token %TOKEN% %EXTRA%

echo.
echo server exited, press any key to close
pause >nul
