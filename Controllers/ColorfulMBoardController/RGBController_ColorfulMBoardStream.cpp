/*---------------------------------------------------------*\
| RGBController_ColorfulMBoardStream.cpp                    |
|                                                           |
|   RGBController for the ARGB headers of the Colorful      |
|   MBoard vendor stream                                    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include "RGBController_ColorfulMBoardStream.h"

/**------------------------------------------------------------------*\
    @name Colorful ARGB
    @category Motherboard
    @type USB
    @save :x:
    @direct :white_check_mark:
    @effects :x:
    @detectors DetectColorfulARGB
    @comment One resizable zone per ARGB header
\*-------------------------------------------------------------------*/

RGBController_ColorfulMBoardStream::RGBController_ColorfulMBoardStream(ColorfulMBoardStreamController* controller_ptr)
{
    controller          = controller_ptr;

    name                = "Colorful ARGB";
    vendor              = controller->GetVendor();
    description         = "Colorful MBoard ARGB headers";
    location            = controller->GetLocation();
    type                = DEVICE_TYPE_MOTHERBOARD;

    mode Direct;
    Direct.name         = "Direct";
    Direct.value        = 0;
    Direct.flags        = MODE_FLAG_HAS_PER_LED_COLOR;
    Direct.color_mode   = MODE_COLORS_PER_LED;
    modes.push_back(Direct);

    SetupZones();
}

RGBController_ColorfulMBoardStream::~RGBController_ColorfulMBoardStream()
{
    Shutdown();

    delete controller;
}

void RGBController_ColorfulMBoardStream::SetupZones()
{
    bool first_run = zones.empty();

    leds.clear();
    colors.clear();
    zones.resize(sizeof(colorful_headers) / sizeof(colorful_headers[0]));

    for(std::size_t zone_idx = 0; zone_idx < zones.size(); zone_idx++)
    {
        zone& header        = zones[zone_idx];

        header.name         = colorful_headers[zone_idx].name;
        header.type         = ZONE_TYPE_LINEAR;
        header.leds_min     = 0;
        header.leds_max     = COLORFUL_HEADER_MAX_LEDS;

        if(first_run)
        {
            header.flags    = ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE;
        }

        if(!(header.flags & ZONE_FLAG_MANUALLY_CONFIGURED_SIZE))
        {
            header.leds_count = 0;
        }

        header.leds_count   = std::min(header.leds_count, (unsigned int)COLORFUL_ZONE_SIZE_LIMIT);

        for(unsigned int led_idx = 0; led_idx < header.leds_count; led_idx++)
        {
            led new_led;

            new_led.name    = header.name + ", LED " + std::to_string(led_idx + 1);
            new_led.value   = colorful_headers[zone_idx].first_led + led_idx;
            leds.push_back(new_led);
        }
    }

    SetupColors();
}

/*---------------------------------------------------------*\
| The board has no size setting: a running stream gets the  |
| new layout in its next frame. Every zone keeps the colors |
| of the LEDs it still has.                                 |
\*---------------------------------------------------------*/
void RGBController_ColorfulMBoardStream::DeviceConfigureZone(int zone_idx)
{
    if((std::size_t)zone_idx >= zones.size())
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The resized zone already has its new count, so each   |
    | zone's old size comes from the color buffer           |
    \*-----------------------------------------------------*/
    std::vector<std::vector<RGBColor>> kept(zones.size());

    for(std::size_t idx = 0; idx < zones.size(); idx++)
    {
        std::size_t start   = zones[idx].start_idx;
        std::size_t end     = (idx + 1 < zones.size()) ? zones[idx + 1].start_idx : colors.size();

        if(start < end && end <= colors.size())
        {
            kept[idx].assign(colors.begin() + start, colors.begin() + end);
        }
    }

    SetupZones();

    for(std::size_t idx = 0; idx < zones.size(); idx++)
    {
        std::copy_n(kept[idx].begin(), std::min<std::size_t>(kept[idx].size(), zones[idx].leds_count), zones[idx].colors);
    }

    controller->SetColors(BuildFrame(), false);
}

std::vector<RGBColor> RGBController_ColorfulMBoardStream::BuildFrame()
{
    std::vector<RGBColor> frame(COLORFUL_STREAM_LEDS, 0);

    for(std::size_t zone_idx = 0; zone_idx < zones.size(); zone_idx++)
    {
        unsigned int first = colorful_headers[zone_idx].first_led;
        unsigned int count = std::min(zones[zone_idx].leds_count, (unsigned int)COLORFUL_HEADER_MAX_LEDS);

        for(unsigned int led_idx = 0; led_idx < count && first + led_idx < COLORFUL_STREAM_LEDS; led_idx++)
        {
            frame[first + led_idx] = zones[zone_idx].colors[led_idx];
        }
    }

    return(frame);
}

void RGBController_ColorfulMBoardStream::DeviceUpdateLEDs()
{
    controller->SetColors(BuildFrame());
}

void RGBController_ColorfulMBoardStream::DeviceUpdateZoneLEDs(int /*zone*/)
{
    DeviceUpdateLEDs();
}

void RGBController_ColorfulMBoardStream::DeviceUpdateSingleLED(int /*led*/)
{
    DeviceUpdateLEDs();
}

void RGBController_ColorfulMBoardStream::DeviceUpdateMode()
{
}
