/*
*********************************************************************************************************
*    函 数 名: 平台上行报文加密模块头文件
*    功能说明: crypto.h
*    形    参: V1.0
*    返 回 值: 声明算法配置、SM4/AES/RSA 加密与 Base64 分帧接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：SM4(LKT4305)/软件AES/软件RSA + Base64 + '\n'分隔符
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _CRYPTO_H_
#define _CRYPTO_H_

#include "./SYSTEM/sys/sys.h"

#define CRYPTO_ALG_OFF          0
#define CRYPTO_ALG_SM4          1
#define CRYPTO_ALG_AES          2
#define CRYPTO_ALG_RSA          3

#define CRYPTO_MODE_ECB         0
#define CRYPTO_MODE_CBC         1

#define CRYPTO_KEY_HEX_LEN      32      /* 16 字节密钥的十六进制串 */
#define CRYPTO_RSA_HEX_LEN      256     /* 最大 1024bit 模数/私钥的十六进制串 */
#define CRYPTO_RSA_E_HEX_LEN    32      /* 最大 128bit 公钥指数的十六进制串 */

typedef struct
{
    uint8_t enable;                              /* 0-明文 1-加密 */
    uint8_t alg;                                 /* CRYPTO_ALG_xxx */
    uint8_t mode;                                /* ECB/CBC（RSA 忽略） */
    uint8_t reserved;
    char key_hex[CRYPTO_KEY_HEX_LEN + 1];        /* SM4/AES 密钥(hex) */
    char iv_hex[CRYPTO_KEY_HEX_LEN + 1];         /* CBC 初始向量(hex) */
    char rsa_n_hex[CRYPTO_RSA_HEX_LEN + 1];      /* RSA 模数 N(hex) */
    char rsa_e_hex[CRYPTO_RSA_E_HEX_LEN + 1];    /* RSA 公钥指数 E(hex) */
    char rsa_d_hex[CRYPTO_RSA_HEX_LEN + 1];      /* RSA 私钥指数 D(hex, 仅供自检) */
} crypto_param_t;

void crypto_init(void);
crypto_param_t *crypto_get_param(void);
int8_t crypto_set_param(const crypto_param_t *param);
void crypto_get_default_param(crypto_param_t *param);

/* 加密并转为 Base64+'\n' 帧；输出写入 out，返回输出长度；失败返回 0 */
uint16_t crypto_wrap_frame(const uint8_t *in, uint16_t in_len, uint8_t *out, uint16_t out_cap);
uint8_t crypto_is_enabled(void);
const char *crypto_alg_name(void);
uint8_t crypto_chip_ok(void);

/* 测试：自检向量 + 分片帧格式 */
void crypto_test(void);

#endif
/******************************************  (END OF FILE) **********************************************/
