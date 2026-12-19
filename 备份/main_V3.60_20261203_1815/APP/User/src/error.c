/*
*********************************************************************************************************
*    函 数 名: 故障码管理模块
*    功能说明: error.c
*    形    参: V1.5
*    返 回 值: 故障码的设置、清除、查询与上报字符串(ERR=)拼接
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-23   zb/zh    直流输入断电码 ELEC_DC_MAIN_POWER 不再被市电断电码屏蔽，其余故障码维持旧逻辑
*        V1.2    2026-11-23   zb/zh    市电断电码不再清空故障列表(去掉 fault_count=1)，改为正常去重后追加，避免抹掉直流断电等已报故障
*        V1.3    2026-11-23   zb/zh    撤销 V1.2 的清空方式改动，恢复"市电断电后只保留该故障码"的旧逻辑；被清掉的直流断电码改由 alarm.c 补回
*        V1.4    2026-11-23   zb/zh    改回只在 Error_Set 内处理：市电断电清空列表时若已有直流断电码则一并保留(最多2条)，不再需要 alarm.c 侧补码
*        V1.5    2026-11-23   zb/zh    保留范围由"仅直流断电"扩大到直流断电/过压/欠压三个码，新增 IS_DC_IN_FAULT_CODE 宏统一判断
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./User/inc/error.h"
#include "stdint.h"
#include "string.h"
#include "stdio.h"

/* 直流输入类故障码(断电/过压/欠压)：市电断电清空故障列表时需一并保留 */
#define IS_DC_IN_FAULT_CODE(code)   (((code) == ELEC_DC_MAIN_POWER) || \
                                     ((code) == ELEC_DC_OVER_V)     || \
                                     ((code) == ELEC_DC_LOW_V))

// 电、网、传感器故障
ErrorFault_t sg_err_status = {0};

/*
*********************************************************************************************************
*    函 数 名: Error_Set
*    功能说明: 标记错误发生
*    形    参: 
*    返 回 值: 错误索引
*    返 回 值: 无
*********************************************************************************************************
*/
void Error_Set(uint32_t item_idx)
{
    if (item_idx == ELEC_MAIN_AC)
    {
        uint32_t dc_keep[3];
        uint8_t  dc_cnt = 0;
        uint8_t  i;

        /* 市电断电后只保留本码，但列表中已有的直流输入类故障码(断电/过压/欠压)要一起保留，
           否则被清掉后对应状态不再产生跳变，这些故障码就永远不显示 */
        for (i = 0; i < sg_err_status.fault_count; i++)
        {
            if (IS_DC_IN_FAULT_CODE(sg_err_status.fault_index[i]))
            {
                dc_keep[dc_cnt++] = sg_err_status.fault_index[i];
            }
        }

        sg_err_status.fault_index[0] = ELEC_MAIN_AC;
        sg_err_status.fault_count = 1;

        for (i = 0; i < dc_cnt; i++)
        {
            sg_err_status.fault_index[sg_err_status.fault_count++] = dc_keep[i];
        }
        return;
    }

    for (uint8_t i = 0; i < sg_err_status.fault_count; i++)
    {
        if (sg_err_status.fault_index[i] == ELEC_MAIN_AC)
        {
            if (!IS_DC_IN_FAULT_CODE(item_idx))
            {
                return;
            }
            break;
        }
    }

    // 检查错误是否已存在
    for (uint8_t i = 0; i < sg_err_status.fault_count; i++)
    {
        if (sg_err_status.fault_index[i] == item_idx)
        {
            return; // 错误已存在，无需重复添加
        }
    }
    
    // 添加新错误
    if (sg_err_status.fault_count < 32)
    {
        sg_err_status.fault_index[sg_err_status.fault_count] = item_idx;
        sg_err_status.fault_count++;
    }
}

/*
*********************************************************************************************************
*    函 数 名: Error_Clear
*    功能说明: 清除指定错误
*    形    参: 
*    返 回 值: 错误索引
*    返 回 值: 无
*********************************************************************************************************
*/
void Error_Clear(uint32_t item_idx)
{
    // 查找并清除错误
    for (uint8_t i = 0; i < sg_err_status.fault_count; i++)
    {
        if (sg_err_status.fault_index[i] == item_idx)
        {
            // 移除错误（将最后一个错误移到当前位置）
            sg_err_status.fault_index[i] = sg_err_status.fault_index[sg_err_status.fault_count - 1];
            sg_err_status.fault_count--;
            break;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: Error_Check
*    功能说明: 查询错误是否发生
*    形    参: 
*    返 回 值: 错误组
* @param item_idx: 组内错误索引
*    返 回 值: 1-发生，0-未发生
*********************************************************************************************************
*/
uint8_t Error_Check(uint32_t item_idx)
{
    // 查找错误是否存在
    for (uint8_t i = 0; i < sg_err_status.fault_count; i++)
    {
        if (sg_err_status.fault_index[i] == item_idx)
        {
            return 1; // 错误存在
        }
    }
    
    return 0; // 错误不存在
}

/*
*********************************************************************************************************
*    函 数 名: Error_GetAllCodes
*    功能说明: 遍历所有错误，返回错误码数组
*    形    参: 
*    返 回 值: 输出错误码数组
*    返 回 值: 错误数量；-1=参数无效
*********************************************************************************************************
*/
int8_t Error_GetAllCodes(uint32_t* codes)
{
    if (codes == NULL) return -1;
    
    for (uint8_t i = 0; i < sg_err_status.fault_count; i++) 
    {
        codes[i] = sg_err_status.fault_index[i];
    }

    return (sg_err_status.fault_count > 127) ? 127 : (int8_t)sg_err_status.fault_count;
}

/*
*********************************************************************************************************
*    函 数 名: Error_Get_Codesbuf
*    功能说明: 获取所有错误码拼接字符串
*    形    参: 
*    返 回 值: 错误码数组首地址
* @param max_len: codes 缓冲区的最大长度（包含 '\0'）
*    返 回 值: -1-失败；其他-成功读取的个数
*********************************************************************************************************
*/
int8_t Error_Get_Codesbuf(uint8_t* codes, uint16_t max_len)
{
    if (codes == NULL || max_len == 0) return -1;
    
    uint16_t err_count = sg_err_status.fault_count;
    uint8_t buf[16] = {0};
    uint16_t current_len = 0;

    // 生成格式：ERR=数量,故障码1,故障码2;
    // 写入前缀和数量
    snprintf((char*)buf, sizeof(buf), "ERR=%u", (unsigned)err_count);
    strcat((char*)codes, (char*)buf);
    current_len += strlen((char*)buf);
    
    // 写入故障码
    if (err_count > 0)
    {
        for (uint8_t i = 0; i < err_count; i++) 
        {
            if (current_len + 10 >= max_len)
            {
                goto finish; // 超过最大长度，提前结束拼接
            }

            // 将故障码转换为字符串并添加逗号分隔符
            snprintf((char*)buf, sizeof(buf), ",%08X", sg_err_status.fault_index[i]);
            strcat((char*)codes, (char*)buf);
            current_len += strlen((char*)buf);
        }
    }
    
finish:
    // 添加分号结尾
    if (current_len + 2 <= max_len)
    {
        strcat((char*)codes, ";");
    }
    
    return (err_count > 127) ? 127 : (int8_t)err_count;
}


/*
*********************************************************************************************************
*    函 数 名: Error_GetCount
*    功能说明: 查询错误数量
*    形    参: 
*    返 回 值: 错误组
*    返 回 值: 发生错误数量
*********************************************************************************************************
*/
uint8_t Error_GetCount(void)
{
    return sg_err_status.fault_count;
}
