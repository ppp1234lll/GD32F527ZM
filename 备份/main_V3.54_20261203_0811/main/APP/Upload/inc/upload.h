#ifndef _UPLOAD_H_
#define _UPLOAD_H_

/* 修改记录: V1.1 2026-12-01 zb/zh 新增 upload_lwip_get_transport()/upload_gsm_get_transport()，
 *           供箱门拍照上报复用日志上传的 HTTP 分片通道 */
#include "./SYSTEM/sys/sys.h"
#include "./Upload/inc/upload_http.h"

typedef enum
{
    UPLOAD_MODE_NULL = 0,
    UPLOAD_MODE_LWIP = 1,
    UPLOAD_MODE_GPRS = 2,
} upload_mode_t;

#define UPLOAD_CHUNK_SIZE                   1024U
#define UPLOAD_DEFAULT_URL                  "/fnwlw/oss/deviceLog"

typedef struct
{
    uint8_t mode;
    uint8_t ip[4];
    uint32_t port;
    char url[128];
} upload_param_t;

/* 供外部调用 */
void upload_set_upload_addr(void);   /* 每次上传前从系统配置同步 IP、端口 */
void upload_set_upload_mode(uint8_t mode);
uint8_t upload_get_mode_function(void);
void *upload_get_infor_function(void);

/* 后台上传任务创建(由 eth/gsm 主循环按上传模式调用) */
void upload_lwip_task_create(void);
void upload_gsm_task_create(void);
void upload_lwip_delete(void);   /* 在 eth 任务上下文同步删除已完成的有线上传任务 */
void upload_gsm_delete(void);    /* 在 gsm 任务上下文同步删除已完成的无线上传任务 */

/* 取传输层回调，供门磁拍照等其它业务复用同一套 HTTP 分片上传 */
const upload_http_transport_t *upload_lwip_get_transport(void);
const upload_http_transport_t *upload_gsm_get_transport(void);

#endif


