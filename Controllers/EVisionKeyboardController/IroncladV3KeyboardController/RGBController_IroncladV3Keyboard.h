/*---------------------------------------------------------*\
| RGBController_IroncladV3Keyboard.h                        |
|                                                           |
|   RGBController for the Designed By GG Ironclad V3        |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include "RGBController.h"
#include "IroncladV3KeyboardController.h"

class RGBController_IroncladV3Keyboard : public RGBController
{
public:
    RGBController_IroncladV3Keyboard(IroncladV3KeyboardController* controller_ptr);
    ~RGBController_IroncladV3Keyboard();

    void DeviceUpdateLEDs();
    void DeviceUpdateZoneLEDs(int zone);
    void DeviceUpdateSingleLED(int led);
    void DeviceUpdateMode();
    void DeviceSaveMode();

private:
    void SetupZones();

    IroncladV3KeyboardController*   controller;
};
