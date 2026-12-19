#!/usr/bin/env bash
# ============================================================
#  隧道服务器启动脚本 —— 运行在【隧道服务器】(Linux) 上, 云服务器和公司自建服务器用法相同
#
#  需要从外网访问的端口:
#    TUNNEL_PORT        设备(MCU)主动连接这个端口 (7100)
#    RAW_PORT           PC 助手"摄像机原生预览助手"连接这个端口 (9090);
#                       浏览器只访问 PC 助手的 127.0.0.1, 不直接连服务器
#
#  2026-12-05 更正: 8080 web 端口和 --web-user/--web-pass 已在 V2.0"纯净 B"
#  方案中删除, 旧参数会让服务器拒绝启动; 端口 7000 改为设备实际使用的 7100。
#
#  用法(前台试运行):  bash run_server.sh
#  后台常驻: 同目录的 tunnel.service(systemd 服务单元)调用的就是本文件:
#            cp tunnel.service /etc/systemd/system/
#            systemctl daemon-reload && systemctl enable --now tunnel
#  端口、token 只在本文件里改, tunnel.service 不用动。详细步骤见《部署手册.md》
# ============================================================
cd "$(dirname "$0")" || exit 1

PY=python3
TUNNEL_PORT=7100
RAW_PORT=9090

# 设备鉴权令牌: 必须与设备固件/网页"隧道配置"里的令牌完全一致 (10000 台相同)
# 生成方法: python3 -c "import secrets;print(secrets.token_hex(6))"
TOKEN=9f3c7a1e5b2d

# 额外选项, 默认留空。例如不想要"设备->服务器"方向压缩: EXTRA="--no-compress"
EXTRA=""

exec "$PY" tunnel_server.py \
  --tunnel-port "$TUNNEL_PORT" \
  --raw-port "$RAW_PORT" \
  --token "$TOKEN" $EXTRA
