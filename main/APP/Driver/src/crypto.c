/*
*********************************************************************************************************
*    函 数 名: 平台上行报文加密模块
*    功能说明: crypto.c
*    形    参: V1.9
*    返 回 值: 可选 SM4(LKT4305-GM) 加密 + Base64 编码 + '##...##' 外层定界
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：按平台流程 加密->Base64->'\n'，支持算法切换与参数保存/网页配置
*        V1.1    2026-12-03   zb/zh    修复 AES 逐块加密栈溢出/尾块填充、Base64 '=' 填充、RSA 大数模乘/模幂/返回值溢出、
*                                      默认密钥补全为 32 hex、SM4 按 240B 分块并补齐 CBC、加互斥保护与自检越界打印
*        V1.2    2026-12-03   zb/zh    删除软件 AES 与软件 RSA，只保留 SM4(LKT4305)；
*                                      自检改为 SM4 芯片回环 + Base64，不再依赖 AES 测试向量
*        V1.3    2026-12-05   zb/zh    增加 SM4 密钥写入结果打印(芯片在线但写密钥失败/skipped)，定位"芯片离线/全丢帧"
*        V1.4    2026-12-08   zb/zh    默认启用 SM4；启动时强制 enable=1，确保平台上行报文走芯片硬件加密
*        V1.5    2026-12-08   zb/zh    SM4 回环失败时总体自检结果同步置为 FAIL
*        V1.6    2026-12-08   zb/zh    SM4 自测改用驱动层 selftest 接口并打印芯片加密结果
*        V1.7    2026-12-08   zb/zh    移除强制 enable=1，默认关闭加密；仅在 enable=1 时写密钥并加密上行报文
*        V1.8    2026-12-08   zb/zh    加密帧外层增加 ##...## 定界符(后跟 \n)，便于 Netty 按完整包切分
*        V1.9    2026-12-08   zb/zh    按用户要求删除尾部 \n，加密帧格式固定为 ##<Base64>##
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/crypto.h"
#include "./Driver/inc/lkt4305.h"
#include "main.h"
#include "./User/inc/save.h"

#define CRYPTO_SM4_MAX_CHUNK    240U    /* LKT4305 单次 SM4 APDU 上限(16 字节倍数) */

static crypto_param_t s_param;
static uint8_t s_chip_ok = 0;
static SemaphoreHandle_t s_crypto_mutex = NULL;

static void crypto_lock(void)
{
    if ((s_crypto_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreTake(s_crypto_mutex, portMAX_DELAY);
    }
}

static void crypto_unlock(void)
{
    if ((s_crypto_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreGive(s_crypto_mutex);
    }
}

/* ===================== 十六进制工具 ===================== */
static int8_t hex_nibble(char c)
{
    if ((c >= '0') && (c <= '9')) return (int8_t)(c - '0');
    if ((c >= 'a') && (c <= 'f')) return (int8_t)(c - 'a' + 10);
    if ((c >= 'A') && (c <= 'F')) return (int8_t)(c - 'A' + 10);
    return -1;
}

static uint16_t hex_to_bytes(const char *hex, uint8_t *out, uint16_t cap)
{
    uint16_t i = 0, n = 0;
    uint8_t hi, lo;

    if (hex == 0) return 0;
    while ((hex[n] != 0) && (hex[n + 1] != 0) && (n < cap * 2))
    {
        hi = (uint8_t)hex_nibble(hex[n]);
        lo = (uint8_t)hex_nibble(hex[n + 1]);
        if ((hi > 15) || (lo > 15)) return 0;
        out[i++] = (uint8_t)((hi << 4) | lo);
        n += 2;
    }
    return i;
}

/* ===================== Base64 ===================== */
static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static uint16_t crypto_b64_encode(const uint8_t *in, uint16_t len, char *out)
{
    uint16_t i = 0, j = 0;

    while (i < len)
    {
        uint16_t rem = (uint16_t)(len - i);
        uint8_t a = in[i++];
        uint8_t b = (rem > 1U) ? in[i++] : 0U;
        uint8_t c = (rem > 2U) ? in[i++] : 0U;

        out[j++] = s_b64[a >> 2];
        out[j++] = s_b64[((a & 0x03U) << 4) | (b >> 4)];
        out[j++] = (rem > 1U) ? s_b64[((b & 0x0FU) << 2) | (c >> 6)] : '=';
        out[j++] = (rem > 2U) ? s_b64[c & 0x3FU] : '=';
    }
    out[j] = 0;
    return j;
}

/* ===================== 对外接口 ===================== */
void crypto_get_default_param(crypto_param_t *param)
{
    memset(param, 0, sizeof(crypto_param_t));
    param->enable = 0;
    param->alg = CRYPTO_ALG_SM4;
    param->mode = CRYPTO_MODE_ECB;
    /* 16 字节默认密钥("1234567890abcdef")的 32 位十六进制表示 */
    strcpy(param->key_hex, "31323334353637383930616263646566");
    strcpy(param->iv_hex, "00000000000000000000000000000000");
}

void crypto_init(void)
{
    if (s_crypto_mutex == NULL)
    {
        s_crypto_mutex = xSemaphoreCreateMutex();
    }

    crypto_get_default_param(&s_param);
    (void)save_read_crypto_param_function(&s_param);
    /* 加密开关完全由存储参数决定；默认关闭，只有 enable=1 时才写密钥并加密上行报文 */

    lkt4305_init();
    s_chip_ok = lkt4305_present();
    if ((crypto_is_enabled() != 0U) && (s_chip_ok != 0U) &&
        (strlen(s_param.key_hex) == CRYPTO_KEY_HEX_LEN))
    {
        uint8_t key[16];
        if (hex_to_bytes(s_param.key_hex, key, 16) == 16)
        {
            /* 密钥写失败时芯片仍算"在线"，但后续加解密全部返回 -1(表现为丢帧)，必须打出来 */
            if (lkt4305_sm4_set_key(key) != 0)
                printf("[CRYPTO] set_key FAIL (chip online, key write rejected)\r\n");
        }
        else
        {
            printf("[CRYPTO] key_hex not hex, skip set_key\r\n");
        }
    }
    else if (s_chip_ok != 0U)
    {
        printf("[CRYPTO] key_hex len=%u (need 32), skip set_key\r\n", (unsigned)strlen(s_param.key_hex));
    }
    printf("[CRYPTO] chip=%s alg=%d enable=%d\r\n", s_chip_ok ? "OK" : "NO", s_param.alg, s_param.enable);
}

crypto_param_t *crypto_get_param(void) { return &s_param; }

int8_t crypto_set_param(const crypto_param_t *param)
{
    int8_t ret = 0;

    if (param == 0) return -1;
    crypto_lock();
    memcpy(&s_param, param, sizeof(crypto_param_t));
    if (save_stroage_crypto_param_function(&s_param) != 0)
    {
        ret = -1;
    }
    else if ((crypto_is_enabled() != 0U) && (s_chip_ok != 0U) &&
             (strlen(s_param.key_hex) == CRYPTO_KEY_HEX_LEN))
    {
        uint8_t key[16];
        if (hex_to_bytes(s_param.key_hex, key, 16) == 16)
        {
            if (lkt4305_sm4_set_key(key) != 0)
                printf("[CRYPTO] set_key FAIL (new param kept, chip rejected key)\r\n");
        }
    }
    crypto_unlock();
    return ret;
}

uint8_t crypto_is_enabled(void) { return (uint8_t)((s_param.enable != 0) && (s_param.alg == CRYPTO_ALG_SM4)); }
uint8_t crypto_chip_ok(void) { return s_chip_ok; }

const char *crypto_alg_name(void)
{
    switch (s_param.alg)
    {
        case CRYPTO_ALG_SM4: return "SM4";
        default: return "OFF";
    }
}

uint16_t crypto_wrap_frame(const uint8_t *in, uint16_t in_len, uint8_t *out, uint16_t out_cap)
{
    /* 静态缓冲：发送任务栈仅 4KB，不能放中间缓冲；由 s_crypto_mutex 串行保护，Base64 直写 out 省 4.1KB */
    static uint8_t cipher[3072];
    uint16_t cipher_len = 0;
    uint16_t b64_len, n, i;
    uint16_t ret = 0;

    if ((in == 0) || (out == 0) || (in_len == 0)) return 0;

    crypto_lock();

    if (crypto_is_enabled() == 0)
    {
        /* 未使能：保持原平台帧格式（尾部 ## 与 CRC 由组包层负责），不额外加分隔符 */
        if (in_len <= out_cap)
        {
            memcpy(out, in, in_len);
            ret = in_len;
        }
        crypto_unlock();
        return ret;
    }

    if ((s_param.alg != CRYPTO_ALG_SM4) ||
        ((s_param.mode != CRYPTO_MODE_ECB) && (s_param.mode != CRYPTO_MODE_CBC)))
    {
        goto EXIT;
    }

    {
        uint16_t pad = (uint16_t)(16U - (in_len % 16U));
        uint32_t total32 = (uint32_t)in_len + pad;
        uint16_t total = (uint16_t)total32;
        uint16_t off;

        if (total32 > sizeof(cipher)) goto EXIT;
        if (s_chip_ok == 0U) goto EXIT;

        for (i = 0; i < in_len; i++) cipher[i] = in[i];
        for (i = 0; i < pad; i++) cipher[in_len + i] = (uint8_t)pad;

        if (s_param.mode == CRYPTO_MODE_CBC)
        {
            uint8_t prev[16];
            uint8_t j;
            if (hex_to_bytes(s_param.iv_hex, prev, 16) != 16) goto EXIT;
            for (off = 0; off < total; off += 16U)
            {
                for (j = 0; j < 16U; j++) cipher[off + j] = (uint8_t)(cipher[off + j] ^ prev[j]);
                if (lkt4305_sm4_crypt(cipher + off, 16U, cipher + off, 1) != 0) goto EXIT;
                memcpy(prev, cipher + off, 16U);
            }
        }
        else
        {
            /* ECB 按芯片单包上限 240 字节分块加密 */
            for (off = 0; off < total; off = (uint16_t)(off + CRYPTO_SM4_MAX_CHUNK))
            {
                uint16_t chunk = (uint16_t)(total - off);
                if (chunk > CRYPTO_SM4_MAX_CHUNK) chunk = CRYPTO_SM4_MAX_CHUNK;
                if (lkt4305_sm4_crypt(cipher + off, chunk, cipher + off, 1) != 0) goto EXIT;
            }
        }
        cipher_len = total;
    }

    b64_len = (uint16_t)(((uint32_t)(cipher_len + 2U) / 3U) * 4U);
    /* 外层定界：'##' + Base64 + '##'，共增加 4 字节 */
    if ((uint32_t)b64_len + 4U > out_cap) goto EXIT;
    out[0] = '#';
    out[1] = '#';
    n = crypto_b64_encode(cipher, cipher_len, (char *)out + 2);
    out[n + 2U] = '#';
    out[n + 3U] = '#';
    ret = (uint16_t)(n + 4U);

EXIT:
    crypto_unlock();
    return ret;
}

/* 自检：Base64 固定向量 + 当前密钥的 SM4 芯片硬件回环 */
void crypto_test(void)
{
    char b64[32];
    uint8_t ok = 1;
    uint8_t cipher[16];
    uint16_t n;

    n = crypto_b64_encode((const uint8_t *)"1234567890abcdef", 16, b64);
    if ((n != 24U) || (strcmp(b64, "MTIzNDU2Nzg5MGFiY2RlZg==") != 0))
    {
        ok = 0;
    }
    printf("[CRYPTO] base64 self-test %s\r\n", ok ? "PASS" : "FAIL");

    if (crypto_is_enabled() == 0U)
    {
        printf("[CRYPTO] SM4 loopback SKIP (disabled)\r\n");
    }
    else if (s_chip_ok != 0U)
    {
        if (lkt4305_sm4_selftest(cipher) == 0)
        {
            printf("[CRYPTO] SM4 loopback PASS, enc=");
            for (n = 0U; n < 16U; n++) printf("%02X", (unsigned)cipher[n]);
            printf("\r\n");
        }
        else
        {
            ok = 0;
            printf("[CRYPTO] SM4 loopback FAIL\r\n");
        }
    }
    else
    {
        ok = 0;
        printf("[CRYPTO] SM4 loopback SKIP (chip offline)\r\n");
    }

    printf("[CRYPTO] self-test %s, chip=%s\r\n", ok ? "PASS" : "FAIL", s_chip_ok ? "OK" : "NO");
}
/******************************************  (END OF FILE)  **********************************************/
