/*---------------------------------------------------------*\
| RGBController_ColorfulMBoardStream.h                      |
|                                                           |
|   RGBController for the ARGB headers of the Colorful      |
|   MBoard vendor stream                                    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include "ColorfulMBoardStreamController.h"
#include "RGBController.h"

/*---------------------------------------------------------*\
| One zone per header: its name and its first LED in the    |
| stream. Each header has COLORFUL_HEADER_MAX_LEDS stream   |
| LEDs; a zone sized past them sends only those. A size up  |
| to Nexus's own limit is kept as set, or Nexus would set   |
| it again on every refresh.                                |
\*---------------------------------------------------------*/
#define COLORFUL_HEADER_MAX_LEDS            60
#define COLORFUL_ZONE_SIZE_LIMIT            1024

struct ColorfulHeader
{
    const char*     name;
    unsigned int    first_led;
};

static const ColorfulHeader colorful_headers[] =
{
    { "ARGB 1",   0 },
    { "ARGB 2",  60 },
    { "ARGB 3", 120 },
};

class RGBController_ColorfulMBoardStream : public RGBController
{
public:
    RGBController_ColorfulMBoardStream(ColorfulMBoardStreamController* controller_ptr);
    ~RGBController_ColorfulMBoardStream();

    void        SetupZones();
    void        DeviceConfigureZone(int zone_idx);

    void        DeviceUpdateLEDs();
    void        DeviceUpdateZoneLEDs(int zone);
    void        DeviceUpdateSingleLED(int led);

    void        DeviceUpdateMode();

    /*-----------------------------------------------------*\
    | Ends the stream after a whole frame                   |
    \*-----------------------------------------------------*/
    bool        ReleaseOnDrainExit() const { return(true); }

    /*-----------------------------------------------------*\
    | Every stream LED: each zone's colors at its header's  |
    | first LED, black elsewhere                            |
    \*-----------------------------------------------------*/
    std::vector<RGBColor>   BuildFrame();

private:
    ColorfulMBoardStreamController* controller;
};
