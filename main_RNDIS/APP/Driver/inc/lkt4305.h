/*
*********************************************************************************************************
*    函 数 名: LKT4305-GM 国密芯片驱动头文件
*    功能说明: lkt4305.h
*    形    参: V1.0
*    返 回 值: 声明 SPI4 APDU 交互与 SM4 加解密接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：按用户手册 APDU 协议实现 SM4 密钥写入与加解密
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _LKT4305_H_
#define _LKT4305_H_

#include "./SYSTEM/sys/sys.h"

#define LKT4305_OK         0
#define LKT4305_ERR       -1

void lkt4305_init(void);
uint8_t lkt4305_present(void);
int8_t lkt4305_sm4_set_key(const uint8_t *key16);
int8_t lkt4305_sm4_crypt(const uint8_t *in, uint16_t len, uint8_t *out, uint8_t encrypt);

#endif
/******************************************  (END OF FILE) **********************************************/
