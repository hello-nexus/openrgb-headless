/*---------------------------------------------------------*\
| CorsairPeripheralV2Dpi.h                                  |
|                                                           |
|   Host side DPI stage handling for Corsair V2 mice in     |
|   software lighting mode.  Pure logic, no device I/O.     |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <vector>

/*---------------------------------------------------------*\
| In software lighting mode the firmware stops acting on    |
|   the DPI buttons and only reports them.  Reports arrive  |
|   on the vendor collection at interface 2, usage page     |
|   0xFF42, usage 0x0002 (commands use interface 1, usage   |
|   0x0001):                                                |
|     byte 0     subdevice (0 wired, slot behind a dongle)  |
|     byte 1     report type, 2 = button state              |
|     byte 2..   button bit field, one bit per button       |
\*---------------------------------------------------------*/
#define CORSAIR_V2_DPI_EVENT_INTERFACE      2
#define CORSAIR_V2_DPI_EVENT_USAGE_PAGE     0xFF42
#define CORSAIR_V2_DPI_EVENT_USAGE          0x0002
#define CORSAIR_V2_DPI_EVENT_TYPE_BUTTONS   0x02
#define CORSAIR_V2_DPI_EVENT_BUTTONS_OFFSET 2
#define CORSAIR_V2_DPI_EVENT_BUTTON_BYTES   4

/*---------------------------------------------------------*\
| DPI properties: stored DPI and indicator color of stage n |
|   at the FIRST property + n, the active stage index, the  |
|   enabled stage mask (bit n = stage n), active DPI X, Y.  |
\*---------------------------------------------------------*/
#define CORSAIR_V2_PROP_DPI_STAGE_FIRST     0x18
#define CORSAIR_V2_PROP_DPI_INDEX           0x1E
#define CORSAIR_V2_PROP_DPI_MASK            0x1F
#define CORSAIR_V2_PROP_DPI_X               0x21
#define CORSAIR_V2_PROP_DPI_Y               0x22
#define CORSAIR_V2_PROP_DPI_COLOR_FIRST     0x2F

/*---------------------------------------------------------*\
| A property read the mouse refuses returns this value      |
\*---------------------------------------------------------*/
#define CORSAIR_V2_DPI_REFUSED              0xFFFFFFFF

/*---------------------------------------------------------*\
| Stage DPI properties end where the index property starts  |
\*---------------------------------------------------------*/
#define CORSAIR_V2_DPI_STAGES_MAX           (CORSAIR_V2_PROP_DPI_INDEX - CORSAIR_V2_PROP_DPI_STAGE_FIRST)

/*---------------------------------------------------------*\
| Returns the button bits that went from released to        |
|   pressed in a button report for this subdevice, and      |
|   keeps the new state in last_buttons.  Any other report  |
|   returns 0 and leaves last_buttons alone.                |
\*---------------------------------------------------------*/
unsigned int CorsairV2DpiPressedButtons(const unsigned char* report, int length, unsigned char subdevice, unsigned int* last_buttons);

/*---------------------------------------------------------*\
| Returns the enabled stage one step up (direction > 0) or  |
|   down (direction < 0) from current, in index order.  At  |
|   either end it wraps when wrap is set, otherwise it      |
|   stays.  Returns current when no other stage is enabled. |
\*---------------------------------------------------------*/
int CorsairV2DpiNextStage(int current, unsigned int enabled_mask, int direction, bool wrap);

/*---------------------------------------------------------*\
| Stage properties as read from the mouse, each one the     |
|   value or REFUSED                                        |
\*---------------------------------------------------------*/
typedef struct
{
    unsigned int    index;
    unsigned int    mask;
    unsigned int    values[CORSAIR_V2_DPI_STAGES_MAX];
    unsigned int    colors[CORSAIR_V2_DPI_STAGES_MAX];
}   corsair_v2_dpi_table;

/*---------------------------------------------------------*\
| Fills a table with REFUSED in every property              |
\*---------------------------------------------------------*/
void CorsairV2DpiTableRefused(corsair_v2_dpi_table* table);

/*---------------------------------------------------------*\
| Merges the software mode read with the read taken before  |
|   the switch to software mode.  A software read that      |
|   answered the mask is returned as it is.  Otherwise each |
|   property is the software value when answered, else the |
|   hardware mode value.                                    |
\*---------------------------------------------------------*/
corsair_v2_dpi_table CorsairV2DpiMergeTables(const corsair_v2_dpi_table& software, const corsair_v2_dpi_table& hardware);

/*---------------------------------------------------------*\
| Returns the stages to step through: the enabled stage     |
|   mask limited to the stage range, or none when the mouse |
|   refused it (raw_mask is REFUSED).                       |
\*---------------------------------------------------------*/
unsigned int CorsairV2DpiStageMask(unsigned int raw_mask);

/*---------------------------------------------------------*\
| Number of indicator dots lit for a stage: stage n lights  |
|   the first n + 1 dots, up to the dots the mouse has.     |
\*---------------------------------------------------------*/
int CorsairV2DpiIndicatorDots(int stage, int dot_count);

/*---------------------------------------------------------*\
| Converts a stage color property value, red in the lowest  |
|   byte, then green, then blue, to an RGBColor value       |
|   (0x00BBGGRR).                                           |
\*---------------------------------------------------------*/
unsigned int CorsairV2DpiColor(unsigned int value);

/*---------------------------------------------------------*\
| Host DPI stages set by Nexus for a mouse that refuses the |
|   stage properties.  color is an RGBColor value.          |
\*---------------------------------------------------------*/
typedef struct
{
    unsigned int    dpi;
    unsigned int    color;
}   corsair_v2_host_stage;

typedef struct
{
    unsigned int    min_dpi;
    unsigned int    max_dpi;
    unsigned int    step_dpi;
    unsigned int    max_stages;
}   corsair_v2_dpi_limits;

/*---------------------------------------------------------*\
| Nexus DPI packet bodies, all little endian.               |
|                                                           |
| SET_STAGES body:                                          |
|   u8 version (1), u8 count (0 clears the host stages),    |
|   then count entries of 8 bytes:                          |
|   u32 dpi, u8 red, u8 green, u8 blue, u8 reserved (0).    |
|                                                           |
| GET_INFO reply body:                                      |
|   u8 version (1)                                          |
|   u8 flags, bit 0 host stages needed (the mouse reports   |
|     no stages of its own), bit 1 host stages active       |
|   u8 max_stages, u8 stage_count (host stages set)         |
|   u32 min_dpi, u32 max_dpi, u32 step_dpi                  |
|   i32 current_stage (-1 unknown)                          |
|   u8 own_count (stages the mouse reports itself)          |
|   u8 default_count (default stages)                     |
|   u16 reserved (0)                                        |
|   then stage_count + default_count + own_count entries    |
|   of 8 bytes in that order, same layout as above.         |
\*---------------------------------------------------------*/
#define CORSAIR_V2_NEXUS_DPI_VERSION        1
#define CORSAIR_V2_NEXUS_DPI_FLAG_NEEDED    0x01
#define CORSAIR_V2_NEXUS_DPI_FLAG_ACTIVE    0x02
#define CORSAIR_V2_NEXUS_DPI_ENTRY_SIZE     8
#define CORSAIR_V2_NEXUS_DPI_INFO_HEADER    24

/*---------------------------------------------------------*\
| True when every LED of a frame is off.  An all black      |
|   frame is the lights-off and shutdown blackout, so the   |
|   DPI dots stay dark in it too.                           |
\*---------------------------------------------------------*/
bool CorsairV2DpiFrameIsBlack(const unsigned int* colors, unsigned int count);

/*---------------------------------------------------------*\
| Validates a SET_STAGES body against the mouse limits and  |
|   fills stages (at most CORSAIR_V2_DPI_STAGES_MAX entries |
|   whatever limits->max_stages says).  Returns the stage   |
|   count, or -1 when the body is malformed, has the wrong  |
|   version or length, too many stages, or a DPI outside    |
|   min_dpi..max_dpi or off the step grid.  The info reply  |
|   reports the same capped maximum.                        |
\*---------------------------------------------------------*/
int CorsairV2DpiParseStages(const unsigned char* payload, unsigned int size, const corsair_v2_dpi_limits* limits, corsair_v2_host_stage* stages);

/*---------------------------------------------------------*\
| Builds a GET_INFO reply body                              |
\*---------------------------------------------------------*/
void CorsairV2DpiBuildInfo(std::vector<unsigned char>& payload, const corsair_v2_dpi_limits* limits, bool needed, bool active, int current_stage,
                           const corsair_v2_host_stage* host, int host_count, const corsair_v2_host_stage* defaults, int default_count,
                           const corsair_v2_host_stage* own, int own_count);
