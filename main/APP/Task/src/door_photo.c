/*
*********************************************************************************************************
*    函 数 名: 箱门开启拍照上报模块
*    功能说明: door_photo.c
*    形    参: V1.7
*    返 回 值: 检测箱门由关变开时抓拍一帧 JPEG 存 SD 卡；上传平台受 configUSE_PHOTO_UPLOAD 宏控制
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建：门开沿触发拍照，复用 upload_http 三步分片上传(服务器地址与日志上报相同)
*        V1.1    2026-12-01   zb/zh    任务栈加大到 4096 字；读卡前后加 FatFs 锁(与 sd_fs 后台刷新互斥)
*        V1.2    2026-12-01   zb/zh    修复上传报 -25(get file size failed)：size 回调改用 ov5640_photo_get_size()；
*                                   链路选择支持 AUTO 模式(有线未就绪自动改走 4G)
*                                    链路选择支持 AUTO 模式(有线未就绪自动改走 4G)
*        V1.3    2026-12-02   zb/zh    打开/读取照片失败时打印具体原因(无路径/未挂载/f_open 的 FRESULT/文件长度)，定位 step2 -25
*        V1.4    2026-12-02   zb/zh    打开失败时追加 f_stat 回查结果，区分"文件确实不存在"与"仅 f_open 失败"
*        V1.5    2026-12-02   zb/zh    上传数据源改为优先直读内存 JPEG(ov5640_photo_get_jpeg)，不再依赖 FatFs 目录项；
*                                    SD 卡仅用于存证，仅在内存无照片时回退读卡，保证门磁照片必能上传
*        V1.6    2026-12-03   zb/zh    改用 ov5640_photo_acquire_jpeg/release_jpeg 锁定共享缓冲，防上传期间被网页拍照覆盖
*        V1.7    2026-12-04   zb/zh    上传受 configUSE_PHOTO_UPLOAD 宏控制(默认0)：关闭时抓拍仍存 SD 卡，不编译上传代码
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "appconfig.h"
#include "./Task/inc/door_photo.h"
#include "./Task/inc/det.h"
#include "./Task/inc/app.h"
#include "./Driver/inc/ov5640_photo.h"
#if (configUSE_PHOTO_UPLOAD == 1)
#include "./Upload/inc/upload.h"
#include "./Upload/inc/upload_http.h"
#endif
#include "sd_fs.h"
#include "ff.h"

/*
*********************************************************************************************************
*                                           宏定义
*********************************************************************************************************
*/
#define DOOR_PHOTO_POLL_MS              200U        /* 箱门状态检测周期 */
#define DOOR_PHOTO_COOLDOWN_MS          10000U      /* 相邻两次抓拍最小间隔 */
#define DOOR_PHOTO_STK_SIZE             2048U       /* 任务栈(字)：静态栈深 3920B，8KB 留 >2 倍余量 */
#define DOOR_PHOTO_TASK_PRIO            3U          /* 低于采集/上报主任务 */
#if (configUSE_PHOTO_UPLOAD == 1)
#define DOOR_PHOTO_UPLOAD_TYPE          "PHOTO"     /* 上报文件类型(与日志上报同一接口) */
#endif

/*
*********************************************************************************************************
*                                           变量定义
*********************************************************************************************************
*/
#if (configUSE_PHOTO_UPLOAD == 1)
static FIL      s_door_photo_fil;                   /* SD 卡兜底数据源 */
static uint32_t s_door_photo_size = 0U;             /* 本张照片长度 */
static uint8_t  s_door_photo_opened = 0U;           /* 1=SD 文件已打开 */

static const uint8_t *s_door_photo_mem = NULL;      /* 内存 JPEG 数据源(优先使用) */
static uint32_t s_door_photo_mem_len = 0U;
static uint32_t s_door_photo_mem_off = 0U;
#endif

#if (configUSE_PHOTO_UPLOAD == 1)
/*
*********************************************************************************************************
*    函 数 名: door_photo_src_open
*    功能说明: 上传数据源-优先取内存中刚采集的 JPEG(不依赖 FatFs, 上传必成)；
*              内存无照片时回退到 SD 卡文件
*    形    参: 无
*    返 回 值: 0=成功，其他=失败
*********************************************************************************************************
*/
static int8_t door_photo_src_open(void)
{
    if (s_door_photo_mem != NULL)
    {
        ov5640_photo_release_jpeg();
        s_door_photo_mem = NULL;
    }

    if (ov5640_photo_acquire_jpeg(&s_door_photo_mem, &s_door_photo_mem_len) == 0)
    {
        s_door_photo_mem_off = 0U;
        printf("[DOOR] src open: memory %lu bytes\n", (unsigned long)s_door_photo_mem_len);
        return 0;
    }

    s_door_photo_mem = NULL;

    {
    FRESULT res;
    const char *path = ov5640_photo_get_path();

    if ((path == NULL) || (path[0] == '\0'))
    {
        printf("[DOOR] src open fail: no path\n");
        return -1;
    }

    if (sd_fs_is_mounted() == 0U)
    {
        printf("[DOOR] src open fail: sd not mounted\n");
        return -1;
    }

    /* 只在打开文件时短暂持锁，避免整个上传过程占住 FatFs(会让网页拍照卡住) */
    sd_fs_lock();
    res = f_open(&s_door_photo_fil, path, FA_READ);

    if (res != FR_OK)
    {
        FILINFO fi;
        FRESULT st;

        sd_fs_unlock();
        sd_fs_lock();
        st = f_stat(path, &fi);
        sd_fs_unlock();
        printf("[DOOR] src open fail: %s res=%d stat=%d\n", path, (int)res, (int)st);
        return -1;
    }

    s_door_photo_size = (uint32_t)f_size(&s_door_photo_fil);
    s_door_photo_opened = 1U;
    sd_fs_unlock();
    printf("[DOOR] src open ok: %s size=%lu\n", path, (unsigned long)s_door_photo_size);
    return 0;
    }
}

/*
*********************************************************************************************************
*    函 数 名: door_photo_src_read
*    功能说明: 上传数据源-顺序读取；内存源直接拷贝，SD 源每片短暂持锁
*    形    参: buf 输出缓冲; size 缓冲容量; read_len 实际读取字节数
*    返 回 值: 0=成功，其他=失败
*********************************************************************************************************
*/
static int8_t door_photo_src_read(uint8_t *buf, uint32_t size, int *read_len)
{
    uint32_t left;

    if ((buf == NULL) || (read_len == NULL))
    {
        return -1;
    }

    if (s_door_photo_mem != NULL)
    {
        left = s_door_photo_mem_len - s_door_photo_mem_off;

        if (left > size)
        {
            left = size;
        }

        if (left > 0U)
        {
            memcpy(buf, s_door_photo_mem + s_door_photo_mem_off, left);
        }

        s_door_photo_mem_off += left;
        *read_len = (int)left;
        return 0;
    }

    {
    UINT br = 0U;
    FRESULT res;

    if (s_door_photo_opened == 0U)
    {
        return -1;
    }

    sd_fs_lock();
    res = f_read(&s_door_photo_fil, buf, (UINT)size, &br);
    sd_fs_unlock();

    if (res != FR_OK)
    {
        printf("[DOOR] src read fail: res=%d br=%u\n", (int)res, (unsigned)br);
        return -1;
    }

    *read_len = (int)br;
    return 0;
    }
}

/*
*********************************************************************************************************
*    函 数 名: door_photo_src_close
*    功能说明: 上传数据源-释放内存指针 / 关闭 SD 文件
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void door_photo_src_close(void)
{
    if (s_door_photo_mem != NULL)
    {
        ov5640_photo_release_jpeg();
        s_door_photo_mem = NULL;
    }
    s_door_photo_mem_len = 0U;
    s_door_photo_mem_off = 0U;

    if (s_door_photo_opened != 0U)
    {
        sd_fs_lock();
        (void)f_close(&s_door_photo_fil);
        s_door_photo_opened = 0U;
        sd_fs_unlock();
    }
}

/*
*********************************************************************************************************
*    函 数 名: door_photo_src_size
*    功能说明: 上传数据源-取文件长度
*    形    参: 无
*    返 回 值: 文件字节数
*********************************************************************************************************
*/
static uint32_t door_photo_src_size(void)
{
    uint32_t size = ov5640_photo_get_size();    /* 拍照后内存中已知本张 JPEG 长度 */

    if (size == 0U)
    {
        size = s_door_photo_size;               /* 文件已打开时用实际文件长度 */
    }

    return size;
}

static const upload_http_source_t s_door_photo_source =
{
    door_photo_src_open,
    door_photo_src_read,
    door_photo_src_close,
    door_photo_src_size,
};

/*
*********************************************************************************************************
*    函 数 名: door_photo_upload
*    功能说明: 把最近一张抓拍照片按日志上报相同的 HTTP 分片通道上传(地址取同一份服务器配置)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void door_photo_upload(void)
{
    const char *path;
    const char *name;
    const upload_http_transport_t *transport;
    upload_http_request_t request;
    int http_status = 0;
    int8_t ret;

    path = ov5640_photo_get_path();

    if ((path == NULL) || (path[0] == '\0'))
    {
        printf("[DOOR] no photo path, skip upload\n");
        return;
    }

    /* 上传文件名取 SD 卡路径最后一段(20261201170253.jpg) */
    name = strrchr(path, '/');
    name = (name != NULL) ? (name + 1) : path;

    if ((app_get_network_mode() == SERVER_MODE_GPRS) ||
        ((app_get_network_mode() != SERVER_MODE_LWIP) && (g_lwipdev.netif_state == 0U)))
    {
        transport = upload_gsm_get_transport();     /* 4G / 有线未就绪时走无线通道 */
    }
    else if (g_lwipdev.netif_state != 0U)
    {
        transport = upload_lwip_get_transport();
    }
    else
    {
        printf("[DOOR] eth not ready, keep photo on SD\n");
        return;
    }

    if (transport == NULL)
    {
        printf("[DOOR] no upload transport\n");
        return;
    }

    memset(&request, 0, sizeof(request));
    request.upload_file_name = name;
    request.log_type = DOOR_PHOTO_UPLOAD_TYPE;
    request.finish_md5_enable = UPLOAD_HTTP_FINISH_MD5_DISABLE;

    printf("[DOOR] upload photo %s (mode=%d)\n", name, (int)app_get_network_mode());

    ret = upload_http_file_function_ex(&request, transport, &s_door_photo_source, &http_status);

    if (ret == UPLOAD_HTTP_OK)
    {
        printf("[DOOR] upload photo OK\n");
    }
    else
    {
        printf("[DOOR] upload photo FAILED, ret=%d status=%d\n", (int)ret, http_status);
    }
}
#endif /* configUSE_PHOTO_UPLOAD */

/*
*********************************************************************************************************
*    函 数 名: door_photo_task
*    功能说明: 箱门检测任务：检测到"关->开"并满足冷却时间时抓拍并存 SD 卡(configUSE_PHOTO_UPLOAD=1 时再上报)
*    形    参: pvParameters 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
void door_photo_task(void *pvParameters)
{
    uint8_t last_status = 2U;       /* 上电按"关"处理，首次检测到开即为上升沿 */
    uint16_t cooldown = 0U;
    uint8_t res;

    (void)pvParameters;

    printf("[DOOR] task start, poll=%ums cooldown=%ums\n",
           (unsigned int)DOOR_PHOTO_POLL_MS, (unsigned int)DOOR_PHOTO_COOLDOWN_MS);
    for (;;)
    {
        uint8_t status = det_get_cabinet_door_status();

        if ((status == 1U) && (last_status != 1U) && (cooldown == 0U))
        {
            printf("[DOOR] cabinet door opened, capture photo\n");

            sd_fs_suspend();
            res = ov5640_photo_capture();       /* 内部复位摄像头、采集 JPEG 并写 SD 卡 */
            sd_fs_resume();

            if (res == 0U)
            {
#if (configUSE_PHOTO_UPLOAD == 1)
                door_photo_upload();
#else
                printf("[DOOR] photo saved to SD, upload disabled by configUSE_PHOTO_UPLOAD\n");
#endif
            }
            else
            {
                printf("[DOOR] capture failed, res=%d\n", (int)res);
            }

            cooldown = (uint16_t)(DOOR_PHOTO_COOLDOWN_MS / DOOR_PHOTO_POLL_MS);
        }

        if (cooldown > 0U)
        {
            cooldown--;
        }

        last_status = status;
        vTaskDelay(pdMS_TO_TICKS(DOOR_PHOTO_POLL_MS));
    }
}

/*
*********************************************************************************************************
*    函 数 名: door_photo_task_create
*    功能说明: 创建箱门拍照上报任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void door_photo_task_create(void)
{
    xTaskCreate((TaskFunction_t)door_photo_task,
                (const char *)"door_photo",
                (uint16_t)DOOR_PHOTO_STK_SIZE,
                (void *)NULL,
                (UBaseType_t)DOOR_PHOTO_TASK_PRIO,
                (TaskHandle_t *)NULL);
}
/******************************************  (END OF FILE)  **********************************************/
