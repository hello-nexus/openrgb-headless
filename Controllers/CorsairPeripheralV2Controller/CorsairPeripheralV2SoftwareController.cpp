/*---------------------------------------------------------*\
| CorsairPeripheralV2SoftwareController.cpp                 |
|                                                           |
|   Driver for Corsair V2 peripherals - software modes      |
|                                                           |
|   Chris M (Dr_No)                             11 Aug 2022 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "LogManager.h"
#include "CorsairPeripheralV2SoftwareController.h"

CorsairPeripheralV2SWController::CorsairPeripheralV2SWController(hid_device* dev_handle, const char* path, std::string name, uint16_t vid, uint16_t pid) : CorsairPeripheralV2Controller(dev_handle, path, name, vid, pid)
{
    SetRenderMode(CORSAIR_V2_MODE_SW);
    LightingControl(light_ctrl_reg);
}

CorsairPeripheralV2SWController::~CorsairPeripheralV2SWController()
{
    /*---------------------------------------------------------*\
    | The DPI thread writes frames through WriteFrame, so stop  |
    |   it while this class still exists                        |
    \*---------------------------------------------------------*/
    StopHostDpi();
}

void CorsairPeripheralV2SWController::WriteFrame(std::vector<RGBColor>& values)
{
    uint16_t count          = (uint16_t)values.size();
    uint16_t green          = count;
    uint16_t blue           = count * 2;
    uint16_t length         = count * 3;
    uint8_t* buffer         = new uint8_t[length];

    memset(buffer, 0, length);

    for(std::size_t i = 0; i < count; i++)
    {
        RGBColor color      = values[i];

        buffer[i]           = RGBGetRValue(color);
        buffer[green + i]   = RGBGetGValue(color);
        buffer[blue + i]    = RGBGetBValue(color);
    }

    SetLEDs(buffer, length);
    delete[] buffer;
}
