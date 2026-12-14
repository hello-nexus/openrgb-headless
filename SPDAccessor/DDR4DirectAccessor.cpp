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
#include "SPDMutex.h"

using namespace std::chrono_literals;

DDR4DirectAccessor::DDR4DirectAccessor(i2c_smbus_interface *bus, uint8_t spd_addr)
  : DDR4Accessor(bus, spd_addr)
{
}

DDR4DirectAccessor::~DDR4DirectAccessor()
{
    if(current_page != 0 && current_page != 0xFF)
    {
        ScopedSmbusMutex guard;
        if(guard.is_acquired())
        {
            restore_page0();
        }
    }
}

bool DDR4DirectAccessor::isAvailable(i2c_smbus_interface *bus, uint8_t spd_addr)
{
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

    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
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
    s32 res = bus->i2c_smbus_write_byte_data(0x36 + page, 0x00, 0xFF);
    std::this_thread::sleep_for(SPD_IO_DELAY);
    if(res < 0)
    {
        current_page = 0xFF;
        return false;
    }

    current_page = page;
    return true;
}

void DDR4DirectAccessor::restore_page0()
{
    for(int attempt = 0; attempt < SPD_DDR4_RESET_MAX_ATTEMPTS; attempt++)
    {
        s32 res = bus->i2c_smbus_write_byte_data(0x36, 0x00, 0xFF);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(res >= 0)
        {
            current_page = 0;
            return;
        }
    }
    current_page = 0xFF;
}
