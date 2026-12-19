# 加密通信测试工具 v1.0.0

配套固件：通用版 **V3.61 及以后**（`main/APP/Driver/src/crypto.c` V1.2，只保留 SM4 + Base64 + `\n` 分帧）。
V3.61 已删除 AES/RSA；工具保留 AES/RSA 解密仅用于解析 V3.60 及以前的旧抓包。

工具用于平台侧：
- 接收设备加密上行帧（Base64 + `\n`），自动 Base64 解码、SM4 解密（AES/RSA 仅旧数据）；
- 解析 ASCII `##...##`、JSON 查询响应、二进制 `0F0F` 帧；
- 自动回 ACK（心跳 `0xFF`、上报 `0xE2`）；
- 下发平台指令（明文 `F0F0` 帧）；
- 离线解析/加密任意抓包内容；
- AES/SM4/RSA/CRC8 标准向量自检。

## 运行

**方式一（推荐）**：双击 `run.bat`。脚本会依次尝试系统 `python`、DSH 自带 Python。
要求 Python 3.8+，Windows 自带 tkinter 即可，无需安装第三方库。

**方式二**：命令行

```bat
python crypto_tester.py
```

无界面/自动化：

```bat
python crypto_tester.py --selftest
python crypto_tester.py --server --port 6012 --alg SM4 --mode ECB --key 31323334353637383930616263646566 --ack
python crypto_tester.py --parse samples\04_sm4_ecb_report.txt --alg SM4 --mode ECB --key 31323334353637383930616263646566
```

## 五分钟联调

1. 打开工具 → **参数配置** → 点 **SM4-ECB** 预设 → **应用参数**。
2. **通信测试** → 确认端口 `6012` → **启动监听**。窗口下方会显示本机 IPv4。
3. 设备网页 → **平台设置**：服务器1地址/端口改为本机 IP 和 `6012`。
4. 设备网页 → **加密配置**：加密使能=开启、算法=SM4、模式=ECB、密钥=`31323334353637383930616263646566` → 保存。
5. 等设备重连（或重启设备），工具收到 Base64 后自动解密并显示字段；心跳/上报会自动回 ACK。
6. 需要主动查询时，在 **④ 下发指令** 选择 `0xE2 立即上报`，设备 ID 会自动从收到帧填入，点 **发送**。

> 设备是 TCP 客户端，工具必须用 **TCP 服务器（模拟平台）** 模式先监听。  
> 当前固件下行不加密，平台下发必须用明文 `F0F0` 帧；上行全部加密（包括心跳和 RS485 透传）。设备上行帧头是 `0F0F`，平台下行帧头是 `F0F0`，不要混用。

![实时通信](gui_live.png)

## 文件

| 文件 | 说明 |
|---|---|
| `crypto_tester.py` | GUI 主程序 + CLI |
| `codec.py` | SM4 + Base64 / PKCS#7 / CRC8；AES/RSA 仅旧数据兼容 |
| `protocol.py` | 协议组包/解析、帧切分、指令表 |
| `net.py` | TCP 服务器/客户端 |
| `samples/` | 明文、SM4、心跳、JSON；AES/RSA 示例仅用于旧抓包 |
| `加密参数设置与测试说明.md` | 参数逐项说明、协议格式、测试计划、排错 |
| `run.bat` | 启动脚本 |

## 示例文件

`samples/` 下每个 `.txt` 第一段是 `# ` 注释，下面是可直接粘贴到“离线解析”的内容；对应参数 JSON 可在“参数配置 → 加载 JSON”载入。

- `04_sm4_ecb_report.txt` + `sample_params_sm4_ecb.json`（**当前固件**）
- `05_heartbeat_aes_ecb.txt`（心跳；AES 旧数据）
- `06_json_e3_aes_ecb.txt`（JSON；AES 旧数据）
- `02_aes_ecb_report.txt` / `03_aes_cbc_report.txt` / `07_rsa1024_report.txt`（仅旧抓包）

## 注意

- 本工具只用于测试，不替代平台正式解密服务。
- RSA 私钥 `D` 只用于解析旧抓包；V3.61 设备已不支持 RSA。
- 参数不一致时，最常见的现象是“Base64 能解开但 PKCS#7 填充无效”；勾选“自动识别算法”可辅助判断 SM4 的 ECB/CBC（AES/RSA 仅旧数据）。
- 固件安全建议见说明文档第 9 节。
- `samples/` 中的密钥、私钥、报文全部是**公开测试数据**，禁止用于生产。
