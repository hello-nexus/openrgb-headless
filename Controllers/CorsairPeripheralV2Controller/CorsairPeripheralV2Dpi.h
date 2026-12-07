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
|   enabled stage mask (bit n = stage n), active DPI, X, Y. |
|   The properties from XY_FIRST up to the first color are  |
|   believed to hold separate stage X and Y values; they    |
|   are only read for the log.                              |
\*---------------------------------------------------------*/
#define CORSAIR_V2_PROP_DPI_STAGE_FIRST     0x18
#define CORSAIR_V2_PROP_DPI_INDEX           0x1E
#define CORSAIR_V2_PROP_DPI_MASK            0x1F
#define CORSAIR_V2_PROP_DPI                 0x20
#define CORSAIR_V2_PROP_DPI_X               0x21
#define CORSAIR_V2_PROP_DPI_Y               0x22
#define CORSAIR_V2_PROP_DPI_STAGE_XY_FIRST  0x23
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
| Returns the stages to step through.  When the mouse       |
|   answers the enabled stage mask (raw_mask is not         |
|   REFUSED) that mask limited to the stage range.  When    |
|   it refuses the mask, every stage whose stored DPI in    |
|   stage_values (CORSAIR_V2_DPI_STAGES_MAX entries) was    |
|   answered and is not 0.                                  |
\*---------------------------------------------------------*/
unsigned int CorsairV2DpiStageMask(unsigned int raw_mask, const unsigned int* stage_values);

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
