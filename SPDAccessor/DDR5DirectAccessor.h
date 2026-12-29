/*---------------------------------------------------------*\
| DDR5DirectAccessor.h                                      |
|                                                           |
|   DDR5 SPD accessor implementation using direct i2c       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include "SPDAccessor.h"

class DDR5DirectAccessor : public DDR5Accessor
{
  public:
    DDR5DirectAccessor(i2c_smbus_interface *bus, uint8_t address);
    virtual ~DDR5DirectAccessor();

    static bool isAvailable(i2c_smbus_interface *bus, uint8_t address);

    virtual SPDAccessor *   copy();
    virtual uint8_t         at(uint16_t addr);

  private:
    uint8_t                 current_page                = 0xFF;
    bool                    smbus_busy                  = false;
    static const uint16_t   SPD_DDR5_EEPROM_LENGTH      = 2048;
    static const uint8_t    SPD_DDR5_EEPROM_PAGE_SHIFT  = 7;
    static const uint8_t    SPD_DDR5_EEPROM_PAGE_MASK   = 0x7F;
    static const uint8_t    SPD_DDR5_MREG_VIRTUAL_PAGE  = 0x0B;
    static const uint8_t    SPD_DDR5_PAGE_MASK          = 0x07;
    static const int        SPD_DDR5_PAGE_MAX_ATTEMPTS  = 2;
    static const int        SPD_DDR5_RESET_MAX_ATTEMPTS = 5;

    void set_page(uint8_t page);
    void restore_page0();
};
