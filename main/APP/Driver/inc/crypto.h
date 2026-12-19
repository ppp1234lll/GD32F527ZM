/*
*********************************************************************************************************
*    函 数 名: 平台上行报文加密模块头文件
*    功能说明: crypto.h
*    形    参: V1.3
*    返 回 值: 声明算法配置、SM4 加密与 '##...##' 分帧接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：SM4(LKT4305)/软件AES/软件RSA + Base64 + '\n'分隔符
*        V1.1    2026-12-03   zb/zh    删除 AES/RSA，只保留 SM4(LKT4305)；
*                                      crypto_param_t 删除 RSA N/E/D 字段，参数文件仅保留 SM4 密钥/IV
*        V1.2    2026-12-08   zb/zh    crypto_wrap_frame() 输出改为 '##' + Base64 + '##' + '\n'
*        V1.3    2026-12-08   zb/zh    删除尾部 '\n'，输出固定为 '##' + Base64 + '##'
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _CRYPTO_H_
#define _CRYPTO_H_

#include "./SYSTEM/sys/sys.h"

#define CRYPTO_ALG_OFF          0
#define CRYPTO_ALG_SM4          1

#define CRYPTO_MODE_ECB         0
#define CRYPTO_MODE_CBC         1

#define CRYPTO_KEY_HEX_LEN      32      /* 16 字节密钥的十六进制串 */

typedef struct
{
    uint8_t enable;                              /* 0-明文 1-加密 */
    uint8_t alg;                                 /* CRYPTO_ALG_xxx */
    uint8_t mode;                                /* ECB/CBC */
    uint8_t reserved;
    char key_hex[CRYPTO_KEY_HEX_LEN + 1];        /* SM4 密钥(hex) */
    char iv_hex[CRYPTO_KEY_HEX_LEN + 1];         /* CBC 初始向量(hex) */
} crypto_param_t;

void crypto_init(void);
crypto_param_t *crypto_get_param(void);
int8_t crypto_set_param(const crypto_param_t *param);
void crypto_get_default_param(crypto_param_t *param);

/* 加密并转为 '##' + Base64 + '##' 帧；输出写入 out，返回输出长度；失败返回 0 */
uint16_t crypto_wrap_frame(const uint8_t *in, uint16_t in_len, uint8_t *out, uint16_t out_cap);
uint8_t crypto_is_enabled(void);
const char *crypto_alg_name(void);
uint8_t crypto_chip_ok(void);

/* 测试：SM4 芯片回环 + Base64 分帧 */
void crypto_test(void);

#endif
/******************************************  (END OF FILE)  **********************************************/
