/*
*********************************************************************************************************
*    函 数 名: 4G 隧道发送方向压缩器(流式 LZ77 + 固定霍夫曼, 输出 RFC1951 原始 DEFLATE 流)
*    功能说明: tun_deflate.c
*    形    参: V1.0
*    返 回 值: 把摄像机 -> 服务器方向的隧道数据压成标准原始 deflate 流, 服务器用 zlib 直接解
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-04   zb/zh    新增(配合 cam_tunnel.c V2.1 / tunnel_server.py V2.1): 见文件末尾说明
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************

【为什么要在单片机上压缩】
    4G 隧道打开摄像机网页慢, 根本原因是网页的 js/css(几 MB)要全部经 4G 上行传到浏览器, 现场上行只有 60~80KB/s。
    摄像机自己的 web 服务不做 gzip, 所以在设备侧把"摄像机 -> 服务器"方向的隧道数据压缩后再过 4G:
    js/css/网页文本大约能压到原来的 1/3~1/4, JPEG/H.264 这类已压缩数据基本不变(按路自动改回原样发送)。
    压缩在隧道层做(对 HTTP/插件协议完全透明), 输出是标准原始 deflate 流, 服务器(Python zlib)解压,
    PC 助手和浏览器看到的字节与不压缩时完全一样。

【算法】
    贪心 LZ77(最小匹配 3 字节, 最长 258, 32KB 历史窗口, 16384 项哈希链, 每个位置最多回看 8 个候选)
    + 固定霍夫曼编码(RFC1951 3.2.6), 不做动态霍夫曼, 代码量与运算量都很小, 适合 -O0 编译的单片机工程。
    每次调用输出"一个完整块 + 同步刷空块": 服务器收到一帧就能把这帧的字节全部解出来, 不留尾巴。

【设计要点】
    1) 哈希表存的是位置的低 16 位(+1, 0 表示空)。候选位置离当前位置超过 32767 字节时, 相减得到的"距离"
       必然 >= 32768, 直接判为过期, 不需要额外的时间戳。
    2) 历史窗口是环形的, 而且只写"已经消费过"的字节; 为了一次比较能跨过环尾, 开头 258 字节在环尾之后镜像了一份。
       这样窗口里任何一格的内容都是它最近一次、且早于当前位置的写入, 编码端比较用的字节与解码端按距离回取的
       字节一定是同一份(千万不能先把整块输入拷进窗口再匹配: 那会把窗口远端还没用到的合法候选覆盖掉)。
    3) 整条隧道方向共用一个实例, 各路的数据交替进入同一个历史; 原样发送的普通 DATA 帧不进历史,
       服务器那边这些帧也不进解压器, 两边历史一致。
*/

#include "./Task/inc/tun_deflate.h"
#include <string.h>

#define TD_WIN_MASK             (TD_WIN_SIZE - 1u)
#define TD_HASH_MASK            (TD_HASH_SIZE - 1u)
#define TD_MIN_MATCH            3u
#define TD_MAX_MATCH            258u
#define TD_CHAIN_MAX            8u      /* 每个位置最多回看这么多个候选: 越大压得越好、越慢 */
#define TD_GOOD_MATCH           32u     /* 找到这么长的匹配就不再找 */
#define TD_ADLER_BASE           65521u

/* 长度码 257~285 的基准长度与附加位数 */
static const uint16_t td_len_base[29] =
{
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t td_len_extra[29] =
{
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};

/* 长度 3~258 -> 长度码序号(0~28, 对应码 257~285) */
static const uint8_t td_len2sym[256] =
{
     0,  1,  2,  3,  4,  5,  6,  7,  8,  8,  9,  9, 10, 10, 11, 11,
    12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15,
    16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 17, 17, 17,
    18, 18, 18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19,
    20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
    21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
    22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
    23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
    24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
    24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
    25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25,
    25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25,
    26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26,
    26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26,
    27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27,
    27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 28
};

/* 距离码 0~29 的基准距离与附加位数 */
static const uint16_t td_dist_base[30] =
{
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t td_dist_extra[30] =
{
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

/* 位输出: 低位先出(与 deflate 一致)。缓冲区写满后只计数不写, 调用方看到返回值 > TD_OUT_MAX 即知溢出 */
struct td_out
{
    uint8_t  *buf;
    uint32_t  len;
    uint32_t  bitbuf;
    uint32_t  bitcnt;
};

static void td_put(struct td_out *o, uint32_t code, uint32_t n)
{
    o->bitbuf |= (code << o->bitcnt);
    o->bitcnt += n;
    while(o->bitcnt >= 8u)
    {
        if(o->len < TD_OUT_MAX)
        {
            o->buf[o->len] = (uint8_t)(o->bitbuf & 0xFFu);
        }
        o->len++;
        o->bitbuf >>= 8;
        o->bitcnt -= 8u;
    }
}

/* 同步刷空块: BFINAL=0 + BTYPE=00, 补零到字节边界, 再接 LEN=0 / NLEN=0xFFFF */
static void td_sync_flush(struct td_out *o)
{
    td_put(o, 0, 3);
    if(o->bitcnt != 0u)
    {
        td_put(o, 0, 8u - o->bitcnt);
    }
    td_put(o, 0, 8);        /* LEN 低字节 */
    td_put(o, 0, 8);        /* LEN 高字节 */
    td_put(o, 0xFF, 8);     /* NLEN 低字节 */
    td_put(o, 0xFF, 8);     /* NLEN 高字节 */
}

static uint32_t td_revbits(uint32_t v, uint32_t n)
{
    uint32_t r = 0;

    while(n-- > 0u)
    {
        r = (r << 1) | (v & 1u);
        v >>= 1;
    }
    return r;
}

/* 三个字节的哈希(直接取输入缓冲里的 3 个连续字节) */
static uint32_t td_hash(const uint8_t *p)
{
    return (((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ (uint32_t)p[2]) & TD_HASH_MASK;
}

/*
 * 候选位置(环形下标 cring, 离当前位置 dist 字节)与当前位置(输入缓冲 in[i..])起最多 max_len 字节中有多少相同。
 * 候选侧前 dist 个字节读历史窗口: 这些位置都早于当前位置, 窗口里就是它们的原值。超过 dist 之后匹配与当前位置重叠,
 * 解压器是边解边拷的, 所以那部分就是输入里刚出现过的字节 in[i + n - dist]。
 * 为什么要这样: 历史窗口只写"已经消费过"的字节, 窗口里任何一格的内容都是它最近一次、且早于当前位置的写入,
 * 于是"编码端比较用的字节"与"解码端按距离回取的字节"一定是同一份, 不会出现两端看到不同数据的情况。
 */
static uint32_t td_match_len(const td_t *t, const uint8_t *in, uint32_t i, uint32_t cring, uint32_t dist,
                             uint32_t max_len)
{
    const uint8_t *c = &t->win[cring];
    const uint8_t *b = &in[i];
    uint32_t n = 0;

    while(n < max_len)
    {
        uint8_t cb = (n < dist) ? c[n] : b[n - dist];

        if(cb != b[n])
        {
            break;
        }
        n++;
    }
    return n;
}

/* 把一块输入写进历史窗口(环), 并维护环尾的 258 字节镜像 */
static void td_win_put(td_t *t, const uint8_t *in, uint32_t n)
{
    uint32_t ring = t->wpos & TD_WIN_MASK;

    if((ring + n) <= TD_WIN_SIZE)
    {
        memcpy(&t->win[ring], in, n);
    }
    else
    {
        uint32_t first = TD_WIN_SIZE - ring;

        memcpy(&t->win[ring], in, first);
        memcpy(&t->win[0], in + first, n - first);
        {
            uint32_t tail = (ring + n) - TD_WIN_SIZE;      /* 回绕后写在环开头的字节数 */

            if(tail > (TD_MAX_MATCH - 1u))
            {
                tail = TD_MAX_MATCH - 1u;
            }
            memcpy(&t->win[TD_WIN_SIZE], in + first, tail); /* 镜像到环尾之后 */
        }
    }
    if(ring < (TD_MAX_MATCH - 1u))
    {
        uint32_t m = (TD_MAX_MATCH - 1u) - ring;

        if(m > n)
        {
            m = n;
        }
        memcpy(&t->win[TD_WIN_SIZE + ring], in, m);        /* 镜像到环尾之后 */
    }
    t->wpos += n;
}

void td_init(td_t *t)
{
    uint32_t i, c;

    memset(t->head, 0, sizeof(t->head));
    t->wpos = 0;

    /* 固定霍夫曼码(RFC1951 3.2.6), 按位反转后即可"低位先出" */
    for(i = 0; i < 288u; i++)
    {
        uint32_t code, n;

        if(i < 144u)
        {
            code = 0x30u + i;
            n = 8;
        }
        else if(i < 256u)
        {
            code = 0x190u + (i - 144u);
            n = 9;
        }
        else if(i < 280u)
        {
            code = i - 256u;
            n = 7;
        }
        else
        {
            code = 0xC0u + (i - 280u);
            n = 8;
        }
        t->code[i] = (uint16_t)td_revbits(code, n);
        t->clen[i] = (uint8_t)n;
    }

    /* 距离-1 -> 距离码: 小于 256 直接查, 否则按 >>7 查(同 zlib 的 dist_code 表) */
    for(c = 0; c < 30u; c++)
    {
        uint32_t k;

        for(k = 0; k < (1u << td_dist_extra[c]); k++)
        {
            uint32_t v = (uint32_t)td_dist_base[c] + k - 1u;     /* 距离 - 1 */

            if(v < 256u)
            {
                t->d2c[v] = (uint8_t)c;
            }
            else
            {
                t->d2c[256u + (v >> 7)] = (uint8_t)c;
            }
        }
    }
}

static void td_put_match(struct td_out *o, const td_t *t, uint32_t len, uint32_t dist)
{
    uint32_t s = td_len2sym[len - TD_MIN_MATCH];
    uint32_t v = dist - 1u;
    uint32_t c = t->d2c[(v < 256u) ? v : (256u + (v >> 7))];

    td_put(o, t->code[257u + s], t->clen[257u + s]);                /* 长度码 */
    td_put(o, len - td_len_base[s], td_len_extra[s]);                /* 长度附加位 */
    td_put(o, td_revbits(c, 5u), 5u);                                /* 距离码(5 位, 高位先出) */
    td_put(o, dist - td_dist_base[c], td_dist_extra[c]);             /* 距离附加位 */
}

uint32_t td_compress(td_t *t, const uint8_t *in, uint32_t n, uint8_t *out)
{
    struct td_out o;
    uint32_t start, i, filled;

    o.buf = out;
    o.len = 0;
    o.bitbuf = 0;
    o.bitcnt = 0;

    /* 本块首字节在历史中的位置。窗口只写"已经消费过"的字节(filled 始终 <= i), 当前及后面的字节直接取自输入缓冲 */
    start = t->wpos;
    filled = 0;

    /* 块头: BFINAL=0, BTYPE=01(固定霍夫曼) */
    td_put(&o, 0, 1);
    td_put(&o, 1, 2);

    i = 0;
    while(i < n)
    {
        uint32_t ring, p16;

        if(filled < i)
        {
            td_win_put(t, &in[filled], i - filled);      /* 上一轮消费掉的字节现在才写进窗口 */
            filled = i;
        }
        ring = (start + i) & TD_WIN_MASK;
        p16 = (start + i) & 0xFFFFu;

        if((n - i) >= TD_MIN_MATCH)
        {
            uint32_t h = td_hash(&in[i]);
            uint32_t cand = t->head[h];
            uint32_t max_len = n - i;
            uint32_t best = 0;
            uint32_t bestd = 0;
            uint32_t chain = TD_CHAIN_MAX;

            if(max_len > TD_MAX_MATCH)
            {
                max_len = TD_MAX_MATCH;
            }
            /* 登记当前位置: 先取出链头(上一个同哈希位置), 再把自己挂上去 */
            t->prev[ring] = (uint16_t)cand;
            t->head[h] = (uint16_t)(p16 + 1u);

            while((cand != 0u) && (chain != 0u))
            {
                uint32_t c16 = cand - 1u;
                uint32_t dist = (p16 - c16) & 0xFFFFu;
                uint32_t len;

                if((dist == 0u) || (dist >= TD_WIN_SIZE))
                {
                    break;              /* 已出窗口(哈希表里只存了位置的低 16 位, 过期项相减必然 >= 32768) */
                }
                len = td_match_len(t, in, i, c16 & TD_WIN_MASK, dist, max_len);
                if(len > best)
                {
                    best = len;
                    bestd = dist;
                    if(len >= TD_GOOD_MATCH)
                    {
                        break;
                    }
                }
                cand = t->prev[c16 & TD_WIN_MASK];
                chain--;
            }

            if(best >= TD_MIN_MATCH)
            {
                uint32_t j;

                td_put_match(&o, t, best, bestd);
                /* 匹配覆盖到的后面各位置也登记进哈希表(凑不齐 3 字节的不登记) */
                for(j = 1; j < best; j++)
                {
                    if((n - i - j) >= TD_MIN_MATCH)
                    {
                        uint32_t h2 = td_hash(&in[i + j]);

                        t->prev[(ring + j) & TD_WIN_MASK] = t->head[h2];
                        t->head[h2] = (uint16_t)(((p16 + j) & 0xFFFFu) + 1u);
                    }
                }
                i += best;
                continue;
            }
        }
        td_put(&o, t->code[in[i]], t->clen[in[i]]);                   /* 字面量 */
        i++;
    }

    /* 本块最后消费掉的一段(最后一个匹配或字面量)还没写进窗口, 这里补上, 否则下一块的位置会错位 */
    if(filled < n)
    {
        td_win_put(t, &in[filled], n - filled);
    }

    /* 块尾 EOB, 再同步刷空块: 服务器解到这一帧就把这一帧的字节全部吐出来 */
    td_put(&o, t->code[256], t->clen[256]);
    td_sync_flush(&o);

    return o.len;
}

uint32_t td_adler32(uint32_t adler, const uint8_t *p, uint32_t n)
{
    uint32_t s1 = adler & 0xFFFFu;
    uint32_t s2 = (adler >> 16) & 0xFFFFu;
    uint32_t i;

    for(i = 0; i < n; i++)
    {
        s1 += p[i];
        s2 += s1;
    }
    /* n <= TD_IN_MAX 时: s1 < 2^20, s2 < 2048*2^20 < 2^31, 32 位累加不会溢出, 结束再取模 */
    s1 %= TD_ADLER_BASE;
    s2 %= TD_ADLER_BASE;
    return (s2 << 16) | s1;
}
