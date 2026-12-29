/*---------------------------------------------------------*\
| DDR4DirectAccessor.h                                      |
|                                                           |
|   DDR4 SPD accessor implementation using direct i2c       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include "SPDAccessor.h"

class DDR4DirectAccessor : public DDR4Accessor
{
  public:
    DDR4DirectAccessor(i2c_smbus_interface *bus, uint8_t address);
    virtual ~DDR4DirectAccessor();

    static bool isAvailable(i2c_smbus_interface *bus, uint8_t address);

    virtual SPDAccessor *   copy();
    virtual uint8_t         at(uint16_t addr);

  private:
    uint8_t                 current_page                = 0xFF;
    bool                    smbus_busy                  = false;
    static const uint16_t   SPD_DDR4_EEPROM_LENGTH      = 512;
    static const uint8_t    SPD_DDR4_EEPROM_PAGE_SHIFT  = 8;
    static const uint8_t    SPD_DDR4_EEPROM_PAGE_MASK   = 0xFF;
    static const uint8_t    SPD_DDR4_PAGE0_MAGIC        = 0x23;
    static const int        SPD_DDR4_PAGE_MAX_ATTEMPTS  = 2;
    static const int        SPD_DDR4_RESET_MAX_ATTEMPTS = 3;

    bool set_page(uint8_t page);
    bool acks_page0();
    void restore_page0();
};
