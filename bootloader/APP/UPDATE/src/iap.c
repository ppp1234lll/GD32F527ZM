/*
*********************************************************************************************************
*    函 数 名: IAP应用跳转模块
*    功能说明: iap.c
*    形    参: V1.1
*    返 回 值: 提供APP固件写入与跳转运行接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-06-10   zb/zh    正式发布
*        V1.1    2026-11-21   zb/zh    跳转前先取复位向量并设VTOR，MSR MSP与BX连续执行，修跳飞HardFault
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"

static uint32_t iapbuf[128]={0};

/*
*********************************************************************************************************
*    函 数 名: iap_write_appbin
*    功能说明: 将BIN数据写入FLASH
*    形    参: appxaddr : 应用程序的起始地址
*    返 回 值: 应用程序CODE
*                 appsize : 应用程序大小(字节)
*    返 回 值: 无
*********************************************************************************************************
*/
void iap_write_appbin(uint32_t appxaddr,uint8_t *appbuf,uint32_t appsize)
{
    uint16_t t;
    uint16_t i=0;
    uint32_t temp;
    uint32_t buff[4];
    uint32_t fwaddr=appxaddr;//当前写入的地址
    uint8_t *dfu=appbuf;
    for(t=0;t<appsize;t+=4)
    {        
        buff[0] = dfu[0];
        buff[1] = dfu[1];
        buff[2] = dfu[2];
        buff[3] = dfu[3];
        
        temp = buff[0]|(buff[1]<<8)|(buff[2]<<16)|(buff[3]<<24);
        
        dfu+=4;//偏移2个字节
        iapbuf[i++]=temp;        
        if(i==128)
        {
            i=0;
            bsp_WriteCpuFlash_Erase(fwaddr,iapbuf,128);    
            fwaddr+=512;//偏移2048  16=2*8.所以要乘以2.
        }
    }
    if(i)
        bsp_WriteCpuFlash_Erase(fwaddr,iapbuf,i);//将最后的一些内容字节写进去.  
}

/*
*********************************************************************************************************
*    函 数 名: iap_load_app
*    功能说明: 跳转执行APP程序
*    形    参: appxaddr : 用户代码起始地址
*    返 回 值: 无
*********************************************************************************************************
*/
void iap_load_app(uint32_t appxaddr)
{
    uint32_t stack = *(volatile uint32_t*)appxaddr;
    uint32_t app_entry;

    printf("栈顶地址 = 0x%08X\r\n", stack);

    if((stack & 0x2FF00000U) == 0x20000000U)    //检查栈顶地址是否合法.
    {
        /* 关键：必须在修改 MSP 之前把 App 复位向量取出到寄存器。
           原代码先 sys_msr_msp() 再用 [sp,#4] 读跳转地址，改 MSP 后读的是 App 栈区的垃圾值，
           BLX 会跳飞导致 HardFault，表现为 main 不运行。 */
        app_entry = *(volatile uint32_t*)(appxaddr + 4);   //用户代码区第二个字为程序开始地址(复位地址)

        SCB->VTOR = appxaddr;      //向量表切到 App，跳转后中断不再走 bootloader
        FeedFwdgt();               //跳转前喂狗，给APP启动留足时间余量

        /* MSR MSP 与 BX 必须紧接着执行，中间不能再访问栈，否则会读到 App 栈区数据 */
        __ASM volatile(
            "MSR MSP, %0\n\t"
            "BX  %1\n\t"
            :
            : "r"(stack), "r"(app_entry)
            : "memory");
    }
}         
/****************************************** END OF FILE **********************************************/
