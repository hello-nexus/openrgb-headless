/*---------------------------------------------------------*\
| CorsairPeripheralV2Dpi.cpp                                |
|                                                           |
|   Host side DPI stage handling for Corsair V2 mice in     |
|   software lighting mode.  Pure logic, no device I/O.     |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "CorsairPeripheralV2Dpi.h"

unsigned int CorsairV2DpiPressedButtons(const unsigned char* report, int length, unsigned char subdevice, unsigned int* last_buttons)
{
    if(length <= CORSAIR_V2_DPI_EVENT_BUTTONS_OFFSET)
    {
        return 0;
    }

    if(report[0] != subdevice || report[1] != CORSAIR_V2_DPI_EVENT_TYPE_BUTTONS)
    {
        return 0;
    }

    unsigned int buttons    = 0;

    for(int i = 0; i < CORSAIR_V2_DPI_EVENT_BUTTON_BYTES; i++)
    {
        int idx             = CORSAIR_V2_DPI_EVENT_BUTTONS_OFFSET + i;

        if(idx >= length)
        {
            break;
        }

        buttons            |= (unsigned int)report[idx] << (8 * i);
    }

    unsigned int pressed    = buttons & ~(*last_buttons);
    *last_buttons           = buttons;

    return pressed;
}

int CorsairV2DpiNextStage(int current, unsigned int enabled_mask, int direction, bool wrap)
{
    int step                = (direction > 0) ? 1 : -1;
    int start               = current;

    /*---------------------------------------------------------*\
    | An index outside the stage range steps to the first       |
    |   enabled stage in the direction of travel                |
    \*---------------------------------------------------------*/
    if(start < 0 || start >= CORSAIR_V2_DPI_STAGES_MAX)
    {
        start               = (step > 0) ? -1 : CORSAIR_V2_DPI_STAGES_MAX;
    }

    for(int i = 1; i <= CORSAIR_V2_DPI_STAGES_MAX; i++)
    {
        int stage           = start + (step * i);

        if(stage < 0 || stage >= CORSAIR_V2_DPI_STAGES_MAX)
        {
            if(!wrap)
            {
                return current;
            }

            stage           = (stage + CORSAIR_V2_DPI_STAGES_MAX) % CORSAIR_V2_DPI_STAGES_MAX;
        }

        if(stage == start)
        {
            break;
        }

        if(enabled_mask & (1u << stage))
        {
            return stage;
        }
    }

    return current;
}

unsigned int CorsairV2DpiStageMask(unsigned int raw_mask, const unsigned int* stage_values)
{
    unsigned int stage_bits = (1u << CORSAIR_V2_DPI_STAGES_MAX) - 1;

    if(raw_mask != CORSAIR_V2_DPI_REFUSED)
    {
        return raw_mask & stage_bits;
    }

    unsigned int mask       = 0;

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX; stage++)
    {
        if(stage_values[stage] != CORSAIR_V2_DPI_REFUSED && stage_values[stage] != 0)
        {
            mask           |= (1u << stage);
        }
    }

    return mask;
}

void CorsairV2DpiTableRefused(corsair_v2_dpi_table* table)
{
    table->index            = CORSAIR_V2_DPI_REFUSED;
    table->mask             = CORSAIR_V2_DPI_REFUSED;

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX; stage++)
    {
        table->values[stage] = CORSAIR_V2_DPI_REFUSED;
        table->colors[stage] = CORSAIR_V2_DPI_REFUSED;
    }
}

static unsigned int CorsairV2DpiPrefer(unsigned int software, unsigned int hardware)
{
    return (software != CORSAIR_V2_DPI_REFUSED) ? software : hardware;
}

corsair_v2_dpi_table CorsairV2DpiMergeTables(const corsair_v2_dpi_table& software, const corsair_v2_dpi_table& hardware)
{
    if(software.mask != CORSAIR_V2_DPI_REFUSED)
    {
        return software;
    }

    corsair_v2_dpi_table merged;

    merged.index            = CorsairV2DpiPrefer(software.index, hardware.index);
    merged.mask             = hardware.mask;

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX; stage++)
    {
        merged.values[stage] = CorsairV2DpiPrefer(software.values[stage], hardware.values[stage]);
        merged.colors[stage] = CorsairV2DpiPrefer(software.colors[stage], hardware.colors[stage]);
    }

    return merged;
}

int CorsairV2DpiIndicatorDots(int stage, int dot_count)
{
    if(stage < 0)
    {
        return 0;
    }

    if(stage + 1 > dot_count)
    {
        return dot_count;
    }

    return stage + 1;
}

unsigned int CorsairV2DpiColor(unsigned int value)
{
    return value & 0x00FFFFFF;
}
