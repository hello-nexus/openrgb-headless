/*---------------------------------------------------------*\
| DDR5DirectAccessor.cpp                                    |
|                                                           |
|   DDR5 SPD accessor implementation using direct i2c       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "DDR5DirectAccessor.h"
#include "LogManager.h"
#include "SPDMutex.h"

using namespace std::chrono_literals;

DDR5DirectAccessor::DDR5DirectAccessor(i2c_smbus_interface *bus, uint8_t spd_addr)
  : DDR5Accessor(bus, spd_addr)
{
}

DDR5DirectAccessor::~DDR5DirectAccessor()
{
}

bool DDR5DirectAccessor::isAvailable(i2c_smbus_interface *bus, uint8_t spd_addr)
{
    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        return false;
    }

    bool retry = true;

    while(true)
    {
        std::this_thread::sleep_for(SPD_IO_DELAY);
        int ddr5Magic = bus->i2c_smbus_read_byte_data(spd_addr, 0x00);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        int ddr5Sensor = bus->i2c_smbus_read_byte_data(spd_addr, 0x01);
        std::this_thread::sleep_for(SPD_IO_DELAY);

        if(ddr5Magic < 0 || ddr5Sensor < 0)
        {
            break;
        }

        LOG_TRACE("[DDR5DirectAccessor] SPD Hub Magic: 0x%02x 0x%02x", ddr5Magic, ddr5Sensor);

        if(ddr5Magic == 0x51 && (ddr5Sensor & 0xEF) == 0x08)
        {
            return true;
        }

        int page = bus->i2c_smbus_read_byte_data(spd_addr, SPD_DDR5_MREG_VIRTUAL_PAGE);
        std::this_thread::sleep_for(SPD_IO_DELAY);

        LOG_TRACE("[DDR5DirectAccessor] SPD Page: 0x%02x", page);
        if(page < 0)
        {
            break;
        }
        else if(retry && page > 0 && page < (SPD_DDR5_EEPROM_LENGTH >> SPD_DDR5_EEPROM_PAGE_SHIFT))
        {
            // This still might be a DDR5 module, just the page is off
            DDR5DirectAccessor probe(bus, spd_addr);
            probe.restore_page0();
            retry = false;
        }
        else
        {
            break;
        }
    }
    return false;
}

SPDAccessor *DDR5DirectAccessor::copy()
{
    DDR5DirectAccessor *access = new DDR5DirectAccessor(bus, address);
    access->current_page = this->current_page;
    return access;
}

uint8_t DDR5DirectAccessor::at(uint16_t addr)
{
    /*-----------------------------------------------------*\
    | Ensure address is valid                               |
    \*-----------------------------------------------------*/
    if(addr >= SPD_DDR5_EEPROM_LENGTH)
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
    uint8_t page = (uint8_t)(addr >> SPD_DDR5_EEPROM_PAGE_SHIFT);
    set_page(page);

    /*-----------------------------------------------------*\
    | Calculate offset                                      |
    \*-----------------------------------------------------*/
    uint8_t offset = (uint8_t)(addr & SPD_DDR5_EEPROM_PAGE_MASK) | 0x80;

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

void DDR5DirectAccessor::set_page(uint8_t page)
{
    /*-----------------------------------------------------*\
    | Re-read hardware MR11 instead of trusting cache       |
    \*-----------------------------------------------------*/
    int hw_page = bus->i2c_smbus_read_byte_data(address, SPD_DDR5_MREG_VIRTUAL_PAGE);
    std::this_thread::sleep_for(SPD_IO_DELAY);

    if(hw_page >= 0 && (hw_page & SPD_DDR5_PAGE_MASK) == page)
    {
        current_page = page;
        return;
    }

    /*-----------------------------------------------------*\
    | On failure the byte is still read: JEDEC_KINGSTON_2   |
    | and JEDEC_KINGSTON_3 match the bytes a Kingston Fury  |
    | module returns when its page stays 0                  |
    \*-----------------------------------------------------*/
    current_page = 0xFF;
    for(int attempt = 0; attempt < SPD_DDR5_PAGE_MAX_ATTEMPTS && current_page != page; attempt++)
    {
        s32 res = bus->i2c_smbus_write_byte_data(address, SPD_DDR5_MREG_VIRTUAL_PAGE, page);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(res >= 0)
        {
            current_page = page;
        }
    }
}

void DDR5DirectAccessor::restore_page0()
{
    for(int attempt = 0; attempt < SPD_DDR5_RESET_MAX_ATTEMPTS; attempt++)
    {
        bus->i2c_smbus_write_byte_data(address, SPD_DDR5_MREG_VIRTUAL_PAGE, 0);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        int readback = bus->i2c_smbus_read_byte_data(address, SPD_DDR5_MREG_VIRTUAL_PAGE);
        std::this_thread::sleep_for(SPD_IO_DELAY);
        if(readback >= 0 && (readback & SPD_DDR5_PAGE_MASK) == 0)
        {
            current_page = 0;
            return;
        }
    }
    current_page = 0xFF;
    LOG_WARNING("[DDR5DirectAccessor] SPD page 0 restore failed on address 0x%02x", address);
}
