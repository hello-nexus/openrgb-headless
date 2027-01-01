/*---------------------------------------------------------*\
| RGBController_CorsairCCommanderCore.h                     |
|                                                           |
|   RGBController for Corsair Commander Core                |
|                                                           |
|   Jeff P.                                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include "RGBController.h"
#include "CorsairCommanderCoreController.h"
#include "NexusCooling.h"

class RGBController_CorsairCommanderCore : public RGBController, public NexusCoolingDevice
{
public:
    RGBController_CorsairCommanderCore(CorsairCommanderCoreController* controller_ptr);
    ~RGBController_CorsairCommanderCore();

    void        SetupZones();

    void        DeviceConfigureZone(int zone_idx);
    void        DeviceUpdateLEDs();
    void        DeviceUpdateZoneLEDs(int zone);
    void        DeviceUpdateSingleLED(int led);

    void        DeviceUpdateMode();

    bool        NexusCoolingGetStatus(std::vector<unsigned char>& payload);
    bool        NexusCoolingSetDuties(const unsigned char* payload, unsigned int size);

private:
    CorsairCommanderCoreController*     controller;
    std::vector<unsigned short int>     detected_leds;
};
