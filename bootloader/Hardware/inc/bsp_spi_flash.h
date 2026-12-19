/*
*********************************************************************************************************
*    函 数 名: SPI接口串行FLASH 读写模块
*    功能说明: bsp_spi_flash.h
*    形    参: V1.0
*    返 回 值: 头文件
*********************************************************************************************************
*/

#ifndef _BSP_SPI_FLASH_H
#define _BSP_SPI_FLASH_H

#include "./SYSTEM/sys/sys.h"

#define SF_MAX_PAGE_SIZE    (4 * 1024)

/* 定义串行Flash ID */
enum
{
    SST25VF016B_ID  = 0xBF2541,
    MX25L1606E_ID   = 0xC22015,
    W25Q32_ID       = 0xEF4016,
    W25Q64BV_ID     = 0xEF4017, /* BV, JV, FV */
    W25Q128_ID      = 0xEF4018,
    BY25Q64_ID      = 0X6816,          /* BY25Q64  芯片ID */
    BY25Q128_ID     = 0X6817,          /* BY25Q128 芯片ID */
    NM25Q64_ID      = 0X5216,          /* NM25Q64  芯片ID */
    NM25Q128_ID     = 0X5217          /* NM25Q128 芯片ID */
};

typedef struct
{
    uint32_t ChipID;            /* 芯片ID */
    char ChipName[16];          /* 芯片型号字符串，主要用于显示 */
    uint32_t TotalSize;         /* 总容量 */
    uint16_t SectorSize;        /* 扇区大小 */
    uint16_t Reserved;          /* 显式填充，避免结构体尾部对齐空洞 */
}SFLASH_T;

void bsp_InitSFlash(void);
uint32_t sf_ReadID(void);
void sf_EraseChip(void);
void sf_EraseSector(uint32_t _uiSectorAddr);
void sf_PageWrite(uint8_t * _pBuf, uint32_t _uiWriteAddr, uint16_t _usSize);
uint8_t sf_WriteBuffer(uint8_t* _pBuf, uint32_t _uiWriteAddr, uint32_t _usWriteSize);
void sf_ReadBuffer(uint8_t * _pBuf, uint32_t _uiReadAddr, uint32_t _uiSize);
void sf_ReadInfo(void);
void sf_SetCS(uint8_t _Level);

extern SFLASH_T g_tSF;

#endif

/***************************** 安富莱电子 www.armfly.com (END OF FILE) *********************************/
