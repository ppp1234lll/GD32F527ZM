/*
*********************************************************************************************************
*    函 数 名: OV5640 拍照(Web服务)模块
*    功能说明: ov5640_photo.h
*    形    参: V1.4
*    返 回 值: 提供一次 JPEG 拍照、SD 卡存储、图片状态查询与 HTTP 图片数据接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，供 WEB 拍照测试页调用
*        V1.1    2026-12-01   zb/zh    拍照写入 SD 卡，最多保留 1000 张，增加最新文件路径查询
*        V1.2    2026-12-01   zb/zh    增加 ov5640_photo_probe_pins() 调试接口
*        V1.3    2026-12-01   zb/zh    按参考例程修正后删除临时探针接口
*        V1.4    2026-12-01   zb/zh    新增 ov5640_photo_load_latest_from_sd()，Web 可显示 SD 卡最新照片
*        V1.5    2026-12-02   zb/zh    新增 ov5640_photo_get_jpeg()：直接取内存中最近一帧 JPEG(不含 HTTP 头)，供上传模块使用
*        V1.6    2026-12-03   zb/zh    新增 ov5640_photo_acquire_jpeg()/release_jpeg() 锁定内存缓冲，防止上传期间被网页拍照覆盖
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __OV5640_PHOTO_H
#define __OV5640_PHOTO_H

#include <stdint.h>

/* WEB 动态图片地址 */
#define OV5640_PHOTO_URL                 "/photo.jpg"

uint8_t ov5640_photo_capture(void);
uint8_t ov5640_photo_is_ready(void);
uint32_t ov5640_photo_get_size(void);
const char *ov5640_photo_get_path(void);
uint8_t ov5640_photo_load_latest_from_sd(void);   /* 内存无照片时加载 SD 卡最新一张 */
uint8_t ov5640_photo_get_http(const uint8_t **ppdata, uint32_t *plen);
uint8_t ov5640_photo_get_jpeg(const uint8_t **ppdata, uint32_t *plen);   /* 内存中最近一帧 JPEG(纯数据) */
uint8_t ov5640_photo_acquire_jpeg(const uint8_t **ppdata, uint32_t *plen); /* 锁定并读取内存 JPEG，用完必须 release */
void ov5640_photo_release_jpeg(void);                                      /* 释放内存 JPEG 读取锁 */

#endif
/*****************************************  (END OF FILE) *********************************************/
