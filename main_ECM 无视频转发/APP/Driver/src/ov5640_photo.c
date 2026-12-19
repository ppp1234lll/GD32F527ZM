/*
*********************************************************************************************************
*    函 数 名: OV5640 拍照(Web服务)模块
*    功能说明: ov5640_photo.c
*    形    参: V3.6
*    返 回 值: 通过 DCI/DMA 采集一帧 JPEG，写入 SD 卡并提供给 Web 服务显示/下载
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，供 WEB 拍照测试页调用
*        V1.1    2026-12-01   zb/zh    失败时增加串口诊断打印，便于定位拍照失败原因
*        V1.2    2026-12-01   zb/zh    改用单缓冲128KB，拍照写入SD卡(日期目录/时间戳命名/最多1000张)
*        V1.3    2026-12-01   zb/zh    抓拍根目录改为通用名 Snapshot，宏名同步通用化
*        V1.4    2026-12-01   zb/zh    No SOI/EOI 失败时打印前32字节与FF/D8/D9计数，定位采集数据内容
*        V1.5    2026-12-01   zb/zh    对调 DMA/帧结束回调的 MBS 缓冲选择，解决拷到未写入半区的问题
*        V1.6    2026-12-01   zb/zh    增加 ov5640_photo_probe_pins()，采样候选 DVP 引脚电平定位硬件连接
*        V1.7    2026-12-01   zb/zh    引脚探针采样前等待500ms，避免摄像头尚未出帧
*        V1.8    2026-12-01   zb/zh    引脚探针增加关键寄存器回读，确认摄像头配置是否生效
*        V1.9    2026-12-01   zb/zh    引脚探针临时从 PA8 输出 CKOUT0(25MHz) 验证摄像头 XCLK 需求
*        V2.0    2026-12-01   zb/zh    严格按参考例程恢复: MBS原逻辑、无JPEG模式、无CKOUT、删除临时探针
*        V2.1    2026-12-01   zb/zh    No SOI/EOI 失败时只读采样 DVP 引脚电平并回读 GPIO 配置，区分数据线无电平与 DCI 未采到
*        V2.2    2026-12-01   zb/zh    No SOI/EOI 失败时增加整帧字节直方图(全0/固定电平/分布)，区分采样到消隐期与 DCI 未采到
*        V2.3    2026-12-01   zb/zh    引脚采样增加 HREF 有效期内 D 线/PCLK 的独立统计，区分摄像头驱动为0与数据线悬空
*        V2.4    2026-12-01   zb/zh    增加 ov5640_photo_dci_peek(): 不经 DMA 由 CPU 直读 DCI_DATA，分别试上升/下降沿采样
*        V2.5    2026-12-01   zb/zh    dci_peek 增加 JPEG 模式(忽略 HSYNC)连续读取，判定 DCI 数据通路是否接到引脚
*        V2.6    2026-12-01   zb/zh    增加 ov5640_photo_dump_dma(): 失败时打印 DMA 通道状态与两个行缓冲内容/非0字数/回调序列
*        V2.7    2026-12-01   zb/zh    增加 ov5640_photo_measure_timing(): 用 TIMER12 对 PCLK 硬件计数，测 PCLK 频率/HREF 占空比/帧周期
*        V2.8    2026-12-01   zb/zh    采集改为 CPU 查询直读 DCI_DATA(DMA 通路写入全 0)，丢弃帧数改 1
*        V2.9    2026-12-01   zb/zh    整帧关中断查询采集并清全部 DCI 状态标志，去掉 OVRF 重启逻辑
*        V3.0    2026-12-01   zb/zh    按 GD 库例程(实验30 照相机 OV5640)恢复 DMA 双缓冲采集: 每块 16KB、丢弃前 2 帧取第 3 帧
*        V3.1    2026-12-01   zb/zh    增加忙标志，禁止网页拍照与箱门拍照并发采集
*        V3.2    2026-12-01   zb/zh    写 SD 卡持 FatFs 锁并失败时打印 res/off/len；未挂载时先尝试挂载
*        V3.3    2026-12-01   zb/zh    新增 ov5640_photo_load_latest_from_sd()：内存无照片时加载 SD 卡最新一张
*        V3.4    2026-12-01   zb/zh    写盘期间 vTaskSuspendAll 防 SDIO 下溢，失败 f_lseek 重试 3 次；失败后重新挂载
*        V3.5    2026-12-01   zb/zh    网页测试拍照与箱门抓拍解耦：忙时等待 2s 再采集
*        V3.6    2026-12-01   zb/zh    测试页浏览需求：SD 最新一张扫描加 1s 节流，is_ready/get_size/get_path 回退
*        V3.7    2026-12-02   zb/zh    拍照 JPEG 缓冲临时由 128KB 增大到 150KB，缓解高画质场景 overflow
*        V3.8    2026-12-02   zb/zh    保存后打印 f_close 返回值并 f_stat 回查文件是否真的落盘(定位上传时 FR_NO_FILE)
*        V3.9    2026-12-02   zb/zh    新增 ov5640_photo_get_jpeg()：提供内存 JPEG 纯数据指针与长度，供上传模块绕开 SD 卡读取
*        V3.10   2026-12-03   zb/zh    DMA 回调增加 s_ov5640_photo_done 守卫+帧末清 FTF，消除关通道产生的多余 16KB 块；
*                                      新增 acquire/release 读引用计数，避免门磁上传期间网页拍照覆盖共享缓冲
*        V3.11   2026-12-03   zb/zh    配合 done 守卫(找回 16KB 有效容量)与 0x4407=0x04 量化系数，缓冲回缩至 112KB；
*                                      帧结束 ISR 等 CHEN 清零加超时保护防死等
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./Driver/inc/ov5640_photo.h"
#include "./Driver/inc/ov5640.h"
#include "bsp.h"
#include "main.h"          /* FreeRTOS: vTaskSuspendAll / HAL_GetTick / 任务信息 */
#include "ff.h"
#include "sd_fs.h"

/*
*********************************************************************************************************
*                                           宏定义
*********************************************************************************************************
*/
#define OV5640_PHOTO_BUF_BYTES          (112 * 1024)    /* 单帧 JPEG 最大缓冲(已修 DMA 多余 16KB 块 + 0x4407=0x04，112KB 全额可用) */
#define OV5640_PHOTO_LINE_WORDS         4096            /* DCI 双缓冲每块 16KB(4096 字)，与参考例程 jpeg_line_size 一致 */
#define OV5640_PHOTO_DISCARD_FRAMES     2               /* 丢弃前 2 帧，取第 3 帧(参考例程做法) */
#define CAM_SNAPSHOT_SD_ROOT            "0:/Snapshot"    /* 抓拍照片根目录(通用名称，与摄像头型号无关) */
#define CAM_SNAPSHOT_MAX_FILES          1000            /* 最多保留照片数量 */
#define DWT_CYCCNT                      (*(volatile uint32_t *)0xE0001004)   /* DWT 周期计数器(与 bsp_core_dwt.c 一致) */

/*
*********************************************************************************************************
*                                           变量定义
*********************************************************************************************************
*/
/* makefsdata 生成的静态文件头部格式LWIP_HTTPD_DYNAMIC_HEADERS=0，自定义文件必须自带 HTTP 头 */
static const char s_ov5640_photo_header[] =
    "HTTP/1.0 200 OK\r\n"
    "Server: lwIP/1.3.1 (http://savannah.nongnu.org/projects/lwip)\r\n"
    "Content-type: image/jpeg\r\n"
    "Cache-Control: no-cache\r\n"
    "X:1\r\n"                       /* 补齐到 4 字节对齐，使 JPEG 数据区字对齐 */
    "\r\n";

#define OV5640_PHOTO_HEADER_LEN         (sizeof(s_ov5640_photo_header) - 1)

/* 单缓冲复用：前部固定放 HTTP 头，JPEG 数据紧随其后；头部长度已按4字节对齐 */
static uint8_t s_ov5640_photo_buf[sizeof(s_ov5640_photo_header) + OV5640_PHOTO_BUF_BYTES] __attribute__((aligned(4)));
static uint32_t s_ov5640_photo_line[2][OV5640_PHOTO_LINE_WORDS] __attribute__((aligned(4)));

static volatile uint32_t s_ov5640_photo_len = 0;        /* 当前帧已采集字节数 */
static volatile uint32_t s_ov5640_photo_http_len = 0;   /* HTTP 缓冲区有效长度(含头部) */
static volatile uint8_t s_ov5640_photo_done = 0;        /* 当前帧结束标志 */
static volatile uint8_t s_ov5640_photo_active = 0;      /* 正在采集标志 */
static volatile uint8_t s_ov5640_photo_overflow = 0;    /* 缓冲溢出标志 */
static char s_ov5640_photo_path[80] = {0};              /* 最近一张照片的 SD 卡路径 */
static volatile uint8_t s_ov5640_photo_busy = 0;        /* 1=正在采集(禁止网页拍照与门磁拍照并发) */
static volatile uint8_t s_ov5640_photo_readers = 0;     /* 内存 JPEG 读引用计数(>0 时禁止新采集覆盖缓冲) */
static uint8_t ov5640_photo_capture_once(void);         /* 实际采集流程 */

/* SD 卡最新抓拍照片缓存(内存里没有本次照片时使用) */
static uint8_t  s_sd_photo_valid = 0;
static uint32_t s_sd_photo_size = 0;
static char     s_sd_photo_path[80] = {0};
static uint8_t  s_sd_scanned = 0;
static uint32_t s_sd_scan_tick = 0;
static uint32_t s_dma_cb_count = 0;                     /* 诊断: DMA 回调次数 */
static uint32_t s_dma_cb_seq = 0;                       /* 诊断: 前 16 次 DMA 回调时 MBS 位序列(每位一次) */

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_append
*    功能说明: 把 DMA 双缓冲中的数据追加到 JPEG 采集缓冲
*    形    参: src   : 数据源(32位字对齐)
*              words : 追加的字数
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_append(uint32_t *src, uint16_t words)
{
    uint32_t bytes = (uint32_t)words * 4;

    if ((s_ov5640_photo_len + bytes) > OV5640_PHOTO_BUF_BYTES)
    {
        s_ov5640_photo_overflow = 1;
        return;
    }

    memcpy(s_ov5640_photo_buf + OV5640_PHOTO_HEADER_LEN + s_ov5640_photo_len, src, bytes);
    s_ov5640_photo_len += bytes;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_dma_callback
*    功能说明: DMA 双缓冲半区传输完成回调
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_dma_callback(void)
{
    uint32_t *src;

    if (!s_ov5640_photo_active || s_ov5640_photo_done)
    {
        return;
    }

    /* 参考例程: MBS=1 表示当前写存储器1，刚完成的是存储器0 */
    src = (DMA_CHCTL(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL) & DMA_CHXCTL_MBS) ?
          s_ov5640_photo_line[0] : s_ov5640_photo_line[1];
    s_dma_cb_count++;
    if (s_dma_cb_count <= 16)
    {
        s_dma_cb_seq |= ((src == s_ov5640_photo_line[0]) ? 1U : 0U) << (s_dma_cb_count - 1U);
    }
    ov5640_photo_append(src, OV5640_PHOTO_LINE_WORDS);
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_frame_callback
*    功能说明: DCI 帧结束回调，读取当前缓冲剩余数据并标记本帧完成
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_frame_callback(void)
{
    uint16_t remain;
    uint32_t *src;

    if (!s_ov5640_photo_active || s_ov5640_photo_done)
    {
        return;
    }

    dci_capture_disable();
    dma_channel_disable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);

    {
        uint32_t guard = 100000U;
        while ((DMA_CHCTL(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL) & DMA_CHXCTL_CHEN) && (guard > 0U))
        {
            guard--;
        }
    }
    dma_interrupt_flag_clear(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF);

    remain = OV5640_PHOTO_LINE_WORDS - (uint16_t)dma_transfer_number_get(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);

    /* 参考例程: 帧结束时 MBS=1 表示当前缓冲为存储器1 */
    src = (DMA_CHCTL(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL) & DMA_CHXCTL_MBS) ?
          s_ov5640_photo_line[1] : s_ov5640_photo_line[0];
    ov5640_photo_append(src, remain);

    s_ov5640_photo_done = 1;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_dump_pins
*    功能说明: 拍照失败时的只读诊断: 采样 DVP 引脚输入电平并回读 GPIO 配置, 不改变任何引脚
*    形    参: 无
*    返 回 值: 无
*    说    明: gpio_input_bit_get 读的是引脚输入状态, 对 AF 模式引脚同样有效
*********************************************************************************************************
*/
static void ov5640_photo_dump_pins(void)
{
    static const struct
    {
        uint32_t    port;
        uint32_t    pin;
        const char *name;
    } pins[] =
    {
        {GPIOC, GPIO_PIN_6, "D0  "}, {GPIOC, GPIO_PIN_7, "D1  "},
        {GPIOC, GPIO_PIN_8, "D2  "}, {GPIOC, GPIO_PIN_9, "D3  "},
        {GPIOE, GPIO_PIN_4, "D4  "}, {GPIOD, GPIO_PIN_3, "D5  "},
        {GPIOE, GPIO_PIN_5, "D6  "}, {GPIOE, GPIO_PIN_6, "D7  "},
        {GPIOA, GPIO_PIN_4, "HS  "}, {GPIOA, GPIO_PIN_6, "PCLK"},
        {GPIOG, GPIO_PIN_9, "VS  "},
    };
    const uint32_t count = sizeof(pins) / sizeof(pins[0]);
    const uint32_t data_count = 8;
    const uint32_t rounds = 200000;      /* 约 150~200ms, 覆盖多个帧周期 */
    uint32_t prev[11] = {0};
    uint32_t ones[11] = {0};
    uint32_t changes[11] = {0};
    uint32_t href_cnt = 0;               /* HS 为高的采样次数 */
    uint32_t pclk_in = 0, pclk_out = 0;  /* PCLK 在 HS 高/低期间的高电平次数 */
    uint32_t ones_in[8] = {0};           /* HS 为高期间 D 线高电平次数 */
    uint32_t changes_in[8] = {0};        /* HS 为高期间 D 线翻转次数 */
    uint32_t prev_in[8] = {0};
    uint32_t i, k, cur, hs, pclk;

    for (i = 0; i < count; i++)
    {
        prev[i] = (gpio_input_bit_get(pins[i].port, pins[i].pin) == SET) ? 1U : 0U;
    }
    for (i = 0; i < data_count; i++)
    {
        prev_in[i] = prev[i];
    }

    for (k = 0; k < rounds; k++)
    {
        hs = (gpio_input_bit_get(pins[8].port, pins[8].pin) == SET) ? 1U : 0U;
        pclk = (gpio_input_bit_get(pins[9].port, pins[9].pin) == SET) ? 1U : 0U;

        if (hs)
        {
            href_cnt++;
            pclk_in += pclk;
        }
        else
        {
            pclk_out += pclk;
        }

        /* 先采 D0~D7, 再采同步信号, 减小 D 线与 HS 判断的时间差 */
        for (i = 0; i < data_count; i++)
        {
            cur = (gpio_input_bit_get(pins[i].port, pins[i].pin) == SET) ? 1U : 0U;
            ones[i] += cur;
            if (cur != prev[i])
            {
                changes[i]++;
                prev[i] = cur;
            }
            if (hs)
            {
                ones_in[i] += cur;
                if (cur != prev_in[i])
                {
                    changes_in[i]++;
                    prev_in[i] = cur;
                }
            }
        }

        ones[8] += hs;
        if (hs != prev[8]) { changes[8]++; prev[8] = hs; }
        ones[9] += pclk;
        if (pclk != prev[9]) { changes[9]++; prev[9] = pclk; }

        cur = (gpio_input_bit_get(pins[10].port, pins[10].pin) == SET) ? 1U : 0U;
        ones[10] += cur;
        if (cur != prev[10]) { changes[10]++; prev[10] = cur; }

        if ((k & 0x3FFU) == 0x3FFU)
        {
            FeedFwdgt();
        }
    }

    printf("[OV5640] pins sampled %u rounds: href_high=%u pclk_high(in href)=%u pclk_high(out href)=%u\r\n",
           (unsigned int)rounds, (unsigned int)href_cnt,
           (unsigned int)pclk_in, (unsigned int)pclk_out);
    for (i = 0; i < count; i++)
    {
        printf("[OV5640]   %s ones=%u changes=%u", pins[i].name,
               (unsigned int)ones[i], (unsigned int)changes[i]);
        if (i < data_count)
        {
            printf(" | in href ones=%u changes=%u", (unsigned int)ones_in[i], (unsigned int)changes_in[i]);
        }
        printf("\r\n");
    }

    printf("[OV5640] GPIO CTL A=%08X C=%08X D=%08X E=%08X G=%08X\r\n",
           (unsigned int)GPIO_CTL(GPIOA), (unsigned int)GPIO_CTL(GPIOC),
           (unsigned int)GPIO_CTL(GPIOD), (unsigned int)GPIO_CTL(GPIOE),
           (unsigned int)GPIO_CTL(GPIOG));
    printf("[OV5640] GPIO AF0 A=%08X C=%08X D=%08X E=%08X G=%08X\r\n",
           (unsigned int)GPIO_AFSEL0(GPIOA), (unsigned int)GPIO_AFSEL0(GPIOC),
           (unsigned int)GPIO_AFSEL0(GPIOD), (unsigned int)GPIO_AFSEL0(GPIOE),
           (unsigned int)GPIO_AFSEL0(GPIOG));
    printf("[OV5640] GPIO AF1 A=%08X C=%08X D=%08X E=%08X G=%08X\r\n",
           (unsigned int)GPIO_AFSEL1(GPIOA), (unsigned int)GPIO_AFSEL1(GPIOC),
           (unsigned int)GPIO_AFSEL1(GPIOD), (unsigned int)GPIO_AFSEL1(GPIOE),
           (unsigned int)GPIO_AFSEL1(GPIOG));
    printf("[OV5640] GPIO PUD A=%08X C=%08X D=%08X E=%08X G=%08X\r\n",
           (unsigned int)GPIO_PUD(GPIOA), (unsigned int)GPIO_PUD(GPIOC),
           (unsigned int)GPIO_PUD(GPIOD), (unsigned int)GPIO_PUD(GPIOE),
           (unsigned int)GPIO_PUD(GPIOG));
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_dump_dma
*    功能说明: 拍照失败时的只读诊断: 打印 DMA 通道状态及两个行缓冲开头/非0字数，区分"DMA 写入的就是0"与"拷贝拷错"
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_dump_dma(void)
{
    uint32_t nz[2] = {0, 0};
    uint32_t i, k;

    for (k = 0; k < 2; k++)
    {
        for (i = 0; i < OV5640_PHOTO_LINE_WORDS; i++)
        {
            if (s_ov5640_photo_line[k][i] != 0U)
            {
                nz[k]++;
            }
        }
    }

    printf("[OV5640] dma: CTL=%08X CNT=%u M0=%08X M1=%08X cb=%u cbseq=%u\r\n",
           (unsigned int)DMA_CHCTL(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL),
           (unsigned int)dma_transfer_number_get(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL),
           (unsigned int)DMA_CHM0ADDR(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL),
           (unsigned int)DMA_CHM1ADDR(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL),
           (unsigned int)s_dma_cb_count, (unsigned int)s_dma_cb_seq);

    for (k = 0; k < 2; k++)
    {
        printf("[OV5640]   line[%u] addr=%08X nonzero=%u/%u head:", (unsigned int)k,
               (unsigned int)(uint32_t)s_ov5640_photo_line[k], (unsigned int)nz[k],
               (unsigned int)OV5640_PHOTO_LINE_WORDS);
        for (i = 0; i < 8; i++)
        {
            printf(" %08X", (unsigned int)s_ov5640_photo_line[k][i]);
        }
        printf("\r\n");
    }
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_dump_hist
*    功能说明: 拍照失败时的只读诊断: 统计整帧采集数据的字节分布, 区分"全 0"与"某个固定电平重复"
*    形    参: buf : 采集缓冲(不含 HTTP 头)
*              len : 字节数
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_dump_hist(const uint8_t *buf, uint32_t len)
{
    static uint32_t s_hist[256];
    uint32_t i, q, distinct = 0, top_cnt = 0;
    uint8_t top_val = 0;

    memset(s_hist, 0, sizeof(s_hist));
    for (i = 0; i < len; i++)
    {
        s_hist[buf[i]]++;
    }

    for (i = 1; i < 256; i++)
    {
        if (s_hist[i] != 0)
        {
            distinct++;
            if (s_hist[i] > top_cnt)
            {
                top_cnt = s_hist[i];
                top_val = (uint8_t)i;
            }
        }
    }

    printf("[OV5640] hist: len=%u zero=%u nonzero=%u distinct=%u top_nonzero=%02X(x%u)\r\n",
           (unsigned int)len, (unsigned int)s_hist[0], (unsigned int)(len - s_hist[0]),
           (unsigned int)distinct, top_val, (unsigned int)top_cnt);

    printf("[OV5640] mid bytes:");
    for (q = 1; q <= 3; q++)
    {
        uint32_t pos = (len / 4u) * q;
        printf(" @%u:", (unsigned int)pos);
        for (i = 0; (i < 8) && ((pos + i) < len); i++)
        {
            printf(" %02X", buf[pos + i]);
        }
    }
    printf("\r\n");
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_measure_timing
*    功能说明: 拍照失败时的只读诊断: 用 TIMER12(CH0=PA6=PCLK, AF9) 对 PCLK 上升沿硬件计数, 按 HSYNC 电平分别累计,
*              测出 PCLK 频率/HREF 占空比/帧周期, 判断摄像头输出时序是否正常
*    形    参: 无
*    返 回 值: 无
*    说    明: 调用时 DCI/DMA 已停止; PA6 临时切为 AF9, 结束后恢复 AF13(DCI_PCLK) 并关闭 TIMER12
*********************************************************************************************************
*/
static void ov5640_photo_measure_timing(void)
{
    timer_parameter_struct tpara;
    timer_ic_parameter_struct icpara;
    const uint32_t hs_pin = GPIO_PIN_4;
    const uint32_t vs_pin = GPIO_PIN_9;
    uint32_t t0, t1, last_cycles, hclk, dur_us;
    uint32_t prev_hs, prev_vs, hs, vs, cnt, prev_cnt, dcnt;
    uint32_t pclk_in = 0, pclk_out = 0, hs_cycles = 0, hs_edges = 0, vs_edges = 0, rounds = 0;
    uint32_t pulse_pclk_start = 0, pulse_cycles_start = 0;
    uint32_t w_us_min = 0xFFFFFFFFU, w_us_max = 0, w_pclk_min = 0xFFFFFFFFU, w_pclk_max = 0, w_sum = 0, w_pclk_sum = 0;

    rcu_periph_clock_enable(RCU_TIMER12);
    timer_disable(TIMER12);
    rcu_periph_reset_enable(RCU_TIMER12RST);
    rcu_periph_reset_disable(RCU_TIMER12RST);

    gpio_af_set(GPIOA, GPIO_AF_9, GPIO_PIN_6);       /* PA6: AF9 = TIMER12_CH0, 此时 DCI 采集已停止 */

    timer_struct_para_init(&tpara);
    tpara.prescaler = 0U;
    tpara.alignedmode = TIMER_COUNTER_EDGE;
    tpara.counterdirection = TIMER_COUNTER_UP;
    tpara.period = 0xFFFFU;
    tpara.clockdivision = TIMER_CKDIV_DIV1;
    tpara.repetitioncounter = 0U;
    timer_init(TIMER12, &tpara);

    timer_channel_input_struct_para_init(&icpara);
    icpara.icpolarity = TIMER_IC_POLARITY_RISING;
    icpara.icselection = TIMER_IC_SELECTION_DIRECTTI;
    icpara.icprescaler = TIMER_IC_PSC_DIV1;
    icpara.icfilter = 0x0U;
    timer_input_capture_config(TIMER12, TIMER_CH_0, &icpara);

    /* 外部时钟模式: 计数时钟 = CI0(PCLK) 上升沿 */
    TIMER_SMCFG(TIMER12) = (TIMER_SMCFG(TIMER12) & ~SMCFG_TRGSEL(7)) | TIMER_SMCFG_TRGSEL_CI0FE0;
    timer_slave_mode_select(TIMER12, TIMER_SLAVE_MODE_EXTERNAL0);
    timer_enable(TIMER12);

    hclk = rcu_clock_freq_get(CK_AHB);
    prev_hs = (GPIO_ISTAT(GPIOA) & hs_pin) ? 1U : 0U;
    prev_vs = (GPIO_ISTAT(GPIOG) & vs_pin) ? 1U : 0U;
    prev_cnt = TIMER_CNT(TIMER12);
    t0 = DWT_CYCCNT;
    last_cycles = t0;

    while ((vs_edges < 7U) && ((DWT_CYCCNT - t0) < (hclk / 2U)))      /* 测 3 帧, 最长 500ms */
    {
        hs = (GPIO_ISTAT(GPIOA) & hs_pin) ? 1U : 0U;
        vs = (GPIO_ISTAT(GPIOG) & vs_pin) ? 1U : 0U;
        cnt = TIMER_CNT(TIMER12);
        t1 = DWT_CYCCNT;

        dcnt = (cnt - prev_cnt) & 0xFFFFU;

        if (dcnt <= 0x8000U)                       /* 采样间隔超过半个计数周期则丢弃 */
        {
            if (hs)
            {
                pclk_in += dcnt;
                hs_cycles += (t1 - last_cycles);
            }
            else
            {
                pclk_out += dcnt;
            }
        }

        if (hs != prev_hs)
        {
            if (hs)
            {
                pulse_cycles_start = t1;
                pulse_pclk_start = cnt;
            }
            else
            {
                uint32_t w_us = (t1 - pulse_cycles_start) / (hclk / 1000000U);
                uint32_t w_pclk = (cnt - pulse_pclk_start) & 0xFFFFU;

                w_sum += w_us;
                w_pclk_sum += w_pclk;

                if (w_us < w_us_min) w_us_min = w_us;
                if (w_us > w_us_max) w_us_max = w_us;

                if (w_pclk < w_pclk_min) w_pclk_min = w_pclk;
                if (w_pclk > w_pclk_max) w_pclk_max = w_pclk;
            }

            hs_edges++;
            prev_hs = hs;
        }

        if (vs != prev_vs)
        {
            vs_edges++;
            prev_vs = vs;
        }

        prev_cnt = cnt;
        last_cycles = t1;
        rounds++;

        if ((rounds & 0x3FFU) == 0x3FFU)
        {
            FeedFwdgt();
        }
    }

    timer_disable(TIMER12);
    gpio_af_set(GPIOA, GPIO_AF_13, GPIO_PIN_6);      /* 恢复 PA6 为 DCI_PCLK */

    dur_us = (DWT_CYCCNT - t0) / (hclk / 1000000U);
    printf("[OV5640] timing: hclk=%ukHz dur=%uus vs_edges=%u rounds=%u\r\n",
           (unsigned int)(hclk / 1000U), (unsigned int)dur_us, (unsigned int)vs_edges, (unsigned int)rounds);
    printf("[OV5640]   pclk: in_href=%u out_href=%u total=%u", (unsigned int)pclk_in, (unsigned int)pclk_out,
           (unsigned int)(pclk_in + pclk_out));

    if (dur_us != 0U)
    {
        printf(" freq=%ukHz", (unsigned int)(((uint64_t)(pclk_in + pclk_out) * 1000U) / dur_us));
    }

    printf("\r\n");

    if (dur_us != 0U)
    {
        printf("[OV5640]   href: high=%uus duty=%u.%u%%", (unsigned int)(hs_cycles / (hclk / 1000000U)),
               (unsigned int)((hs_cycles * 100U) / (DWT_CYCCNT - t0)),
               (unsigned int)(((hs_cycles * 1000U) / (DWT_CYCCNT - t0)) % 10U));
    }

    printf(" pulses=%u", (unsigned int)(hs_edges / 2U));

    if ((hs_edges / 2U) != 0U)
    {
        printf(" width_us avg=%u(min %u max %u) pclk_per_pulse avg=%u(min %u max %u)",
               (unsigned int)(w_sum / (hs_edges / 2U)), (unsigned int)w_us_min, (unsigned int)w_us_max,
               (unsigned int)(w_pclk_sum / (hs_edges / 2U)), (unsigned int)w_pclk_min, (unsigned int)w_pclk_max);
    }

    printf("\r\n");
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_dci_peek
*    功能说明: 拍照失败时的只读诊断: 不经 DMA/中断, 由 CPU 直接读 DCI_DATA, 并分别试两种 PCLK 采样边沿
*    形    参: 无
*    返 回 值: 无
*    说    明: 调用时摄像头仍在输出, DCI/DMA 均已停止; 结束后恢复原 DCI_CTL
*********************************************************************************************************
*/
static void ov5640_photo_dci_peek(void)
{
    const uint32_t ctl_saved = DCI_CTL;
    uint32_t pol, k, n, val[8];

    printf("[OV5640] dci: CTL=%08X STAT0=%08X OVR=%d FV=%d\r\n",
           (unsigned int)DCI_CTL, (unsigned int)DCI_STAT0,
           (dci_flag_get(DCI_FLAG_OVR) == SET) ? 1 : 0,
           (dci_flag_get(DCI_FLAG_FV) == SET) ? 1 : 0);

    for (pol = 0; pol < 2; pol++)
    {
        DCI_CTL = (ctl_saved & ~DCI_CTL_CKS) | (pol ? DCI_CTL_CKS : 0U);
        dci_capture_enable();

        for (k = 0; k < 2000000U; k++)
        {
            if (dci_flag_get(DCI_FLAG_FV) != RESET)
            {
                break;
            }
        }

        n = 0;
        while ((n < 8U) && (dci_flag_get(DCI_FLAG_FV) != RESET))
        {
            val[n++] = DCI_DATA;
        }

        dci_capture_disable();
        while (DCI_CTL & DCI_CTL_CAP);

        printf("[OV5640] dci peek %s edge: wait=%u words=%u", pol ? "rising" : "falling",
               (unsigned int)k, (unsigned int)n);
        for (k = 0; k < n; k++)
        {
            printf(" %08X", (unsigned int)val[k]);
        }
        printf("\r\n");
    }

    DCI_CTL = ctl_saved;

    /* JPEG 模式: 忽略 HSYNC, 所有 PCLK 周期都采样; 消隐期 D 线悬停在稳定电平, 若仍读到全 0 则 DCI 数据通路未接到引脚 */
    {
        uint32_t buf[256];
        uint32_t nz = 0, got = 0;

        dci_jpeg_enable();
        dci_capture_enable();

        for (k = 0; (k < 2000000U) && (got < 256U); k++)
        {
            if (dci_flag_get(DCI_FLAG_FV) != RESET)
            {
                buf[got++] = DCI_DATA;
            }
        }

        dci_capture_disable();
        while (DCI_CTL & DCI_CTL_CAP);
        dci_jpeg_disable();
        DCI_CTL = ctl_saved;

        for (k = 0; k < got; k++)
        {
            if (buf[k] != 0U)
            {
                nz++;
            }
        }

        printf("[OV5640] dci peek jpeg-mode: words=%u nonzero=%u OVR=%d", (unsigned int)got, (unsigned int)nz,
               (dci_flag_get(DCI_FLAG_OVR) == SET) ? 1 : 0);
        for (k = 0; (k < 8U) && (k < got); k++)
        {
            printf(" %08X", (unsigned int)buf[k]);
        }
        printf("\r\n");
    }
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_is_date_dir
*    功能说明: 判断目录名是否为 YYYYMMDD 八位数字
*    形    参: name : 目录名
*    返 回 值: 1=是日期目录，0=不是
*********************************************************************************************************
*/
static uint8_t ov5640_photo_is_date_dir(const char *name)
{
    uint8_t i;

    if (strlen(name) != 8)
    {
        return 0;
    }

    for (i = 0; i < 8; i++)
    {
        if ((name[i] < '0') || (name[i] > '9'))
        {
            return 0;
        }
    }

    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_scan_files
*    功能说明: 扫描抓拍根目录下所有日期目录中的 JPG，统计数量并找出路径字典序最小的文件(最早照片)
*    形    参: oldest : 输出最早文件路径
*              count  : 输出照片总数
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_scan_files(char *oldest, uint32_t *count)
{
    DIR dir;
    DIR subdir;
    FILINFO fno;
    FILINFO sfno;
    char subpath[80];
    char fullpath[120];
    size_t len;

    oldest[0] = '\0';
    *count = 0;

    if (f_opendir(&dir, CAM_SNAPSHOT_SD_ROOT) != FR_OK)
    {
        return;
    }

    while ((f_readdir(&dir, &fno) == FR_OK) && (fno.fname[0] != '\0'))
    {
        if (!(fno.fattrib & AM_DIR) || !ov5640_photo_is_date_dir(fno.fname))
        {
            continue;
        }

        snprintf(subpath, sizeof(subpath), "%s/%s", CAM_SNAPSHOT_SD_ROOT, fno.fname);

        if (f_opendir(&subdir, subpath) != FR_OK)
        {
            continue;
        }

        while ((f_readdir(&subdir, &sfno) == FR_OK) && (sfno.fname[0] != '\0'))
        {
            if (sfno.fattrib & AM_DIR)
            {
                continue;
            }

            len = strlen(sfno.fname);

            if ((len < 5) || (strcmp(sfno.fname + len - 4, ".jpg") != 0))
            {
                continue;
            }

            snprintf(fullpath, sizeof(fullpath), "%s/%s", subpath, sfno.fname);
            (*count)++;

            if ((oldest[0] == '\0') || (strcmp(fullpath, oldest) < 0))
            {
                strcpy(oldest, fullpath);
            }
        } 

        f_closedir(&subdir);
    }

    f_closedir(&dir);
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_limit_files
*    功能说明: 保证抓拍照片总数不超过 CAM_SNAPSHOT_MAX_FILES，超出时删除最早照片
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_limit_files(void)
{
    char oldest[120];
    uint32_t count;

    ov5640_photo_scan_files(oldest, &count);

    while ((count >= CAM_SNAPSHOT_MAX_FILES) && (oldest[0] != '\0'))
    {
        printf("[OV5640] delete old photo: %s\r\n", oldest);

        if (f_unlink(oldest) != FR_OK)
        {
            break;
        }

        ov5640_photo_scan_files(oldest, &count);
    }
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_scan_latest
*    功能说明: 扫描 SD 卡抓拍目录，找路径字典序最大的 JPEG(最新一张)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void ov5640_photo_scan_latest(void)
{
    DIR dir;
    DIR subdir;
    FILINFO fno;
    FILINFO sfno;
    char subpath[80];
    char fullpath[120];
    size_t len;

    s_sd_photo_valid = 0;
    s_sd_photo_size = 0;
    s_sd_photo_path[0] = '\0';

    if (sd_fs_is_mounted() == 0U)
    {
        return;
    }

    if (f_opendir(&dir, CAM_SNAPSHOT_SD_ROOT) != FR_OK)
    {
        return;
    }

    while ((f_readdir(&dir, &fno) == FR_OK) && (fno.fname[0] != '\0'))
    {
        if (!(fno.fattrib & AM_DIR) || !ov5640_photo_is_date_dir(fno.fname))
        {
            continue;
        }

        snprintf(subpath, sizeof(subpath), "%s/%s", CAM_SNAPSHOT_SD_ROOT, fno.fname);

        if (f_opendir(&subdir, subpath) != FR_OK)
        {
            continue;
        }

        while ((f_readdir(&subdir, &sfno) == FR_OK) && (sfno.fname[0] != '\0'))
        {
            if (sfno.fattrib & AM_DIR)
            {
                continue;
            }

            len = strlen(sfno.fname);

            if ((len < 5) || (strcmp(sfno.fname + len - 4, ".jpg") != 0))
            {
                continue;
            }

            snprintf(fullpath, sizeof(fullpath), "%s/%s", subpath, sfno.fname);

            if ((s_sd_photo_valid == 0U) || (strcmp(fullpath, s_sd_photo_path) > 0))
            {
                strncpy(s_sd_photo_path, fullpath, sizeof(s_sd_photo_path) - 1);
                s_sd_photo_path[sizeof(s_sd_photo_path) - 1] = '\0';
                s_sd_photo_size = (uint32_t)sfno.fsize;
                s_sd_photo_valid = 1;
            }
        }

        f_closedir(&subdir);
    }

    f_closedir(&dir);
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_load_latest_from_sd
*    功能说明: 内存中没有本次照片时，把 SD 卡最新一张 JPEG 读入 Web 缓冲并补上 HTTP 头
*    形    参: 无
*    返 回 值: 0=成功(或已有内存照片)，其他=失败
*********************************************************************************************************
*/
uint8_t ov5640_photo_load_latest_from_sd(void)
{
    FIL fil;
    FRESULT res;
    UINT br = 0U;
    uint32_t len = 0U;
    uint32_t now;

    if (s_ov5640_photo_http_len > 0U)
    {
        return 0;
    }

    if (s_ov5640_photo_busy != 0U)
    {
        return 1;
    }

    /* 1s 节流: 页面每次刷新都会问状态，避免反复扫目录/读卡 */
    now = HAL_GetTick();

    if ((s_sd_scanned != 0U) && ((now - s_sd_scan_tick) < 1000U))
    {
        return (s_sd_photo_valid != 0U) ? 0 : 1;
    }

    s_sd_scanned = 1U;
    s_sd_scan_tick = now;

    sd_fs_lock();
    ov5640_photo_scan_latest();

    if (s_sd_photo_valid == 0U)
    {
        sd_fs_unlock();
        return 1;
    }

    res = f_open(&fil, s_sd_photo_path, FA_READ);

    if (res == FR_OK)
    {
        res = f_read(&fil, s_ov5640_photo_buf + OV5640_PHOTO_HEADER_LEN,
                     (UINT)OV5640_PHOTO_BUF_BYTES, &br);
        (void)f_close(&fil);

        if ((res == FR_OK) && (br > 4U))
        {
            len = (uint32_t)br;
        }
    }

    if (len == 0U)
    {
        sd_fs_unlock();
        return 1;
    }

    strncpy(s_ov5640_photo_path, s_sd_photo_path, sizeof(s_ov5640_photo_path) - 1);
    s_ov5640_photo_path[sizeof(s_ov5640_photo_path) - 1] = '\0';
    sd_fs_unlock();

    memcpy(s_ov5640_photo_buf, s_ov5640_photo_header, OV5640_PHOTO_HEADER_LEN);
    s_ov5640_photo_http_len = OV5640_PHOTO_HEADER_LEN + len;

    printf("[OV5640] load latest from SD: %s (%u bytes)\r\n", s_ov5640_photo_path, (unsigned int)len);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_sd_save
*    功能说明: 把 JPEG 保存到 SD 卡：根目录/日期目录/年月日时分秒.jpg
*    形    参: jpg : JPEG 数据首地址
*              len : JPEG 字节数
*    返 回 值: 0=成功，其他=失败
*********************************************************************************************************
*/
static uint8_t ov5640_photo_sd_save(uint8_t *jpg, uint32_t len)
{
    FRESULT res;
    FRESULT close_res;
    FIL fil;
    UINT bw;
    rtc_time_t tm;
    char datedir[16];
    char dirpath[64];
    char fname[32];
    char fullpath[120];
    uint8_t writebuf[1024];
    uint32_t off = 0;
    uint32_t chunk;
    uint8_t retry;

    if (!sd_fs_is_mounted())
    {
        (void)sd_fs_mount();

        if (!sd_fs_is_mounted())
        {
            return 1;
        }
    }

    res = f_mkdir(CAM_SNAPSHOT_SD_ROOT);

    if ((res != FR_OK) && (res != FR_EXIST))
    {
        return 2;
    }

    RTC_Get_Time(&tm);
    snprintf(datedir, sizeof(datedir), "%04u%02u%02u", (unsigned int)tm.year,
             (unsigned int)tm.month, (unsigned int)tm.data);
    snprintf(dirpath, sizeof(dirpath), "%s/%s", CAM_SNAPSHOT_SD_ROOT, datedir);

    res = f_mkdir(dirpath);

    if ((res != FR_OK) && (res != FR_EXIST))
    {
        return 3;
    }

    ov5640_photo_limit_files();

    snprintf(fname, sizeof(fname), "%04u%02u%02u%02u%02u%02u.jpg", (unsigned int)tm.year,
             (unsigned int)tm.month, (unsigned int)tm.data, (unsigned int)tm.hour,
             (unsigned int)tm.min, (unsigned int)tm.sec);
    snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, fname);

    res = f_open(&fil, fullpath, FA_CREATE_ALWAYS | FA_WRITE);

    if (res != FR_OK)
    {
        printf("[OV5640] sd open fail: %s, res=%d\r\n", fullpath, (int)res);
        return 4;
    }

    while (off < len)
    {
        chunk = len - off;

        if (chunk > sizeof(writebuf))
        {
            chunk = sizeof(writebuf);
        }

        memcpy(writebuf, jpg + off, chunk);

        for (retry = 0; retry < 3U; retry++)
        {
            /* 写盘期间禁止任务切换: SDIO 轮询供数，被抢占会导致发送下溢(TXURE)写失败 */
            vTaskSuspendAll();
            res = f_write(&fil, writebuf, chunk, &bw);
            (void)xTaskResumeAll();

            if ((res == FR_OK) && (bw == chunk))
            {
                break;
            }

            (void)f_lseek(&fil, off);       /* 回到本块起点重试 */
        }

        if ((res != FR_OK) || (bw != chunk))
        {
            break;
        }

        off += bw;
    }

    vTaskSuspendAll();
    close_res = f_close(&fil);
    (void)xTaskResumeAll();

    if (close_res != FR_OK)
    {
        printf("[OV5640] sd close fail: res=%d\r\n", (int)close_res);
    }

    if ((res != FR_OK) || (off != len))
    {
        printf("[OV5640] sd write fail: res=%d, off=%u/%u\r\n",
               (int)res, (unsigned int)off, (unsigned int)len);
        sd_fs_unmount();
        (void)sd_fs_mount();
        return 5;
    }

    strncpy(s_ov5640_photo_path, fullpath, sizeof(s_ov5640_photo_path) - 1);
    s_ov5640_photo_path[sizeof(s_ov5640_photo_path) - 1] = '\0';
    printf("[OV5640] photo saved: %s (%u bytes)\r\n", fullpath, (unsigned int)len);

    /* 保存后立即回查目录项: FR_OK 说明文件确实落盘, FR_NO_FILE 说明 f_close 的目录项没写进去 */
    {
        FILINFO fi;
        FRESULT st = f_stat(fullpath, &fi);

        printf("[OV5640] stat after save: res=%d size=%lu\r\n", (int)st,
               (st == FR_OK) ? (unsigned long)fi.fsize : 0UL);
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_capture
*    功能说明: 采集一帧 OV5640 JPEG 图片并生成 Web 可直接返回的 HTTP 数据
*    形    参: 无
*    返 回 值: 0=成功，其他=失败
*********************************************************************************************************
*/
uint8_t ov5640_photo_capture(void)
{
    uint8_t ret;
    uint8_t wait = 0U;
    uint8_t acquired = 0U;

    /* 采集硬件与共享缓冲只有一套: 另一路采集或门磁上传读取内存期间短暂等待，避免并发覆盖 */
    while (wait < 20U)
    {
        taskENTER_CRITICAL();
        if ((s_ov5640_photo_busy == 0U) && (s_ov5640_photo_readers == 0U))
        {
            s_ov5640_photo_busy = 1U;
            acquired = 1U;
        }
        taskEXIT_CRITICAL();

        if (acquired != 0U)
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        wait++;
    }

    if (acquired == 0U)
    {
        printf("[OV5640] photo busy (busy=%u readers=%u), skip\n",
               (unsigned)s_ov5640_photo_busy, (unsigned)s_ov5640_photo_readers);
        return 7;
    }

    ret = ov5640_photo_capture_once();
    s_ov5640_photo_busy = 0U;
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_capture_once
*    功能说明: 采集一帧 OV5640 JPEG 图片并生成 Web 可直接返回的 HTTP 数据
*    形    参: 无
*    返 回 值: 0=成功，其他=失败
*********************************************************************************************************
*/
static uint8_t ov5640_photo_capture_once(void)
{
    uint8_t frame;
    uint8_t res;
    uint8_t *pbuf;
    uint32_t i;
    uint32_t jpg_start = 0;
    uint32_t jpg_len = 0;
    uint32_t cnt_ff = 0;
    uint32_t cnt_d8 = 0;
    uint32_t cnt_d9 = 0;
    uint32_t cnt_soi_rev = 0;
    uint16_t timeout;
    uint8_t k;

    if (ov5640_init() != 0)
    {
        printf("[OV5640] photo fail: init\r\n");
        return 1;
    }

    ov5640_jpeg_mode();
    ov5640_outsize_set(16, 4, 640, 480);
    ov5640_test_pattern(0);

    bsp_InitDCI();
    bsp_DciSetFrameCallback(ov5640_photo_frame_callback);
    bsp_DciSetDmaCallback(ov5640_photo_dma_callback);
    bsp_DciDmaInit((uint32_t)s_ov5640_photo_line[0], (uint32_t)s_ov5640_photo_line[1],
                   OV5640_PHOTO_LINE_WORDS, 2, 1);

    memcpy(s_ov5640_photo_buf, s_ov5640_photo_header, OV5640_PHOTO_HEADER_LEN);

    s_dma_cb_count = 0;
    s_dma_cb_seq = 0;

    for (frame = 0; frame < (OV5640_PHOTO_DISCARD_FRAMES + 1); frame++)
    {
        s_ov5640_photo_active = 1;
        s_ov5640_photo_done = 0;
        s_ov5640_photo_len = 0;
        s_ov5640_photo_overflow = 0;

        bsp_DciStart();
        timeout = 0;

        while (!s_ov5640_photo_done)
        {
            dwt_delay_ms(1);
            FeedFwdgt();

            if (++timeout >= 3000)
            {
                break;
            }
        }

        if (!s_ov5640_photo_done)
        {
            printf("[OV5640] photo fail: frame %d timeout, len=%u\r\n",
                   (int)(frame + 1), (unsigned int)s_ov5640_photo_len);
            bsp_DciStop();
            s_ov5640_photo_active = 0;
            return 2;
        }

        if (frame < OV5640_PHOTO_DISCARD_FRAMES)
        {
            bsp_DciDmaRestart(OV5640_PHOTO_LINE_WORDS);
        }
        else
        {
            bsp_DciStop();
        }
    }

    s_ov5640_photo_active = 0;

    if (s_ov5640_photo_overflow || (s_ov5640_photo_len < 4))
    {
        printf("[OV5640] photo fail: overflow=%d, len=%u\r\n",
               (int)s_ov5640_photo_overflow, (unsigned int)s_ov5640_photo_len);
        return 3;
    }

    pbuf = s_ov5640_photo_buf + OV5640_PHOTO_HEADER_LEN;

    for (i = 0; (i + 1) < s_ov5640_photo_len; i++)
    {
        if ((pbuf[i] == 0xFF) && (pbuf[i + 1] == 0xD8))
        {
            jpg_start = i;
        }

        if ((pbuf[i] == 0xFF) && (pbuf[i + 1] == 0xD9) && (i > jpg_start))
        {
            jpg_len = i - jpg_start + 2;
            break;
        }
    }

    if ((jpg_len == 0) || (jpg_len > OV5640_PHOTO_BUF_BYTES))
    {
        printf("[OV5640] photo fail: no SOI/EOI, len=%u, start=%u\r\n",
               (unsigned int)s_ov5640_photo_len, (unsigned int)jpg_start);
        printf("[OV5640] first32:");
        for (k = 0; (k < 32) && (k < s_ov5640_photo_len); k++)
        {
            printf(" %02X", pbuf[k]);
        }
        printf("\r\n");

        for (i = 0; (i + 1) < s_ov5640_photo_len; i++)
        {
            if (pbuf[i] == 0xFF) cnt_ff++;
            if (pbuf[i] == 0xD8) cnt_d8++;
            if (pbuf[i] == 0xD9) cnt_d9++;
            if ((pbuf[i] == 0xD8) && (pbuf[i + 1] == 0xFF)) cnt_soi_rev++;
        }
        printf("[OV5640] bytes FF=%u D8=%u D9=%u D8FF=%u\r\n",
               (unsigned int)cnt_ff, (unsigned int)cnt_d8, (unsigned int)cnt_d9, (unsigned int)cnt_soi_rev);
        ov5640_photo_dump_hist(pbuf, s_ov5640_photo_len);
        ov5640_photo_dump_dma();
        ov5640_photo_dump_pins();
        ov5640_photo_measure_timing();
        ov5640_photo_dci_peek();
        return 4;
    }

    /* 先写入 SD 卡，再把有效 JPEG 前移到 HTTP 数据区，Web 仍显示刚刚这一张 */
    sd_fs_lock();
    res = ov5640_photo_sd_save(pbuf + jpg_start, jpg_len);
    sd_fs_unlock();

    if (res == 1)
    {
        printf("[OV5640] photo fail: SD card not mounted\r\n");
        ov5640_power_down(1);
        return 5;
    }

    if (res != 0)
    {
        printf("[OV5640] photo fail: SD write res=%d\r\n", (int)res);
        ov5640_power_down(1);
        return 6;
    }

    memmove(pbuf, pbuf + jpg_start, jpg_len);
    s_ov5640_photo_http_len = OV5640_PHOTO_HEADER_LEN + jpg_len;
    ov5640_power_down(1);

    printf("[OV5640] photo captured: %u bytes\r\n", (unsigned int)jpg_len);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_is_ready
*    功能说明: 查询是否已有可显示的照片
*    形    参: 无
*    返 回 值: 1=已拍照，0=未拍照
*********************************************************************************************************
*/
uint8_t ov5640_photo_is_ready(void)
{
    return (s_ov5640_photo_http_len > 0) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_get_size
*    功能说明: 获取最近一张照片的 JPEG 字节数(不含 HTTP 头)
*    形    参: 无
*    返 回 值: JPEG 字节数
*********************************************************************************************************
*/
uint32_t ov5640_photo_get_size(void)
{
    if (s_ov5640_photo_http_len == 0U)
    {
        (void)ov5640_photo_load_latest_from_sd();
    }

    return (s_ov5640_photo_http_len > OV5640_PHOTO_HEADER_LEN) ?
           (s_ov5640_photo_http_len - OV5640_PHOTO_HEADER_LEN) : 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_get_path
*    功能说明: 获取最近一张照片的 SD 卡路径
*    形    参: 无
*    返 回 值: 路径字符串，未拍照时为空串
*********************************************************************************************************
*/
const char *ov5640_photo_get_path(void)
{
    if (s_ov5640_photo_http_len == 0U)
    {
        (void)ov5640_photo_load_latest_from_sd();
    }

    return s_ov5640_photo_path;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_get_http
*    功能说明: 获取 Web 服务可直接返回的 HTTP 头 + JPEG 数据
*    形    参: ppdata : 输出数据指针
*              plen   : 输出数据长度
*    返 回 值: 0=成功，1=尚无照片
*********************************************************************************************************
*/
uint8_t ov5640_photo_get_http(const uint8_t **ppdata, uint32_t *plen)
{
    if (s_ov5640_photo_http_len == 0)
    {
        return 1;
    }

    *ppdata = s_ov5640_photo_buf;
    *plen = s_ov5640_photo_http_len;
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_photo_get_jpeg
*    功能说明: 获取内存中最近一帧 JPEG 的纯数据指针与长度(不含 HTTP 头)，供上传模块直接读取，
*              避免依赖 SD 卡文件系统(FatFs 目录项未落盘会导致 f_open 返回 FR_NO_FILE)
*    形    参: ppdata : 输出数据指针(指向 s_ov5640_photo_buf 内部, 只在下次拍照前有效)
*              plen   : 输出 JPEG 字节数
*    返 回 值: 0=成功，1=尚无照片
*********************************************************************************************************
*/
uint8_t ov5640_photo_get_jpeg(const uint8_t **ppdata, uint32_t *plen)
{
    if ((ppdata == NULL) || (plen == NULL))
    {
        return 1;
    }

    if (s_ov5640_photo_http_len <= OV5640_PHOTO_HEADER_LEN)
    {
        return 1;
    }

    *ppdata = s_ov5640_photo_buf + OV5640_PHOTO_HEADER_LEN;
    *plen   = s_ov5640_photo_http_len - OV5640_PHOTO_HEADER_LEN;
    return 0;
}

uint8_t ov5640_photo_acquire_jpeg(const uint8_t **ppdata, uint32_t *plen)
{
    uint8_t ret = 1U;

    if ((ppdata == NULL) || (plen == NULL))
    {
        return 1;
    }

    taskENTER_CRITICAL();
    if ((s_ov5640_photo_busy == 0U) && (s_ov5640_photo_http_len > OV5640_PHOTO_HEADER_LEN))
    {
        s_ov5640_photo_readers++;
        *ppdata = s_ov5640_photo_buf + OV5640_PHOTO_HEADER_LEN;
        *plen   = s_ov5640_photo_http_len - OV5640_PHOTO_HEADER_LEN;
        ret = 0U;
    }
    taskEXIT_CRITICAL();
    return ret;
}

void ov5640_photo_release_jpeg(void)
{
    taskENTER_CRITICAL();
    if (s_ov5640_photo_readers > 0U)
    {
        s_ov5640_photo_readers--;
    }
    taskEXIT_CRITICAL();
}
/*****************************************  (END OF FILE) *********************************************/
