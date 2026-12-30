/*---------------------------------------------------------*\
| DDR4DirectAccessor.cpp                                    |
|                                                           |
|   DDR4 SPD accessor implementation using direct i2c       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include "DDR4DirectAccessor.h"
#include "LogManager.h"
#include "SPDMutex.h"

using namespace std::chrono_literals;

DDR4DirectAccessor::DDR4DirectAccessor(i2c_smbus_interface *bus, uint8_t spd_addr)
  : DDR4Accessor(bus, spd_addr)
{
}

DDR4DirectAccessor::~DDR4DirectAccessor()
{
}

bool DDR4DirectAccessor::isAvailable(i2c_smbus_interface *bus, uint8_t spd_addr)
{
    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        return false;
    }

    /*-----------------------------------------------------*\
    | Select low page                                       |
    \*-----------------------------------------------------*/
    bus->i2c_smbus_write_byte(0x36, 0x00);

    std::this_thread::sleep_for(SPD_IO_DELAY);

    /*-----------------------------------------------------*\
    | Read value at address 0 in SPD device                 |
    \*-----------------------------------------------------*/
    s32 value = bus->i2c_smbus_read_byte_data(spd_addr, 0x00);

    /*-----------------------------------------------------*\
    | DDR4 is available if value is 0x23                    |
    \*-----------------------------------------------------*/
    return(value == 0x23);
}

SPDAccessor *DDR4DirectAccessor::copy()
{
    return new DDR4DirectAccessor(bus, address);
}

uint8_t DDR4DirectAccessor::at(uint16_t addr)
{
    /*-----------------------------------------------------*\
    | Ensure address is valid                               |
    \*-----------------------------------------------------*/
    if(addr >= SPD_DDR4_EEPROM_LENGTH)
    {
        return 0xFF;
    }

    /*-----------------------------------------------------*\
    | After one refused wait every later byte fails at once |
    | so a busy mutex costs one timeout, not one per byte   |
    \*-----------------------------------------------------*/
    if(smbus_busy)
    {
        return 0xFF;
    }

    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        smbus_busy = true;
        return 0xFF;
    }

    /*-----------------------------------------------------*\
    | Switch to the page containing address                 |
    \*-----------------------------------------------------*/
    uint8_t page = (uint8_t)(addr >> SPD_DDR4_EEPROM_PAGE_SHIFT);
    if(!set_page(page))
    {
        restore_page0();
        return 0xFF;
    }

    /*-----------------------------------------------------*\
    | Calculate offset                                      |
    \*-----------------------------------------------------*/
    uint8_t offset = (uint8_t)(addr & SPD_DDR4_EEPROM_PAGE_MASK);

    /*-----------------------------------------------------*\
    | Read value at address                                 |
    \*-----------------------------------------------------*/
    s32 value = bus->i2c_smbus_read_byte_data(address, offset);

    std::this_thread::sleep_for(SPD_IO_DELAY);

    /*-----------------------------------------------------*\
    | Always restore page 0 before releasing the SMBus lock |
    \*-----------------------------------------------------*/
    if(page != 0 || current_page != 0)
    {
        restore_page0();
    }

    /*-----------------------------------------------------*\
    | Return value                                          |
    \*-----------------------------------------------------*/
    return(value < 0 ? 0xFF : (uint8_t)value);
}

bool DDR4DirectAccessor::set_page(uint8_t page)
{
    /*-----------------------------------------------------*\
    | Always issue SPA0/SPA1 since another owner may switch |
    \*-----------------------------------------------------*/
    for(int attempt = 0; attempt < SPD_DDR4_PAGE_MAX_ATTEMPTS; attempt++)
    {
        s32 res = bus->i2c_smbus_write_byte_data(0x36 + page, 0x00, 0xFF);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(res >= 0)
        {
            current_page = page;
            return true;
        }

        /*-------------------------------------------------*\
        | Some modules switch without acknowledging the     |
        | write. A failed page read may be page 1 or a bus  |
        | error, so the byte is still read                  |
        \*-------------------------------------------------*/
        current_page = 0xFF;
        if(!acks_page0())
        {
            return true;
        }

        if(page == 0)
        {
            current_page = 0;
            return true;
        }

        /*-------------------------------------------------*\
        | SPA0 is shared by the whole bus, so page 1 is     |
        | refused only if this module's byte 0 agrees       |
        \*-------------------------------------------------*/
        s32 value = bus->i2c_smbus_read_byte_data(address, 0x00);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(value != SPD_DDR4_PAGE0_MAGIC)
        {
            return true;
        }
    }

    return false;
}

bool DDR4DirectAccessor::acks_page0()
{
    s32 res = bus->i2c_smbus_read_byte(0x36);
    std::this_thread::sleep_for(SPD_IO_DELAY);
    return(res >= 0);
}

void DDR4DirectAccessor::restore_page0()
{
    for(int attempt = 0; attempt < SPD_DDR4_RESET_MAX_ATTEMPTS; attempt++)
    {
        s32 res = bus->i2c_smbus_write_byte_data(0x36, 0x00, 0xFF);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(res >= 0 || acks_page0())
        {
            current_page = 0;
            return;
        }
    }
    current_page = 0xFF;
    LOG_WARNING("[DDR4DirectAccessor] SPD page 0 restore (SPA0) failed");
}
