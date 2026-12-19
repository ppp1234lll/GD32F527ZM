/*
*********************************************************************************************************
*    函 数 名: cpu内部flash操作模块(for GD32F527)
*    功能说明: bsp_cpu_flash.c
*    形    参: V1.0
*    返 回 值: 提供读写CPU内部Flash的函数
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-06-10   zb/zh    正式发布
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "bsp_cpu_flash.h"
#include "bsp.h"

/*
*********************************************************************************************************
*    函 数 名: bsp_GetSectorInfo
*    功能说明: 根据地址获取扇区信息(编号/大小/起止地址)，参考GD32F527官方例程 fmc_sector_info_get()
*    形    参: addr : Flash地址
*    返 回 值: fmc_sector_info_struct 扇区信息，非法地址返回 FMC_WRONG_SECTOR_xxx
*********************************************************************************************************
*/
static fmc_sector_info_struct bsp_GetSectorInfo(uint32_t addr)
{
    fmc_sector_info_struct sector_info;
    uint32_t temp = 0x00000000U;

    if ((FMC_START_ADDRESS <= addr) && (FMC_END_ADDRESS >= addr))
    {
        if (FMC_BANK1_START_ADDRESS > addr)
        {
            /* bank0 area */
            temp = (addr - FMC_BANK0_START_ADDRESS) / SIZE_16KB;
            if (4U > temp)
            {
                sector_info.sector_name = (uint32_t)temp;
                sector_info.sector_num = CTL_SN(temp);
                sector_info.sector_size = SIZE_16KB;
                sector_info.sector_start_addr = FMC_BANK0_START_ADDRESS + (SIZE_16KB * temp);
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_16KB - 1;
            }
            else if (8U > temp)
            {
                sector_info.sector_name = 4;
                sector_info.sector_num = CTL_SN(4);
                sector_info.sector_size = SIZE_64KB;
                sector_info.sector_start_addr = FMC_BANK0_START_ADDRESS + SIZE_64KB;
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_64KB - 1;
            }
            else
            {
                temp = (addr - FMC_BANK0_START_ADDRESS) / SIZE_128KB;
                sector_info.sector_name = (uint32_t)(temp + 4);
                sector_info.sector_num = CTL_SN(temp + 4);
                sector_info.sector_size = SIZE_128KB;
                sector_info.sector_start_addr = FMC_BANK0_START_ADDRESS + (SIZE_128KB * temp);
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_128KB - 1;
            }
        }
        else if (FMC_BANK1EX_START_ADDRESS > addr)
        {
            /* bank1 area */
            temp = (addr - FMC_BANK1_START_ADDRESS) / SIZE_16KB;
            if (4U > temp)
            {
                sector_info.sector_name = (uint32_t)(temp + 20);
                sector_info.sector_num = CTL_SN(temp + 20);
                sector_info.sector_size = SIZE_16KB;
                sector_info.sector_start_addr = FMC_BANK1_START_ADDRESS + (SIZE_16KB * temp);
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_16KB - 1;
            }
            else if (8U > temp)
            {
                sector_info.sector_name = 24;
                sector_info.sector_num = CTL_SN(24);
                sector_info.sector_size = SIZE_64KB;
                sector_info.sector_start_addr = FMC_BANK1_START_ADDRESS + SIZE_64KB;
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_64KB - 1;
            }
            else
            {
                temp = (addr - FMC_BANK1_START_ADDRESS) / SIZE_128KB;
                sector_info.sector_name = (uint32_t)(temp + 24);
                if (32 > (temp + 24))
                {
                    sector_info.sector_num = CTL_SN(temp + 24);
                }
                else
                {
                    sector_info.sector_num = SN_5 | CTL_SN(temp + 24);
                }
                sector_info.sector_size = SIZE_128KB;
                sector_info.sector_start_addr = FMC_BANK1_START_ADDRESS + (SIZE_128KB * temp);
                sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_128KB - 1;
            }
        }
        else
        {
            /* bank1_ex area */
            temp = (addr - FMC_BANK1EX_START_ADDRESS) / SIZE_256KB;
            sector_info.sector_name = (uint32_t)(temp + 40);
            sector_info.sector_num = SN_5 | CTL_SN(temp + 40);
            sector_info.sector_size = SIZE_256KB;
            sector_info.sector_start_addr = FMC_BANK1EX_START_ADDRESS + (SIZE_256KB * temp);
            sector_info.sector_end_addr = sector_info.sector_start_addr + SIZE_256KB - 1;
        }
    }
    else
    {
        /* invalid address */
        sector_info.sector_name = FMC_WRONG_SECTOR_NAME;
        sector_info.sector_num = FMC_WRONG_SECTOR_NUM;
        sector_info.sector_size = FMC_INVALID_SIZE;
        sector_info.sector_start_addr = FMC_INVALID_ADDR;
        sector_info.sector_end_addr = FMC_INVALID_ADDR;
    }

    return sector_info;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SectorNameToNumber
*    功能说明: 根据扇区名称获取擦除用的扇区编号，参考GD32F527官方例程 sector_name_to_number()
*    形    参: sector_name: 扇区名称
*    返 回 值: 扇区编号(FMC_WRONG_SECTOR_NUM表示扇区名称无效)
*********************************************************************************************************
*/
static uint32_t bsp_SectorNameToNumber(uint32_t sector_name)
{
    if (53 >= sector_name)
    {
        if (32 > sector_name)
        {
            return CTL_SN(sector_name);
        }
        else
        {
            return SN_5 | CTL_SN(sector_name);
        }
    }

    return FMC_WRONG_SECTOR_NUM;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_GetSector
*    功能说明: 根据地址计算扇区编号(供原有代码调用)
*    形    参: Address: a given address
*    返 回 值: 扇区编号(FMC_WRONG_SECTOR_NUM表示地址非法)
*********************************************************************************************************
*/
static uint32_t bsp_GetSector(uint32_t Address)
{
    return bsp_GetSectorInfo(Address).sector_num;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_ReadCpuFlash
*    功能说明: 读取CPU Flash的内容
*    形    参: _ucpDst : 目标缓冲区
*    返 回 值: 起始地址
*             _ulSize : 数据大小（单位是字节）
*    返 回 值: 0=成功，1=失败
*********************************************************************************************************
*/
uint8_t bsp_ReadCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpDst, uint32_t _ulSize)
{
    uint32_t i;

    if ((_ulFlashAddr < FMC_START_ADDRESS) || (_ulFlashAddr > FMC_END_ADDRESS) || (_ulSize > (FMC_END_ADDRESS - _ulFlashAddr + 1U)))
    {
        return 1;
    }

    /* 长度为0时不继续操作,否则起始地址为奇地址会出错 */
    if (_ulSize == 0)
    {
        return 1;
    }

    for (i = 0; i < _ulSize; i++)
    {
        *_ucpDst++ = *(uint8_t *)_ulFlashAddr++;
    }

    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_CmpCpuFlash
*    功能说明: 比较Flash指定地址的数据.
*    形    参: _ulFlashAddr : Flash地址
*    返 回 值: 数据缓冲区
*             _ulSize : 数据大小（单位是字节）
*    返 回 值:
*            FLASH_IS_EQU        0   Flash内容和待写入的数据相等，不需要擦除和写操作
*            FLASH_REQ_WRITE        1    Flash不需要擦除，直接写
*            FLASH_REQ_ERASE        2    Flash需要先擦除,再写
*            FLASH_PARAM_ERR        3    函数参数错误
*********************************************************************************************************
*/
uint8_t bsp_CmpCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpBuf, uint32_t _ulSize)
{
    uint32_t i;
    uint8_t ucIsEqu;    /* 相等标志 */
    uint8_t ucByte;

    /* 如果偏移地址超过芯片容量，则不改写输出缓冲区 */
    if ((_ulFlashAddr < FMC_START_ADDRESS) || (_ulFlashAddr > FMC_END_ADDRESS) || (_ulSize > (FMC_END_ADDRESS - _ulFlashAddr + 1U)))
    {
        return FLASH_PARAM_ERR;        /*　函数参数错误　*/
    }

    /* 长度为0时返回正确 */
    if (_ulSize == 0)
    {
        return FLASH_IS_EQU;        /* Flash内容和待写入的数据相等 */
    }

    ucIsEqu = 1;            /* 先假设所有字节和待写入的数据相等，如果遇到任何一个不相等，则设置为 0 */
    for (i = 0; i < _ulSize; i++)
    {
        ucByte = *(uint8_t *)_ulFlashAddr;

        if (ucByte != *_ucpBuf)
        {
            if (ucByte != 0xFF)
            {
                return FLASH_REQ_ERASE;        /* 需要擦除后再写 */
            }
            else
            {
                ucIsEqu = 0;    /* 不相等，需要写 */
            }
        }

        _ulFlashAddr++;
        _ucpBuf++;
    }

    if (ucIsEqu == 1)
    {
        return FLASH_IS_EQU;    /* Flash内容和待写入的数据相等，不需要擦除和写操作 */
    }
    else
    {
        return FLASH_REQ_WRITE;    /* Flash不需要擦除，直接写 */
    }
}

/*
*********************************************************************************************************
*    函 数 名: bsp_EraseCpuFlash
*    功能说明: 擦除CPU FLASH一个扇区（扇区大小由地址决定）
*    形    参: _ulFlashAddr : Flash地址
*    返 回 值: 0 成功， 1 失败
*********************************************************************************************************
*/
void bsp_EraseCpuFlash(uint32_t _ulFlashAddr)
{
    uint32_t FirstSector;

    /* 获取此地址所在的扇区 */
    FirstSector = bsp_GetSector(_ulFlashAddr);
    if (FMC_WRONG_SECTOR_NUM == FirstSector)
    {
        Error_Handler(__FILE__, __LINE__);
    }

    /* 解锁 */
    fmc_unlock();

    /* clear pending flags */
    fmc_flag_clear(FMC_FLAG_END | FMC_FLAG_OPERR | FMC_FLAG_WPERR | FMC_FLAG_PGMERR | FMC_FLAG_PGSERR | FMC_FLAG_PGAERR);

    /* 扇区擦除 */
    /* wait the erase operation complete*/
    if(FMC_READY != fmc_sector_erase(FirstSector)) {
        Error_Handler(__FILE__, __LINE__);
    }

    /* 擦除完毕后，上锁 */
    fmc_lock();

}

/*
*********************************************************************************************************
*    函 数 名: bsp_WriteCpuFlash
*    功能说明: 写数据到CPU 内部Flash。 必须按32字节整数倍写。不支持跨扇区。扇区大小128KB. \
*              写之前需要擦除扇区. 长度不是32字节整数倍时，最后几个字节末尾补0写入.
*    形    参: _ulFlashAddr : Flash地址
*             _ucpSrc : 数据缓冲区
*             _ulSize : 数据大小（单位是字节, 必须是32字节整数倍）
*    返 回 值: 0-成功，1-数据长度或地址溢出，2-写Flash出错(估计Flash寿命到)
*********************************************************************************************************
*/
uint8_t bsp_WriteCpuFlash(uint32_t _ulFlashAddr, uint8_t *_ucpSrc, uint32_t _ulSize)
{
    uint32_t i;
    uint8_t ucRet;
    uint32_t StartSector, EndSector;

    /* 如果偏移地址超过芯片容量，则不改写输出缓冲区 */
    if ((_ulFlashAddr < FMC_START_ADDRESS) || (_ulFlashAddr > FMC_END_ADDRESS) || (_ulSize > (FMC_END_ADDRESS - _ulFlashAddr + 1U)))
    {
        return 1;
    }

    /* 长度为0时不继续操作  */
    if (_ulSize == 0)
    {
        return 0;
    }

    ucRet = bsp_CmpCpuFlash(_ulFlashAddr, _ucpSrc, _ulSize);

    if (ucRet == FLASH_IS_EQU)
    {
        return 0;
    }

    /* get the name of the start and end sectors，参考官方例程按连续扇区名处理 */
    StartSector = bsp_GetSectorInfo(_ulFlashAddr).sector_name;
    EndSector = bsp_GetSectorInfo(_ulFlashAddr + _ulSize - 1).sector_name;
    if ((FMC_WRONG_SECTOR_NAME == StartSector) || (FMC_WRONG_SECTOR_NAME == EndSector))
    {
        return 1;
    }

    __set_PRIMASK(1);          /* 关中断 */

    /* FLASH 解锁 */
    fmc_unlock();

    /* clear pending flags */
    fmc_flag_clear(FMC_FLAG_END | FMC_FLAG_OPERR | FMC_FLAG_WPERR | FMC_FLAG_PGMERR | FMC_FLAG_PGSERR | FMC_FLAG_PGAERR);

    /* 擦除本次写入覆盖到的所有扇区 */
    for(i = StartSector; i <= EndSector; i++)
    {
        if(FMC_READY != fmc_sector_erase(bsp_SectorNameToNumber(i)))
        {
            Error_Handler(__FILE__, __LINE__);
        }
    }

    for (i = 0; i < _ulSize / 4; i++)    
    {
        uint32_t FlashWord;
        
        memcpy((char *)&FlashWord, _ucpSrc, 4);
        _ucpSrc += 4;
        
        if(FMC_READY == fmc_word_program(_ulFlashAddr, FlashWord))
        {
            _ulFlashAddr = _ulFlashAddr + 4; /* 递增，操作下一个32bit */                
        }        
        else
        {
            goto err;
        }
    }
    
    /* 长度不是4字节整数倍 */
    if (_ulSize % 4)
    {
        uint32_t FlashWord = 0xFFFFFFFF; // 未写入的部分保持擦除状态(全1)
        
        memcpy((char *)&FlashWord, _ucpSrc, _ulSize % 4);
        if(FMC_READY == fmc_word_program(_ulFlashAddr, FlashWord))
        {
            /* _ulFlashAddr = _ulFlashAddr + 4; */
        }        
        else
        {
            goto err;
        }
    }
    
      /* Flash 加锁，禁止写Flash控制寄存器 */
    fmc_lock();

      __set_PRIMASK(0);          /* 开中断 */

    return 0;
    
err:
      /* Flash 加锁，禁止写Flash控制寄存器 */
    fmc_lock();

      __set_PRIMASK(0);          /* 开中断 */

    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_WriteCpuFlash_Erase
*    功能说明: 从指定地址开始写入指定长度的数据, 写之前检测并擦除非0xFF的扇区
*              注意: 擦除时不保存扇区原有数据, 整个扇区数据将丢失
*    形    参: WriteAddr: 起始地址(必须为4的倍数)
*              pBuffer: 数据指针(32位字数组)
*              NumToWrite: 字(32位)数
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_WriteCpuFlash_Erase(uint32_t WriteAddr, uint32_t *pBuffer, uint32_t NumToWrite)
{
    uint32_t addrx = 0;
    uint32_t endaddr = 0;
    uint32_t SectorNum;
    fmc_state_enum status = FMC_READY;

    if ((WriteAddr < FMC_START_ADDRESS) || (WriteAddr > FMC_END_ADDRESS) || (WriteAddr % 4) ||
        (NumToWrite > ((FMC_END_ADDRESS - WriteAddr + 1U) / 4))) return;  // 非法地址

    fmc_unlock();
    fmc_flag_clear(FMC_FLAG_END | FMC_FLAG_OPERR | FMC_FLAG_WPERR | FMC_FLAG_PGMERR | FMC_FLAG_PGSERR | FMC_FLAG_PGAERR);

    addrx = WriteAddr;
    endaddr = WriteAddr + NumToWrite * 4;

    while (addrx < endaddr)  // 对非FFFFFFFF的地方,先擦除
    {
        if (*(volatile uint32_t *)addrx != 0xFFFFFFFF)
        {
            SectorNum = bsp_GetSector(addrx);
            if (FMC_WRONG_SECTOR_NUM == SectorNum)
            {
                fmc_lock();
                return;
            }

            status = fmc_sector_erase(SectorNum);
            if (status != FMC_READY)
            {
                fmc_lock();
                return;
            }
            fmc_flag_clear(FMC_FLAG_END);
        }

        addrx += 4;
    }

    while (WriteAddr < endaddr)  // 写数据
    {
        if (FMC_READY != fmc_word_program(WriteAddr, *pBuffer))
        {
            fmc_lock();
            return;
        }
        WriteAddr += 4;
        pBuffer++;
    }

    fmc_lock();
} 

/*
*********************************************************************************************************
*    函 数 名: bsp_WriteCpuFlash_Save
*    功能说明: 写数据到CPU 内部Flash。 保存ReadAddr地址的2K字节数据
*    形    参: ReadAddr : 读取地址
*    返 回 值: 写入地址
*             pBuffer : 数据缓冲区
*             NumToWrite : 数据大小（单位是字节, 必须是32字节整数倍）
*    返 回 值: 0-成功，1-数据长度或地址溢出，2-写Flash出错(估计Flash寿命到)
*********************************************************************************************************
*/
#define FLASH_SAVE_SIZE    2048
static uint8_t FLASH_SAVE_BUF[FLASH_SAVE_SIZE];//最多是2K字节
uint8_t bsp_WriteCpuFlash_Save(uint32_t _ulReadAddr,uint32_t _ulWriteAddr,uint8_t *_ucpBuf,uint32_t _ulSize)    
{
    uint32_t secoff;       //扇区内偏移地址(32位字计算)
    uint8_t ret = 0; 
    secoff = _ulWriteAddr - _ulReadAddr;        //扇区内偏移地址

    bsp_ReadCpuFlash(_ulReadAddr,FLASH_SAVE_BUF,FLASH_SAVE_SIZE); //读出2K扇区的内容
    for(uint16_t i=0;i<_ulSize;i++)//复制
    {
        FLASH_SAVE_BUF[i+secoff]=_ucpBuf[i];      
    }
    ret = bsp_WriteCpuFlash(_ulReadAddr, FLASH_SAVE_BUF,FLASH_SAVE_SIZE);
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: flash_test
*    功能说明: flash测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
__NO_RETURN void flash_test(void)
{
    typedef struct
    {
        uint8_t   ParamVer;            
        uint8_t   Reserved;             /* 显式填充，避免结构体对齐空洞 */
        uint16_t  ucBackLight;
        uint32_t  Baud485;
        float     ucRadioMode;        
    }
    PARAM_T;

    uint8_t  ucTest, *ptr8;
    uint16_t uiTest, *ptr16;
    uint32_t ulTest, *ptr32;
    PARAM_T tPara;
    
    /* 初始化数据 */
    tPara.Baud485 = 0x5555AAAA;
    tPara.ParamVer = 0x99;
    tPara.ucBackLight = 0x7788;
    tPara.ucRadioMode = 99.99f;

    /* 测试的FLASH地址 - PAGE SIZE = 2K字节 */
    uint32_t TEST_ADDR = ADDR_FMC_SECTOR_2;
    bsp_EraseCpuFlash(TEST_ADDR);
    printf("flash_test start\n");

    ucTest = 0xAA;
    uiTest = 0x55AA;
    ulTest = 0x11223344;
    
    /* 扇区写入数据 */
    bsp_WriteCpuFlash_Save(ADDR_FMC_SECTOR_2,(uint32_t)TEST_ADDR + 32*0,  (uint8_t *)&ucTest, sizeof(ucTest));
    bsp_WriteCpuFlash_Save(ADDR_FMC_SECTOR_2,(uint32_t)TEST_ADDR + 32*1,  (uint8_t *)&uiTest, sizeof(uiTest));
    bsp_WriteCpuFlash_Save(ADDR_FMC_SECTOR_2,(uint32_t)TEST_ADDR + 32*2,  (uint8_t *)&ulTest, sizeof(ulTest));                
    
    /* 读出数据并打印 */
    ptr8  = (uint8_t  *)(TEST_ADDR + 32*0);
    ptr16 = (uint16_t *)(TEST_ADDR + 32*1);
    ptr32 = (uint32_t *)(TEST_ADDR + 32*2);

    printf("写入数据：ucTest = %x, uiTest = %x, ulTest = %x\r\n", ucTest, uiTest, ulTest);
    printf("读取数据：ptr8 = %x, ptr16 = %x, ptr32 = %x\r\n", *ptr8, *ptr16, *ptr32);
    
    printf("flash_test done\n");
    while(1)
    {
        delay_ms(1000);
    }
}

/******************************************  (END OF FILE) **********************************************/
