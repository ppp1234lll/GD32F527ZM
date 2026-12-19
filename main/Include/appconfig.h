/*
*********************************************************************************************************
*    函 数 名: 头文件汇总
*    功能说明: appconfig.h
*    形    参: V3.1
*    返 回 值: 当前使用头文件汇总
*    修改记录 :
*        版本号    日期        作者     说明
*        V1.0    2025-10-14  fengniao   首次发布
*        V1.1    2026-11-23  zb/zh      删除 configUSE_DEVIDE_TYPE_DEC 宏定义
*        V1.2    2026-11-23  zb/zh      485 改为单端口：总开关置1，删除 configUSE_RS485_CH2
*        V1.3    2026-11-23  zb/zh      新增 configUSE_DOOR 箱门状态上报(DS 字段)开关
*        V1.4    2026-11-23  zb/zh      新增 configUSE_AC220V_COUPLING 市电检测开关
*        V1.4    2026-11-23  zb/zh      新增 configUSE_KEY_PWR 12V适配器/断电检测(PWR_KEY)开关
*        V1.5    2026-11-23  zb/zh      configUSE_EXT_SIM 注释明确：控制 SIM 检测脚(PE1)读取与插拔监测
*        V1.6    2026-11-23  zb/zh      新增 configUSE_DC_IN 直流输入电压检测/报警开关
*        V1.7    2026-11-23  zb/zh      configUSE_MIU 扩展为漏电功能总开关（检测/报警 + MIU 字段上报）
*        V1.8    2026-11-23  zb/zh      新增 configUSE_BRANCH_PARAM 支路参数(CHV/CHA/POWER/ELEC)上报开关
*        V1.9    2026-11-23  zb/zh      configUSE_AC220V_VOLT 升级为市电电气量总开关(判断 + V/A/APOWER/AKW 上报 + 网页)
*        V2.0    2026-11-24  zb/zh      适配雅江改进板：关闭 configUSE_AC220V_COUPLING(PC3 已作加密芯片CS，无独立光耦输入)
*        V2.1    2026-11-25  zb/zh      configUSE_KEY_PWR 更正为电源测试按键 PWR-TST(PE7)，去掉"未分配管脚"旧注释
*        V2.2    2026-11-25  zb/zh      新增 configUSE_KEY_INPUT1/INPUT2 两路备用开关量输入(PF12/PF13)；
*                                       INPUT_3(PF14) 归防雷(configUSE_KEY_SPD)
*        V2.3    2026-11-27  zb/zh      新增 configUSE_ECM_TEST(1=仅验证ECM配置/拨号, 停用AT Socket业务)
*        V2.4    2026-11-27  zb/zh      新增 configUSE_ECM_COMM: 0=AT Socket(gsm.c) 1=USB ECM(gsm_ecm.c)
*        V2.5    2026-11-27  zb/zh      ECM 实现文件改名 gsm_ecm.c(原 ecm_comm.c)
*        V2.6    2026-12-01  zb/zh      新增 configUSE_OV5640 摄像头自检开关
*        V2.7    2026-12-02  zb/zh      新增 configUSE_DRIVER_SELFTEST 驱动自检开关(电磁锁/加密)
*        V2.8    2026-12-04  zb/zh      新增 configUSE_PHOTO_UPLOAD 图片上传开关(默认0：箱门抓拍只存SD卡不上传)
*        V2.9    2026-12-05  zb/zh      新增 configUSE_TUNNEL_LOG / configUSE_ECM_LOG(屏蔽 4G 隧道与 ECM/USB 调试打印)、
*                                      configUSE_PLATFORM_TX_DUMP / configUSE_PLATFORM_RX_DUMP(只打印 4G 收发原始报文)
*        V3.0    2026-12-07  zb/zh      平台通信 TX/RX 报文打印关闭; OTA/日志上报/Web 日志 dump 打印保持开启
*        V3.1    2026-12-08  zb/zh      新增 configUSE_CRYPTO_TX_DUMP：打印加密后实际发送的字节(本地测试用)
*    Copyright (C), 2015-2020,
*********************************************************************************************************
*/
#ifndef _APPCONFIG_H_
#define _APPCONFIG_H_

/*
*********************************************************************************************************
*                                       功能选择
*********************************************************************************************************
*/
#define configUSE_DEVICE_TYPE           1 // 设备类型

#define configUSE_EXT_LED               0 // 外接指示灯
#define configUSE_MIU                   1 // 漏电功能
#define configUSE_DOOR                  1 // 箱门状态上报(DS 字段)
#define configUSE_KEY_WATER             1 // 水浸检测
#define configUSE_KEY_SPD               1 // 防雷检测
#define configUSE_KEY_INPUT1            1 // 备用开关量输入1 INPUT_1
#define configUSE_KEY_INPUT2            1 // 备用开关量输入2 INPUT_2
#define configUSE_LN_PGND               1 // 零火反接 缺地检测
#define configUSE_KEY_PWR               1 // 电源测试按键(PWR-TST)

// 电器参数测量
#define configUSE_RELAY                 1 // 继电器状态上报(RELAY 字段)
#define configUSE_BRANCH_PARAM          1 // 支路参数上报(CHV/CHA/POWER/ELEC 字段)
#define configUSE_AC220V_VOLT           1 // 市电电气量总开关(电压/电流/功率/电量)

// 地震局检测设备
#define configUSE_AC220V_COUPLING       0 // 市电检测
#define configUSE_DC_IN                 0 // 直流输入检测(PC0 ADC)：0=不采集不报警 1=采集并按12/24/48V档位报警

// 485通信
#define configUSE_RS485                 1 // 485通信(总开关, 为0时485关闭, 本板仅1路485)
#define configUSE_RS485_CH1             (configUSE_RS485) // 485端口1(串口2: TX PD8 / RX PD9 / RE PD10)

#define configUSE_RS485_TRANSPARENT     1 // 使用485透传
#define configUSE_SUN_POWER             0 // 使用太阳能板

// 232通信
#define configUSE_RS232                 0 // 232串口(串口3: TX PC10 / RX PC11)

//传感器
#define configUSE_AHT20                 1 // 温湿度检测
#define configUSE_TILT                  1 // 倾斜度检测
#define configUSE_CHIP_ORIENTATION      0 // 芯片放置方向(0：水平，1：垂直)
#define configUSE_EXT_FAN               1 // 外接风扇
#define configUSE_EXT_GPS               1 // 北斗定位

// 4G模块
#define configUSE_EXT_SIM               0 // SIM卡检测：1=启用GPRS.c的SIM检测脚(PE1)读卡/监测插拔 0=不检测，固定选外部卡

#define configUSE_ECM_COMM              1 // 4G数据通道：0=AT指令Socket(gsm.c, 原方案) 1=USB ECM网卡(gsm_ecm.c)
#define configUSE_ECM_TEST              0 // 4G验证模式：1=仅验证ECM配置/拨号(停用业务链路) 0=正常运行
#if (configUSE_ECM_COMM == 1) && (configUSE_ECM_TEST == 1)
#error "configUSE_ECM_COMM 与 configUSE_ECM_TEST 不能同时为 1"
#endif

// 摄像头
#define configUSE_OV5640                1 // OV5640 摄像头自检：0=不启用 1=启动时执行 ID/初始化自检(测试用)
#define configUSE_PHOTO_UPLOAD          0 // 图片上传：0=箱门抓拍只存SD卡不上传 1=抓拍后按日志通道上传平台

// 驱动自检：0=不执行 1=启动时执行电磁锁点动与加密模块自检(调试用)
#define configUSE_DRIVER_SELFTEST       0

// SD卡
#define configUSE_SDCARD                1 

// 空气开关检测
#define configUSE_KEY_MCB               0 // 空气开关检测
#if (configUSE_KEY_MCB == 1) // 只能选择一种检测方式
    #define configUSE_KEY_MCB_COUPLING    0  // 使用光耦检测
    #define configUSE_KEY_MCB_METRIC_CHIP 1  // 使用计量芯片
#endif



/*  
*********************************************************************************************************
*                                       DEBUG调试
*********************************************************************************************************
*/

/* 4G 隧道/ECM/USB 调试打印总开关: 串口只留给平台报文时全部设 0
   隧道侧(cam_tunnel.c)连连接/断开/统计行一起关; ECM 侧保留 server connected/disconnected 等链路事件,
   只关 [ECMSTAT] 汇总与收包轮询/写阻塞等诊断 */
#define configUSE_TUNNEL_LOG            1   // 4G 隧道运行日志([TUNNEL] connected/alive/重连原因等)
#define configUSE_ECM_LOG               0   // ECM 诊断([ECMSTAT]、recv poll stalled、netconn_write blocked 等)

/* 平台通信报文打印: 只打印走 4G 通道的收发原始数据(可打印字符直接出文本, 否则出 HEX)
   接收侧受 COM_FRAME_MAX(100 字节)限制, 单帧最长约 200 字符十六进制 */
#define configUSE_PLATFORM_TX_DUMP      0   // 发给平台的报文(加密前的原始帧): 关闭
#define configUSE_PLATFORM_RX_DUMP      0   // 平台下发的指令(收到的完整帧): 关闭
#define configUSE_CRYPTO_TX_DUMP        1   // 加密后实际发给平台的字节: 本地测试打开，正式发布前置 0



#endif
/*****************************************  (END OF FILE) *********************************************/

