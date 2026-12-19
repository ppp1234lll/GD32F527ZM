/*
*********************************************************************************************************
*    函 数 名: JSON 拼接与格式化模块
*    功能说明: mycJSON.c
*    形    参: V1.1
*    返 回 值: 提供 JSON 缓冲区创建、字段拼接与数据段拼接函数
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2025-10-14   fengniao 首次发布
*        V1.1    2026-11-23   zb/zh    删除 configUSE_DEVIDE_TYPE_DEC 宏相关条件编译分支
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./cjson/mycJSON.h"
#include "string.h"
#include "stdio.h"
#include "appconfig.h"
/*
*********************************************************************************************************
*    函 数 名: my_cjson_create_function
*    功能说明: 创建函数
*    形    参: @mode		: 0-head 1-tail
*    返 回 值: 
*********************************************************************************************************
*/
int8_t my_cjson_create_function(uint8_t *buff, uint8_t mode)
{
	uint16_t size = strlen((char*)buff); 
	
	if(mode == 0) {
#if (configUSE_DEVICE_TYPE == 1)
        buff[0] = '#';
        buff[1] = '#';
		buff[2] = '{';
		buff[3] = '\0';
#else
		buff[0] = '{';
		buff[1] = '\0';
#endif
	} 
    else {
#if (configUSE_DEVICE_TYPE == 1)
		buff[size] = '}';
        buff[size+1] = '#';
        buff[size+2] = '#';
		buff[size+3] = '\0';
#else
		buff[size] = '}';
		buff[size+1] = '\0';
#endif
	}
	
	return 0;
}
/*
*********************************************************************************************************
*    函 数 名: my_cjson_info_create_function
*    功能说明: 
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t my_cjson_info_create_function(uint8_t *buff, uint8_t mode)
{
	
	if(mode == 0) {
		strcat((char*)buff,"\"info\":{");
	} else {
		strcat((char*)buff,"},");
	}
	
	return 0;
}

/*
*********************************************************************************************************
*    函 数 名: my_cjson_data_create_function
*    功能说明: 
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t my_cjson_data_create_function(uint8_t *buff, uint8_t mode)
{
	
	if(mode == 0) {
		strcat((char*)buff,"\"data\":{");
	} else {
		strcat((char*)buff,"}");
	}
	
	return 0;
}

/*
*********************************************************************************************************
*    函 数 名: my_cjson_join_string_function
*    功能说明: 
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t my_cjson_join_string_function(uint8_t *buff,uint8_t *join_t,uint8_t *join_d, uint8_t next)
{
	uint8_t pbuff[128] = {0};
	
	if(next == 1) {
		/* 后面还有参数 */
		sprintf((char*)pbuff,"\"%s\":\"%s\",",join_t,join_d);
	} else {
		/* 后面没有参数 */
		sprintf((char*)pbuff,"\"%s\":\"%s\"",join_t,join_d);
	}
	strcat((char*)buff,(char*)pbuff);
	
	return 0;
}

/*
*********************************************************************************************************
*    函 数 名: 
my_cjson_join_int_function
*    功能说明: 

*    形    参: 

*    返 回 值: 

*********************************************************************************************************
*/
int8_t my_cjson_join_int_function(uint8_t *buff,uint8_t *join_t,int32_t number, uint8_t next)
{
	uint8_t pbuff[128] = {0};
	
	if(next == 1) {
		/* 后面还有参数 */
		sprintf((char*)pbuff,"\"%s\":%d,",join_t,number);
	} else {
		/* 后面没有参数 */
		sprintf((char*)pbuff,"\"%s\":%d",join_t,number);
	}
	strcat((char*)buff,(char*)pbuff);
	
	return 0;
}


