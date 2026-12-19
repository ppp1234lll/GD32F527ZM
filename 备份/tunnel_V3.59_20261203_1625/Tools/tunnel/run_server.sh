#!/usr/bin/env bash
# ============================================================
#  隧道服务器启动脚本 —— 运行在【公网云服务器】(Linux) 上
#
#  需要从外网访问的端口:
#    TUNNEL_PORT        设备(MCU)主动连接这个端口
#    WEB_PORT           浏览器打开这个端口 -> 按设备网页"4G隧道"页保存的"转发目标"转到设备自身的 web 或某台摄像机
#                       (一次只转发一个通道, 只开这一个端口; 2026-11-30 删除原来的摄像机端口 8081~8086)
#
#  用法:  chmod +x run_server.sh && ./run_server.sh
#  后台常驻请用 systemd, 见《部署手册.md》
# ============================================================
cd "$(dirname "$0")" || exit 1

PY=python3
TUNNEL_PORT=7000
WEB_PORT=8080

# 设备鉴权令牌: 必须与设备网页"隧道配置"页里的令牌完全一致
# 生成方法: python3 -c "import secrets;print(secrets.token_hex(6))"
TOKEN=9f3c7a1e5b2d

# 浏览器访问账号(第一道门)。公网部署必须设置, 否则任何知道端口的人都能连到设备和摄像机。
# 摄像机自己的登录框(第二道门)由摄像机校验, 两套账号互不影响。
WEB_USER=admin
WEB_PASS=TESTfnwlw

exec "$PY" tunnel_server.py \
  --tunnel-port "$TUNNEL_PORT" \
  --web-port "$WEB_PORT" \
  --token "$TOKEN" \
  --web-user "$WEB_USER" \
  --web-pass "$WEB_PASS"
