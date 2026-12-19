/*
*********************************************************************************************************
*    函 数 名: LKT4305-GM 国密芯片驱动头文件
*    功能说明: lkt4305.h
*    形    参: V1.1
*    返 回 值: 声明 IIC/SPI 可切换 APDU 交互与 SM4 加解密、硬件自测接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：按用户手册 APDU 协议实现 SM4 密钥写入与加解密
*        V1.1    2026-12-08   zb/zh    新增 LKT_COMM_IIC/LKT_COMM_SPI 通信切换宏与 SM4 硬件自测声明
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _LKT4305_H_
#define _LKT4305_H_

#include "./SYSTEM/sys/sys.h"

#define LKT4305_OK         0
#define LKT4305_ERR       -1

/* 加密芯片正式通信接口：默认 IIC；切到 SPI 只需把 LKT_COMM_IFACE 改为 LKT_COMM_SPI */
#define LKT_COMM_IIC       1U
#define LKT_COMM_SPI       2U
#ifndef LKT_COMM_IFACE
#define LKT_COMM_IFACE     LKT_COMM_IIC
#endif

void lkt4305_init(void);
uint8_t lkt4305_present(void);
int8_t lkt4305_sm4_set_key(const uint8_t *key16);
int8_t lkt4305_sm4_crypt(const uint8_t *in, uint16_t len, uint8_t *out, uint8_t encrypt);
int8_t lkt4305_sm4_selftest(uint8_t *cipher16);

#endif
/******************************************  (END OF FILE) **********************************************/
