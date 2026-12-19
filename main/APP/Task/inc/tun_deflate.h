/*
*********************************************************************************************************
*    函 数 名: 4G 隧道发送方向压缩器(流式 LZ77 + 固定霍夫曼, 输出 RFC1951 原始 DEFLATE 流)
*    功能说明: tun_deflate.h
*    形    参: V1.0
*    返 回 值: td_init / td_compress / td_adler32
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-04   zb/zh    新增: 供 cam_tunnel.c 把"摄像机 -> 服务器"方向的 DATA 帧压缩成 DATA_Z 帧。
*                                      输出是标准原始 deflate 流, 服务器(Python zlib)直接解压, PC 助手不用改
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#ifndef __TUN_DEFLATE_H__
#define __TUN_DEFLATE_H__

#include <stdint.h>

/* 单次 td_compress() 的输入上限(字节) = cam_tunnel.c 的 TUN_CHUNK */
#define TD_IN_MAX               2048u

/* 单次 td_compress() 的输出上限: 最坏情况每个字节 9 位(定长码字节 144~255), 再加块头/块尾与同步刷空块 */
#define TD_OUT_MAX              (TD_IN_MAX + (TD_IN_MAX / 8u) + 32u)

/* 历史窗口: 每个哈希值记最近位置 2 字节, 每个位置记上一个同哈希位置 2 字节, 窗口数据 1 字节 */
#define TD_WIN_SIZE             32768u
#define TD_HASH_BITS            14u
#define TD_HASH_SIZE            (1u << TD_HASH_BITS)

/*
 * 压缩器状态, 约 130KB(哈希表 32KB + 链 64KB + 窗口 33KB + 码表), 调用方静态分配(放普通 SRAM 即可, 只有隧道任务访问它)。
 * 整条隧道"设备 -> 服务器"方向共用一个实例: 所有 DATA_Z 帧的压缩字节按发送顺序首尾相接,
 * 服务器也只用一个解压器按同样顺序解, 所以实例内部的历史是各路数据交替的, 这对 deflate 是允许的。
 * 原样发出的普通 DATA 帧不经过本实例, 两边的历史自然保持一致。
 */
typedef struct
{
    uint16_t    head[TD_HASH_SIZE];                             /* 每个哈希值最近出现的位置(低16位+1), 0=空 */
    uint16_t    prev[TD_WIN_SIZE];                              /* 同一哈希值的上一个位置(低16位+1), 按环形下标存放 */
    uint8_t     win[TD_WIN_SIZE + 258u];                        /* 历史窗口; 末尾 258 字节是开头 258 字节的镜像(比较跨环尾用) */
    uint32_t    wpos;                                           /* 已写入窗口的累计字节数 */
    uint16_t    code[288];                                      /* 固定霍夫曼码, 已按位反转(可直接低位先出) */
    uint8_t     clen[288];                                      /* 各码的位数 */
    uint8_t     d2c[512];                                       /* 距离-1 -> 距离码(同 zlib 的 dist_code 表) */
} td_t;

/* 清空历史(隧道重新连上、或刚开始压缩时调用一次) */
void td_init(td_t *t);

/*
 * 压缩一块数据并追加到流上。输入 in/n 来自调用方缓冲(内部先拷进历史窗口), n <= TD_IN_MAX,
 * out 容量 >= TD_OUT_MAX。每次调用输出"一个固定霍夫曼块 + 同步刷空块", 所以:
 *   - 这一次的 n 个字节在服务器端一定被完整解出来(不留尾巴、不等下一块), 帧与帧之间按字节对齐;
 *   - 各次调用的输出首尾相接就是一条完整的原始 deflate 流, 历史跨调用延续。
 * 返回输出字节数。输出一定 >= 输入的场合(不可压缩数据)由调用方按压缩比决定以后是否原样发送。
 */
uint32_t td_compress(td_t *t, const uint8_t *in, uint32_t n, uint8_t *out);

/* Adler-32(zlib 同款, 初值 1), 给 DATA_Z 帧做端到端校验用 */
uint32_t td_adler32(uint32_t adler, const uint8_t *p, uint32_t n);

#endif
