/**
 ****************************************************************************************************
 * @file        sys.c
 * @author      正点原子团队(ALIENTEK)
 * @version     V1.0
 * @date        2022-4-20
 * @brief       系统初始化代码(包括时钟配置/中断管理/GPIO设置等)
 * @license     Copyright (c) 2020-2032, 广州市星翼电子科技有限公司
 ****************************************************************************************************
 * @attention
 * 实验平台:正点原子 阿波罗 F429开发板
 * 在线视频:www.yuanzige.com
 * 技术论坛:www.openedv.com
 * 公司网址:www.alientek.com
 * 购买地址:openedv.taobao.com
 * 修改说明
 * V1.0 20220420
 * 第一次发布
 ****************************************************************************************************
 */

#include "./SYSTEM/sys/sys.h"
#include "bsp.h"

/**
 * @brief       设置中断向量表偏移地址
 * @param       baseaddr: 基址
 * @param       offset: 偏移量
 * @retval      无
 */
void sys_nvic_set_vector_table(uint32_t baseaddr, uint32_t offset)
{
    /* 设置NVIC的向量表偏移寄存器,VTOR低9位保留,即[8:0]保留 */
    SCB->VTOR = baseaddr | (offset & (uint32_t)0xFFFFFE00);
}

/**
 * @brief       执行: WFI指令(执行完该指令进入低功耗状态, 等待中断唤醒)
 * @param       无
 * @retval      无
 */
void sys_wfi_set(void)
{
    __ASM volatile("wfi");
}

/**
 * @brief       关闭所有中断(但是不包括fault和NMI中断)
 * @param       无
 * @retval      无
 */
void sys_intx_disable(void)
{
    __ASM volatile("cpsid i");
}

/**
 * @brief       开启所有中断
 * @param       无
 * @retval      无
 */
void sys_intx_enable(void)
{
    __ASM volatile("cpsie i");
}

/**
 * @brief       设置栈顶地址
 * @note        左侧若出现红X, 属于MDK误报, 实际是没问题的
 * @param       addr: 栈顶地址
 * @retval      无
 */
void sys_msr_msp(uint32_t addr)
{
    __set_MSP(addr);    /* 设置栈顶地址 */
}

/**
 * @brief       进入待机模式
 * @param       无
 * @retval      无
 */
void sys_standby(void)
{
    rcu_periph_clock_enable(RCU_PMU);   /* 使能电源时钟 */
    PMU_CTL |= PMU_CTL_STBMOD;         // 选择Standby模式
}

/**
 * @brief       系统软复位
 * @param       无
 * @retval      无
 */
__NO_RETURN void sys_soft_reset(void)
{
    NVIC_SystemReset();
}


/*
*********************************************************************************************************
*    函 数 名: Error_Handler
*    功能说明: file : 源代码文件名称。关键字 __FILE__ 表示源代码文件名。
*    形    参: 无
*    返 回 值: 
*********************************************************************************************************
*/
void Error_Handler(char *file, uint32_t line)
{
    /* 
        用户可以添加自己的代码报告源代码文件名和代码行号，比如将错误文件和行号打印到串口
    */
    
    printf("Wrong parameters value: file %s on line %d\r\n", file, line);
    
    /* 这是一个死循环，断言失败时程序会在此处死机，以便于用户查错 */
    if (line == 0)
    {
        return;
    }
    
    while(1)
    {
    }
}





