/*
*********************************************************************************************************
*    函 数 名: cpu内部falsh操作模块
*    功能说明: bsp_cpu_flash.h
*    形    参: V1.0
*    返 回 值: 
*********************************************************************************************************
*/

#ifndef _BSP_CPU_FLASH_H_
#define _BSP_CPU_FLASH_H_

#include "./SYSTEM/sys/sys.h"

/*
*********************************************************************************************************
*                                     宏定义
*********************************************************************************************************
*/
/* FMC BANK address */
#define FMC_START_ADDRESS          FLASH_BASE                               /*!< FMC start address */
#define FMC_BANK0_START_ADDRESS    FMC_START_ADDRESS                        /*!< FMC BANK0 start address */
#define FMC_BANK1_START_ADDRESS    ((uint32_t)0x08200000U)                  /*!< FMC BANK1 start address */
#define FMC_BANK1EX_START_ADDRESS  ((uint32_t)0x08400000U)                /*!< FMC BANK1_EX start address */
#define FMC_SIZE                   (*(uint32_t *)0x1FFF7A20U)               /*!< FMC SIZE */
#define FMC_END_ADDRESS            (FLASH_BASE + ((FMC_SIZE>>16) * 1024) - 1)     /*!< FMC end address */
#define FMC_MAX_END_ADDRESS        ((uint32_t)0x08800000U)                  /*!< FMC maximum end address */

/* sector size */
#define SIZE_16KB                  ((uint32_t)0x00004000U)        /*!< size of 16KB*/
#define SIZE_64KB                  ((uint32_t)0x00010000U)        /*!< size of 64KB*/
#define SIZE_128KB                 ((uint32_t)0x00020000U)        /*!< size of 128KB*/
#define SIZE_256KB                 ((uint32_t)0x00040000U)        /*!< size of 256KB*/


/* base address of the FMC sectors */
/* 说明：GD32F527RM 为 4MB 双 Bank Flash，共 48 个扇区（0~47），每个 1MB 区域为
   4×16KB + 1×64KB + 7×128KB。原表只写到 sector 11（1MB），此处补全全部扇区。 */
#define ADDR_FMC_SECTOR_0     ((uint32_t)0x08000000) /*!< base address of sector 0, 16 kbytes */
#define ADDR_FMC_SECTOR_1     ((uint32_t)0x08004000) /*!< base address of sector 1, 16 kbytes */
#define ADDR_FMC_SECTOR_2     ((uint32_t)0x08008000) /*!< base address of sector 2, 16 kbytes */
#define ADDR_FMC_SECTOR_3     ((uint32_t)0x0800C000) /*!< base address of sector 3, 16 kbytes */
#define ADDR_FMC_SECTOR_4     ((uint32_t)0x08010000) /*!< base address of sector 4, 64 kbytes */
#define ADDR_FMC_SECTOR_5     ((uint32_t)0x08020000) /*!< base address of sector 5, 128 kbytes */
#define ADDR_FMC_SECTOR_6     ((uint32_t)0x08040000) /*!< base address of sector 6, 128 kbytes */
#define ADDR_FMC_SECTOR_7     ((uint32_t)0x08060000) /*!< base address of sector 7, 128 kbytes */
#define ADDR_FMC_SECTOR_8     ((uint32_t)0x08080000) /*!< base address of sector 8, 128 kbytes */
#define ADDR_FMC_SECTOR_9     ((uint32_t)0x080A0000) /*!< base address of sector 9, 128 kbytes */
#define ADDR_FMC_SECTOR_10    ((uint32_t)0x080C0000) /*!< base address of sector 10, 128 kbytes */
#define ADDR_FMC_SECTOR_11    ((uint32_t)0x080E0000) /*!< base address of sector 11, 128 kbytes */
#define ADDR_FMC_SECTOR_12    ((uint32_t)0x08100000) /*!< base address of sector 12, 16 kbytes */
#define ADDR_FMC_SECTOR_13    ((uint32_t)0x08104000) /*!< base address of sector 13, 16 kbytes */
#define ADDR_FMC_SECTOR_14    ((uint32_t)0x08108000) /*!< base address of sector 14, 16 kbytes */
#define ADDR_FMC_SECTOR_15    ((uint32_t)0x0810C000) /*!< base address of sector 15, 16 kbytes */
#define ADDR_FMC_SECTOR_16    ((uint32_t)0x08110000) /*!< base address of sector 16, 64 kbytes */
#define ADDR_FMC_SECTOR_17    ((uint32_t)0x08120000) /*!< base address of sector 17, 128 kbytes */
#define ADDR_FMC_SECTOR_18    ((uint32_t)0x08140000) /*!< base address of sector 18, 128 kbytes */
#define ADDR_FMC_SECTOR_19    ((uint32_t)0x08160000) /*!< base address of sector 19, 128 kbytes */
#define ADDR_FMC_SECTOR_20    ((uint32_t)0x08180000) /*!< base address of sector 20, 128 kbytes */
#define ADDR_FMC_SECTOR_21    ((uint32_t)0x081A0000) /*!< base address of sector 21, 128 kbytes */
#define ADDR_FMC_SECTOR_22    ((uint32_t)0x081C0000) /*!< base address of sector 22, 128 kbytes */
#define ADDR_FMC_SECTOR_23    ((uint32_t)0x081E0000) /*!< base address of sector 23, 128 kbytes */
#define ADDR_FMC_SECTOR_24    ((uint32_t)0x08200000) /*!< base address of sector 24, 16 kbytes */
#define ADDR_FMC_SECTOR_25    ((uint32_t)0x08204000) /*!< base address of sector 25, 16 kbytes */
#define ADDR_FMC_SECTOR_26    ((uint32_t)0x08208000) /*!< base address of sector 26, 16 kbytes */
#define ADDR_FMC_SECTOR_27    ((uint32_t)0x0820C000) /*!< base address of sector 27, 16 kbytes */
#define ADDR_FMC_SECTOR_28    ((uint32_t)0x08210000) /*!< base address of sector 28, 64 kbytes */
#define ADDR_FMC_SECTOR_29    ((uint32_t)0x08220000) /*!< base address of sector 29, 128 kbytes */
#define ADDR_FMC_SECTOR_30    ((uint32_t)0x08240000) /*!< base address of sector 30, 128 kbytes */
#define ADDR_FMC_SECTOR_31    ((uint32_t)0x08260000) /*!< base address of sector 31, 128 kbytes */
#define ADDR_FMC_SECTOR_32    ((uint32_t)0x08280000) /*!< base address of sector 32, 128 kbytes */
#define ADDR_FMC_SECTOR_33    ((uint32_t)0x082A0000) /*!< base address of sector 33, 128 kbytes */
#define ADDR_FMC_SECTOR_34    ((uint32_t)0x082C0000) /*!< base address of sector 34, 128 kbytes */
#define ADDR_FMC_SECTOR_35    ((uint32_t)0x082E0000) /*!< base address of sector 35, 128 kbytes */
#define ADDR_FMC_SECTOR_36    ((uint32_t)0x08300000) /*!< base address of sector 36, 16 kbytes */
#define ADDR_FMC_SECTOR_37    ((uint32_t)0x08304000) /*!< base address of sector 37, 16 kbytes */
#define ADDR_FMC_SECTOR_38    ((uint32_t)0x08308000) /*!< base address of sector 38, 16 kbytes */
#define ADDR_FMC_SECTOR_39    ((uint32_t)0x0830C000) /*!< base address of sector 39, 16 kbytes */
#define ADDR_FMC_SECTOR_40    ((uint32_t)0x08310000) /*!< base address of sector 40, 64 kbytes */
#define ADDR_FMC_SECTOR_41    ((uint32_t)0x08320000) /*!< base address of sector 41, 128 kbytes */
#define ADDR_FMC_SECTOR_42    ((uint32_t)0x08340000) /*!< base address of sector 42, 128 kbytes */
#define ADDR_FMC_SECTOR_43    ((uint32_t)0x08360000) /*!< base address of sector 43, 128 kbytes */
#define ADDR_FMC_SECTOR_44    ((uint32_t)0x08380000) /*!< base address of sector 44, 128 kbytes */
#define ADDR_FMC_SECTOR_45    ((uint32_t)0x083A0000) /*!< base address of sector 45, 128 kbytes */
#define ADDR_FMC_SECTOR_46    ((uint32_t)0x083C0000) /*!< base address of sector 46, 128 kbytes */
#define ADDR_FMC_SECTOR_47    ((uint32_t)0x083E0000) /*!< base address of sector 47, 128 kbytes */

/* Flash 写入返回值（告警原因：bsp_cpu_flash.c 用这些宏做函数返回值判断，原头文件未定义） */
#define FLASH_IS_EQU           0   /* Flash内容和待写入的数据相等，不需要擦除和写操作 */
#define FLASH_REQ_WRITE        1    /* Flash不需要擦除，直接写 */
#define FLASH_REQ_ERASE        2    /* Flash需要先擦除,再写 */
#define FLASH_PARAM_ERR        3    /* 函数参数错误 */

/* FMC sector information */
typedef struct {
    uint32_t sector_name;                                         /*!< the name of the sector */
    uint32_t sector_num;                                          /*!< the number of the sector */
    uint32_t sector_size;                                         /*!< the size of the sector */
    uint32_t sector_start_addr;                                   /*!< the start address of the sector */
    uint32_t sector_end_addr;                                     /*!< the end address of the sector */
} fmc_sector_info_struct;

/* FMC error message */
#define FMC_WRONG_SECTOR_NAME      ((uint32_t)0xFFFFFFFFU)        /*!< wrong sector name*/
#define FMC_WRONG_SECTOR_NUM       ((uint32_t)0xFFFFFFFFU)        /*!< wrong sector number*/
#define FMC_INVALID_SIZE           ((uint32_t)0xFFFFFFFFU)        /*!< invalid sector size*/
#define FMC_INVALID_ADDR           ((uint32_t)0xFFFFFFFFU)        /*!< invalid sector address*/

/*
*********************************************************************************************************
*                                     提供给其他C文件调用的函数
*********************************************************************************************************
*/
uint8_t bsp_ReadCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpDst, uint32_t _ulSize);
uint8_t bsp_WriteCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpSrc, uint32_t _ulSize);
uint8_t bsp_CmpCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpBuf, uint32_t _ulSize);
uint8_t bsp_WriteCpuFlash_Save(uint32_t _ulReadAddr, uint32_t _ulWriteAddr, uint8_t *_ucpBuf, uint32_t _ulSize);
void bsp_EraseCpuFlash(uint32_t _ulFlashAddr);
void bsp_WriteCpuFlash_Erase(uint32_t WriteAddr,uint32_t *pBuffer,uint32_t NumToWrite);

__NO_RETURN void flash_test(void);
#endif

/**************************************** END OF FILE **************************************************/

