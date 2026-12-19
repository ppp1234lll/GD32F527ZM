/*
*********************************************************************************************************
*    函 数 名: 平台上行报文加密模块
*    功能说明: crypto.c
*    形    参: V1.0
*    返 回 值: SM4(LKT4305-GM)/软件AES/软件RSA 加密 + Base64 编码 + '\n' 分隔符
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：按平台流程 加密->Base64->'\n'，支持算法切换与参数保存/网页配置
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/crypto.h"
#include "./Driver/inc/lkt4305.h"
#include "main.h"
#include "./User/inc/save.h"

static crypto_param_t s_param;
static uint8_t s_chip_ok = 0;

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

/* ===================== AES-128 ===================== */
static const uint8_t s_sbox[256] = {
0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

static const uint8_t s_inv_sbox[256] = {
0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d};

static const uint8_t s_rcon[10] = {
0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

#define XTIME(x) ((uint8_t)(((x) << 1) ^ (((x) & 0x80) ? 0x1b : 0x00)))

static void aes_key_expand(const uint8_t key[16], uint8_t rk[176])
{
    uint8_t t[4];
    uint16_t i, j;

    memcpy(rk, key, 16);
    for (i = 16; i < 176; i += 4)
    {
        for (j = 0; j < 4; j++) t[j] = rk[i - 4 + j];
        if (i % 16 == 0)
        {
            uint8_t tmp = t[0];
            t[0] = (uint8_t)(s_sbox[t[1]] ^ s_rcon[i / 16 - 1]);
            t[1] = s_sbox[t[2]];
            t[2] = s_sbox[t[3]];
            t[3] = s_sbox[tmp];
        }
        for (j = 0; j < 4; j++) rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
    }
}

static void aes_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    uint8_t r, c, i;

    for (i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);

    for (r = 1; r < 10; r++)
    {
        /* SubBytes + ShiftRows */
        for (c = 0; c < 4; c++)
            for (i = 0; i < 4; i++)
                t[c * 4 + i] = s_sbox[s[((i + c) & 3) * 4 + c]];
        /* MixColumns */
        for (c = 0; c < 4; c++)
        {
            uint8_t *p = t + c * 4;
            uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            uint8_t x = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
            p[0] = (uint8_t)(a0 ^ x ^ XTIME((uint8_t)(a0 ^ a1)));
            p[1] = (uint8_t)(a1 ^ x ^ XTIME((uint8_t)(a1 ^ a2)));
            p[2] = (uint8_t)(a2 ^ x ^ XTIME((uint8_t)(a2 ^ a3)));
            p[3] = (uint8_t)(a3 ^ x ^ XTIME((uint8_t)(a3 ^ a0)));
        }
        /* AddRoundKey */
        for (i = 0; i < 16; i++) s[i] = (uint8_t)(t[i] ^ rk[r * 16 + i]);
    }

    for (c = 0; c < 4; c++)
        for (i = 0; i < 4; i++)
            t[c * 4 + i] = s_sbox[s[((i + c) & 3) * 4 + c]];
    for (i = 0; i < 16; i++) out[i] = (uint8_t)(t[i] ^ rk[160 + i]);
}

static void inv_shift_rows(const uint8_t in[16], uint8_t out[16])
{
    uint8_t c, i;
    for (c = 0; c < 4; c++)
        for (i = 0; i < 4; i++)
            out[((i + c) & 3) * 4 + c] = in[c * 4 + i];
}

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b)
    {
        if (b & 1) r = (uint8_t)(r ^ a);
        a = XTIME(a);
        b >>= 1;
    }
    return r;
}

static void aes_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    uint8_t r, c, i;

    for (i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[160 + i]);

    for (r = 9; r >= 1; r--)
    {
        inv_shift_rows(s, t);
        for (i = 0; i < 16; i++) s[i] = s_inv_sbox[t[i]];
        for (i = 0; i < 16; i++) s[i] = (uint8_t)(s[i] ^ rk[r * 16 + i]);
        for (c = 0; c < 4; c++)
        {
            uint8_t *p = s + c * 4;
            uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            p[0] = (uint8_t)(gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3,9));
            p[1] = (uint8_t)(gmul(a0,9)  ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13));
            p[2] = (uint8_t)(gmul(a0,13) ^ gmul(a1,9)  ^ gmul(a2,14) ^ gmul(a3,11));
            p[3] = (uint8_t)(gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2,9)  ^ gmul(a3,14));
        }
    }

    inv_shift_rows(s, t);
    for (i = 0; i < 16; i++) out[i] = (uint8_t)(s_inv_sbox[t[i]] ^ rk[i]);
}

static int8_t crypto_aes_encrypt(const uint8_t *in, uint16_t len, uint8_t *out)
{
    uint8_t rk[176], iv[16], prev[16], blk[16];
    uint16_t i, pad = (uint16_t)(16 - (len % 16));
    uint8_t key[16];

    if (hex_to_bytes(s_param.key_hex, key, 16) != 16) return -1;
    aes_key_expand(key, rk);
    memset(iv, 0, sizeof(iv));
    if (s_param.mode == CRYPTO_MODE_CBC)
    {
        if (hex_to_bytes(s_param.iv_hex, iv, 16) != 16) return -1;
    }
    memcpy(prev, iv, 16);

    for (i = 0; i < len; i++) blk[i] = in[i];
    for (i = 0; i < pad; i++) blk[len + i] = (uint8_t)pad;

    for (i = 0; i < (uint16_t)(len + pad); i += 16)
    {
        uint8_t j;
        if (s_param.mode == CRYPTO_MODE_CBC)
            for (j = 0; j < 16; j++) blk[j] = (uint8_t)(blk[j] ^ prev[j]);
        aes_encrypt_block(rk, blk, out + i);
        if (s_param.mode == CRYPTO_MODE_CBC) memcpy(prev, out + i, 16);
        if (i + 16 < (uint16_t)(len + pad)) memcpy(blk, in + i + 16, 16);
    }
    return 0;
}

/* ===================== RSA（最大 1024bit，PKCS#1 v1.5） ===================== */
#define BN_LIMBS        32
typedef struct { uint32_t v[BN_LIMBS]; uint16_t n; } bn_t;

static void bn_clear(bn_t *a) { memset(a, 0, sizeof(bn_t)); }

static void bn_from_hex(const char *hex, bn_t *a)
{
    uint16_t i = 0, len;
    uint8_t nib[BN_LIMBS * 8];
    uint16_t n = 0;

    bn_clear(a);
    len = (uint16_t)strlen(hex);
    if (len > BN_LIMBS * 8) len = BN_LIMBS * 8;
    while ((n < BN_LIMBS * 8) && (i + 1 < len))
    {
        int8_t hi = hex_nibble(hex[i]), lo = hex_nibble(hex[i + 1]);
        if ((hi < 0) || (lo < 0)) break;
        nib[n++] = (uint8_t)((hi << 4) | lo);
        i += 2;
    }
    while ((n > 0) && (nib[n - 1] == 0)) n--;
    a->n = (uint16_t)((n + 3) / 4);
    for (i = 0; i < n; i++)
    {
        uint16_t idx = i / 4;
        a->v[idx] |= (uint32_t)nib[n - 1 - i] << ((i % 4) * 8);
    }
}

static uint16_t bn_bytes(const bn_t *a)
{
    uint32_t top;
    uint16_t bits;
    if (a->n == 0) return 1;
    top = a->v[a->n - 1];
    bits = (uint16_t)((a->n - 1) * 32);
    while (top) { bits++; top >>= 1; }
    return (uint16_t)((bits + 7) / 8);
}

static void bn_to_bytes(const bn_t *a, uint8_t *out, uint16_t cap)
{
    uint16_t i, k = bn_bytes(a);
    if (k > cap) k = cap;
    memset(out, 0, cap);
    for (i = 0; i < k; i++)
    {
        uint16_t byte_idx = k - 1 - i;
        uint16_t limb = byte_idx / 4;
        out[i] = (uint8_t)(a->v[limb] >> ((byte_idx % 4) * 8));
    }
}

static int8_t bn_cmp(const bn_t *a, const bn_t *b)
{
    int16_t i;
    if (a->n != b->n) return (a->n > b->n) ? 1 : -1;
    for (i = (int16_t)a->n - 1; i >= 0; i--)
        if (a->v[i] != b->v[i]) return (a->v[i] > b->v[i]) ? 1 : -1;
    return 0;
}

static void bn_sub(bn_t *a, const bn_t *b)
{
    int16_t i;
    uint64_t borrow = 0;
    for (i = 0; i < (int16_t)a->n; i++)
    {
        uint64_t bv = (i < (int16_t)b->n) ? b->v[i] : 0;
        uint64_t x = (uint64_t)a->v[i] - bv - borrow;
        a->v[i] = (uint32_t)x;
        borrow = (x >> 63) & 1;
    }
    while ((a->n > 0) && (a->v[a->n - 1] == 0)) a->n--;
}

static void bn_shl1(bn_t *a)
{
    int16_t i;
    uint32_t carry = 0;
    for (i = 0; i < (int16_t)a->n; i++)
    {
        uint32_t nx = a->v[i] >> 31;
        a->v[i] = (uint32_t)((a->v[i] << 1) | carry);
        carry = nx;
    }
    if (carry && (a->n < BN_LIMBS)) a->v[a->n++] = carry;
}

static int8_t bn_bit(const bn_t *a, uint16_t pos)
{
    return (pos >= a->n * 32) ? 0 : (int8_t)((a->v[pos / 32] >> (pos % 32)) & 1);
}

static void bn_mul(const bn_t *a, const bn_t *b, bn_t *r)
{
    uint16_t i, j;
    bn_clear(r);
    if ((a->n == 0) || (b->n == 0)) return;
    for (i = 0; i < a->n; i++)
    {
        uint64_t carry = 0;
        for (j = 0; j < b->n; j++)
        {
            uint16_t k = i + j;
            uint64_t cur = (uint64_t)r->v[k] + (uint64_t)a->v[i] * b->v[j] + carry;
            r->v[k] = (uint32_t)cur;
            carry = cur >> 32;
        }
        r->v[i + b->n] = (uint32_t)carry;
    }
    r->n = (uint16_t)(a->n + b->n);
    while ((r->n > 0) && (r->v[r->n - 1] == 0)) r->n--;
}

static void bn_mod(bn_t *a, const bn_t *n)
{
    bn_t rem;
    uint16_t i, bits;

    bn_clear(&rem);
    bits = (uint16_t)(a->n * 32);
    for (i = bits; i > 0; i--)
    {
        bn_shl1(&rem);
        if (bn_bit(a, (uint16_t)(i - 1))) rem.v[0] |= 1;
        if (bn_cmp(&rem, n) >= 0) bn_sub(&rem, n);
    }
    memcpy(a, &rem, sizeof(bn_t));
}

static void bn_modpow(const bn_t *base, const bn_t *exp, const bn_t *mod, bn_t *out)
{
    bn_t r, x, tmp;
    uint16_t i, bits;

    bn_clear(&r); r.v[0] = 1; r.n = 1;
    memcpy(&x, base, sizeof(bn_t));
    bn_mod(&x, mod);
    bits = (uint16_t)(exp->n * 32);

    for (i = 0; i < bits; i++)
    {
        if (bn_bit(exp, i))
        {
            bn_mul(&r, &x, &tmp);
            bn_mod(&tmp, mod);
            memcpy(&r, &tmp, sizeof(bn_t));
        }
        if (i + 1 < bits)
        {
            bn_mul(&x, &x, &tmp);
            bn_mod(&tmp, mod);
            memcpy(&x, &tmp, sizeof(bn_t));
        }
    }
    memcpy(out, &r, sizeof(bn_t));
}

static uint32_t s_rng_state = 0x12345678;
static uint8_t rsa_rand_byte(void)
{
    s_rng_state = s_rng_state * 1103515245u + 12345u + HAL_GetTick();
    return (uint8_t)(s_rng_state >> 16);
}

static int8_t crypto_rsa_encrypt(const uint8_t *in, uint16_t len, uint8_t *out)
{
    bn_t n, e, m, c;
    uint8_t em[128], block[128];
    uint16_t k, i, ps_len;

    bn_from_hex(s_param.rsa_n_hex, &n);
    bn_from_hex(s_param.rsa_e_hex, &e);
    k = bn_bytes(&n);
    if ((k < 64) || (k > 128)) return -1;
    if (len > k - 11) return -1;

    ps_len = (uint16_t)(k - len - 3);
    if (ps_len < 8) return -1;
    em[0] = 0x00; em[1] = 0x02;
    for (i = 0; i < ps_len; i++)
    {
        uint8_t r;
        do { r = rsa_rand_byte(); } while (r == 0);
        em[2 + i] = r;
    }
    em[2 + ps_len] = 0x00;
    memcpy(em + 3 + ps_len, in, len);

    bn_clear(&m);   /* em 为大端字节串，下面逐字节写入 */
    for (i = 0; i < k; i++)
    {
        uint16_t idx = i / 4;
        m.v[idx] |= (uint32_t)em[k - 1 - i] << ((i % 4) * 8);
    }
    m.n = (uint16_t)((k + 3) / 4);

    bn_modpow(&m, &e, &n, &c);
    bn_to_bytes(&c, block, k);
    memcpy(out, block, k);
    return (int8_t)k;  /* 返回单块密文长度 */
}

/* ===================== Base64 ===================== */
static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static uint16_t crypto_b64_encode(const uint8_t *in, uint16_t len, char *out)
{
    uint16_t i = 0, j = 0;
    uint8_t a, b, c;

    while (i < len)
    {
        a = in[i++];
        b = (i < len) ? in[i++] : 0;
        c = (i < len) ? in[i++] : 0;
        out[j++] = s_b64[a >> 2];
        out[j++] = s_b64[((a & 0x03) << 4) | (b >> 4)];
        out[j++] = (i > len + 1) ? '=' : s_b64[((b & 0x0f) << 2) | (c >> 6)];
        out[j++] = (i > len) ? '=' : s_b64[c & 0x3f];
    }
    out[j] = 0;
    return j;
}

/* ===================== 对外接口 ===================== */
void crypto_get_default_param(crypto_param_t *param)
{
    memset(param, 0, sizeof(crypto_param_t));
    param->enable = 0;
    param->alg = CRYPTO_ALG_AES;
    param->mode = CRYPTO_MODE_ECB;
    strcpy(param->key_hex, "1234567890abcdef");
    strcpy(param->iv_hex, "00000000000000000000000000000000");
    param->rsa_n_hex[0] = 0;
    param->rsa_e_hex[0] = 0;
    param->rsa_d_hex[0] = 0;
}

void crypto_init(void)
{
    crypto_get_default_param(&s_param);
    (void)save_read_crypto_param_function(&s_param);

    lkt4305_init();
    s_chip_ok = lkt4305_present();
    if ((s_chip_ok) && (strlen(s_param.key_hex) >= CRYPTO_KEY_HEX_LEN))
    {
        uint8_t key[16];
        if (hex_to_bytes(s_param.key_hex, key, 16) == 16)
            (void)lkt4305_sm4_set_key(key);
    }
    printf("[CRYPTO] chip=%s alg=%d enable=%d\r\n", s_chip_ok ? "OK" : "NO", s_param.alg, s_param.enable);
}

crypto_param_t *crypto_get_param(void) { return &s_param; }

int8_t crypto_set_param(const crypto_param_t *param)
{
    if (param == 0) return -1;
    memcpy(&s_param, param, sizeof(crypto_param_t));
    if (save_stroage_crypto_param_function(&s_param) != 0) return -1;
    if (strlen(s_param.key_hex) >= CRYPTO_KEY_HEX_LEN)
    {
        uint8_t key[16];
        if (hex_to_bytes(s_param.key_hex, key, 16) == 16)
            (void)lkt4305_sm4_set_key(key);
    }
    return 0;
}

uint8_t crypto_is_enabled(void) { return (uint8_t)((s_param.enable != 0) && (s_param.alg != CRYPTO_ALG_OFF)); }
uint8_t crypto_chip_ok(void) { return s_chip_ok; }

const char *crypto_alg_name(void)
{
    switch (s_param.alg)
    {
        case CRYPTO_ALG_SM4: return "SM4";
        case CRYPTO_ALG_AES: return "AES";
        case CRYPTO_ALG_RSA: return "RSA";
        default: return "OFF";
    }
}

uint16_t crypto_wrap_frame(const uint8_t *in, uint16_t in_len, uint8_t *out, uint16_t out_cap)
{
    /* 静态缓冲：发送任务栈仅 4KB，不能放 7KB 中间缓冲 */
    static uint8_t cipher[3072];
    static char b64[4200];
    uint16_t cipher_len = 0;
    uint16_t n, i;

    if ((in == 0) || (out == 0) || (in_len == 0)) return 0;

    if (crypto_is_enabled() == 0)
    {
        /* 未使能：保持原平台帧格式（尾部 ## 与 CRC 由组包层负责），不额外加分隔符 */
        if (in_len > out_cap) return 0;
        memcpy(out, in, in_len);
        return in_len;
    }

    if (s_param.alg == CRYPTO_ALG_AES)
    {
        uint16_t pad = (uint16_t)(16 - (in_len % 16));
        if ((uint32_t)in_len + pad > sizeof(cipher)) return 0;
        if (crypto_aes_encrypt(in, in_len, cipher) != 0) return 0;
        cipher_len = (uint16_t)(in_len + pad);
    }
    else if (s_param.alg == CRYPTO_ALG_SM4)
    {
        uint16_t pad = (uint16_t)(16 - (in_len % 16));
        uint16_t total = (uint16_t)(in_len + pad);
        if ((total > sizeof(cipher)) || (s_chip_ok == 0)) return 0;
        for (i = 0; i < in_len; i++) cipher[i] = in[i];
        for (i = 0; i < pad; i++) cipher[in_len + i] = (uint8_t)pad;
        if (lkt4305_sm4_crypt(cipher, total, cipher, 1) != 0) return 0;
        cipher_len = total;
    }
    else if (s_param.alg == CRYPTO_ALG_RSA)
    {
        bn_t n_bn, e_bn;
        uint16_t k, off = 0;
        bn_from_hex(s_param.rsa_n_hex, &n_bn);
        bn_from_hex(s_param.rsa_e_hex, &e_bn);
        k = bn_bytes(&n_bn);
        if ((k < 64) || (k > 128)) return 0;
        for (off = 0; off < in_len; off += (uint16_t)(k - 11))
        {
            uint32_t remain = (uint32_t)(in_len - off);
            uint16_t chunk = (uint16_t)((remain < (uint32_t)(k - 11)) ? remain : (uint32_t)(k - 11));
            uint8_t enc[128];
            int8_t r = crypto_rsa_encrypt(in + off, chunk, enc);
            if (r <= 0) return 0;
            if ((uint32_t)cipher_len + (uint16_t)r > sizeof(cipher)) return 0;
            memcpy(cipher + cipher_len, enc, (uint16_t)r);
            cipher_len = (uint16_t)(cipher_len + r);
        }
    }
    else
    {
        return 0;
    }

    n = crypto_b64_encode(cipher, cipher_len, b64);
    if ((uint32_t)n + 1 > out_cap) return 0;
    memcpy(out, b64, n);
    out[n] = '\n';
    return (uint16_t)(n + 1);
}

/* AES 官方测试向量自检：128bit key 000102..0f，明文 001122..ff -> 69c4e0d86a7b0430d8cdb78070b4c55a */
void crypto_test(void)
{
    static const uint8_t key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    static const uint8_t pt[16]  = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    static const uint8_t ct[16]  = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
    uint8_t rk[176], enc[16], dec[16];
    crypto_param_t saved;
    uint8_t i, ok = 1;

    aes_key_expand(key, rk);
    aes_encrypt_block(rk, pt, enc);
    aes_decrypt_block(rk, enc, dec);
    for (i = 0; i < 16; i++)
    {
        if ((enc[i] != ct[i]) || (dec[i] != pt[i])) ok = 0;
    }

    memcpy(&saved, &s_param, sizeof(saved));
    crypto_get_default_param(&s_param);
    s_param.enable = 1;
    s_param.alg = CRYPTO_ALG_AES;
    {
        uint8_t frame[128];
        uint16_t n = crypto_wrap_frame((const uint8_t *)"1234567890abcdef", 16, frame, sizeof(frame));
        if ((n < 2) || (frame[n - 1] != '\n')) ok = 0;
        printf("[CRYPTO] frame: %s\r\n", frame);
    }
    memcpy(&s_param, &saved, sizeof(saved));
    printf("[CRYPTO] self-test %s, chip=%s\r\n", ok ? "PASS" : "FAIL", s_chip_ok ? "OK" : "NO");
}
/******************************************  (END OF FILE) **********************************************/
