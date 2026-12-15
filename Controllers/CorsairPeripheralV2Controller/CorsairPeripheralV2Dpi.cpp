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

unsigned int CorsairV2DpiStageMask(unsigned int raw_mask)
{
    if(raw_mask == CORSAIR_V2_DPI_REFUSED)
    {
        return 0;
    }

    return raw_mask & ((1u << CORSAIR_V2_DPI_STAGES_MAX) - 1);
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
        corsair_v2_dpi_table answered = software;

        answered.index      = CorsairV2DpiPrefer(software.index, hardware.index);

        return answered;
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

static void CorsairV2DpiPutEntry(std::vector<unsigned char>& payload, const corsair_v2_host_stage& stage)
{
    payload.push_back((unsigned char)(stage.dpi & 0xFF));
    payload.push_back((unsigned char)((stage.dpi >> 8) & 0xFF));
    payload.push_back((unsigned char)((stage.dpi >> 16) & 0xFF));
    payload.push_back((unsigned char)((stage.dpi >> 24) & 0xFF));
    payload.push_back((unsigned char)(stage.color & 0xFF));
    payload.push_back((unsigned char)((stage.color >> 8) & 0xFF));
    payload.push_back((unsigned char)((stage.color >> 16) & 0xFF));
    payload.push_back(0);
}

static void CorsairV2DpiPutU32(std::vector<unsigned char>& payload, unsigned int value)
{
    for(int i = 0; i < 4; i++)
    {
        payload.push_back((unsigned char)((value >> (8 * i)) & 0xFF));
    }
}

bool CorsairV2DpiFrameIsBlack(const unsigned int* colors, unsigned int count)
{
    for(unsigned int i = 0; i < count; i++)
    {
        if((colors[i] & 0x00FFFFFF) != 0)
        {
            return false;
        }
    }

    return true;
}

int CorsairV2DpiParseStages(const unsigned char* payload, unsigned int size, const corsair_v2_dpi_limits* limits, corsair_v2_host_stage* stages)
{
    if(payload == nullptr || size < 2 || payload[0] != CORSAIR_V2_NEXUS_DPI_VERSION)
    {
        return -1;
    }

    unsigned int count = payload[1];

    unsigned int max_count = (limits->max_stages < CORSAIR_V2_DPI_STAGES_MAX) ? limits->max_stages : CORSAIR_V2_DPI_STAGES_MAX;

    if(count > max_count || size != 2 + count * CORSAIR_V2_NEXUS_DPI_ENTRY_SIZE)
    {
        return -1;
    }

    for(unsigned int i = 0; i < count; i++)
    {
        const unsigned char* entry = payload + 2 + i * CORSAIR_V2_NEXUS_DPI_ENTRY_SIZE;
        unsigned int         dpi   = (unsigned int)entry[0] | ((unsigned int)entry[1] << 8) | ((unsigned int)entry[2] << 16) | ((unsigned int)entry[3] << 24);

        if(dpi < limits->min_dpi || dpi > limits->max_dpi || (limits->step_dpi > 1 && (dpi - limits->min_dpi) % limits->step_dpi != 0))
        {
            return -1;
        }

        stages[i].dpi   = dpi;
        stages[i].color = (unsigned int)entry[4] | ((unsigned int)entry[5] << 8) | ((unsigned int)entry[6] << 16);
    }

    return (int)count;
}

void CorsairV2DpiBuildInfo(std::vector<unsigned char>& payload, const corsair_v2_dpi_limits* limits, bool needed, bool active, int current_stage,
                           const corsair_v2_host_stage* host, int host_count, const corsair_v2_host_stage* defaults, int default_count,
                           const corsair_v2_host_stage* own, int own_count)
{
    payload.clear();
    payload.push_back(CORSAIR_V2_NEXUS_DPI_VERSION);
    payload.push_back((unsigned char)((needed ? CORSAIR_V2_NEXUS_DPI_FLAG_NEEDED : 0) | (active ? CORSAIR_V2_NEXUS_DPI_FLAG_ACTIVE : 0)));
    payload.push_back((unsigned char)((limits->max_stages < CORSAIR_V2_DPI_STAGES_MAX) ? limits->max_stages : CORSAIR_V2_DPI_STAGES_MAX));
    payload.push_back((unsigned char)host_count);
    CorsairV2DpiPutU32(payload, limits->min_dpi);
    CorsairV2DpiPutU32(payload, limits->max_dpi);
    CorsairV2DpiPutU32(payload, limits->step_dpi);
    CorsairV2DpiPutU32(payload, (unsigned int)current_stage);
    payload.push_back((unsigned char)own_count);
    payload.push_back((unsigned char)default_count);
    payload.push_back(0);
    payload.push_back(0);

    for(int i = 0; i < host_count; i++)
    {
        CorsairV2DpiPutEntry(payload, host[i]);
    }

    for(int i = 0; i < default_count; i++)
    {
        CorsairV2DpiPutEntry(payload, defaults[i]);
    }

    for(int i = 0; i < own_count; i++)
    {
        CorsairV2DpiPutEntry(payload, own[i]);
    }
}
