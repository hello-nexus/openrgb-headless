/*---------------------------------------------------------*\
| CorsairPeripheralV2DpiTest.cpp                            |
|                                                           |
|   Checks the host DPI logic of the Corsair V2 mice:       |
|   button report parsing (subdevice, report type, press    |
|   edges), stepping through the enabled stages with and    |
|   without wrap, the stage mask with and without the       |
|   mouse's enabled stage mask, merging the software mode   |
|   read with the hardware mode read, the indicator dot     |
|   count and the stage color conversion.                   |
|                                                           |
|   Build and run from the repository root:                 |
|     c++ -std=c++17                                        |
|       -I Controllers/CorsairPeripheralV2Controller        |
|       tests/CorsairPeripheralV2DpiTest.cpp                |
|       Controllers/CorsairPeripheralV2Controller/          |
|         CorsairPeripheralV2Dpi.cpp -o dpi_test            |
|     ./dpi_test                                            |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include "CorsairPeripheralV2Dpi.h"

static int failures = 0;

static void Check(bool condition, const char* what)
{
    if(!condition)
    {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static unsigned int Feed(unsigned char subdevice, unsigned char type, unsigned char buttons, int length, unsigned char want_subdevice, unsigned int* last)
{
    unsigned char report[64];

    memset(report, 0, sizeof(report));
    report[0] = subdevice;
    report[1] = type;
    report[2] = buttons;

    return CorsairV2DpiPressedButtons(report, length, want_subdevice, last);
}

static void TestPressedButtons()
{
    unsigned int last = 0;

    Check(Feed(0x00, 0x02, 0x20, 64, 0x00, &last) == 0x20, "DPI up press reported");
    Check(Feed(0x00, 0x02, 0x20, 64, 0x00, &last) == 0x00, "held button not reported again");
    Check(Feed(0x00, 0x02, 0x00, 64, 0x00, &last) == 0x00, "release not reported");
    Check(Feed(0x00, 0x02, 0x40, 64, 0x00, &last) == 0x40, "DPI down press reported");
    Check(Feed(0x00, 0x02, 0x60, 64, 0x00, &last) == 0x20, "only the newly pressed bit reported");

    last = 0;
    Check(Feed(0x00, 0x01, 0x20, 64, 0x00, &last) == 0x00, "notification report ignored");
    Check(last == 0, "notification report leaves the button state");
    Check(Feed(0x01, 0x02, 0x20, 64, 0x00, &last) == 0x00, "other subdevice ignored");
    Check(Feed(0x01, 0x02, 0x20, 64, 0x01, &last) == 0x20, "own subdevice behind a dongle reported");

    last = 0;
    Check(Feed(0x00, 0x02, 0x20, 2, 0x00, &last) == 0x00, "report without a bit field ignored");
    Check(Feed(0x00, 0x02, 0x20, 3, 0x00, &last) == 0x20, "one byte bit field read");

    unsigned char report[8] = { 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    last = 0;
    Check(CorsairV2DpiPressedButtons(report, 8, 0x00, &last) == 0x100, "second bit field byte read");
}

static void TestNextStage()
{
    /*---------------------------------------------------------*\
    | Stages 0, 1 and 2 enabled                                 |
    \*---------------------------------------------------------*/
    Check(CorsairV2DpiNextStage(0, 0x07,  1, true)  == 1, "up 0 -> 1");
    Check(CorsairV2DpiNextStage(1, 0x07,  1, true)  == 2, "up 1 -> 2");
    Check(CorsairV2DpiNextStage(2, 0x07,  1, true)  == 0, "up from the last stage wraps to the first");
    Check(CorsairV2DpiNextStage(0, 0x07, -1, true)  == 2, "down from the first stage wraps to the last");
    Check(CorsairV2DpiNextStage(2, 0x07,  1, false) == 2, "up from the last stage stays without wrap");
    Check(CorsairV2DpiNextStage(0, 0x07, -1, false) == 0, "down from the first stage stays without wrap");

    /*---------------------------------------------------------*\
    | Disabled stages are skipped                               |
    \*---------------------------------------------------------*/
    Check(CorsairV2DpiNextStage(0, 0x15,  1, true)  == 2, "up skips a disabled stage");
    Check(CorsairV2DpiNextStage(4, 0x15,  1, true)  == 0, "up wraps past disabled stages");
    Check(CorsairV2DpiNextStage(0, 0x15, -1, true)  == 4, "down wraps past disabled stages");
    Check(CorsairV2DpiNextStage(2, 0x15, -1, false) == 0, "down skips a disabled stage");

    /*---------------------------------------------------------*\
    | A single enabled stage, an empty mask, a current stage    |
    |   that is not enabled and one outside the stage range     |
    \*---------------------------------------------------------*/
    Check(CorsairV2DpiNextStage(1, 0x02,  1, true)  == 1, "single stage stays");
    Check(CorsairV2DpiNextStage(1, 0x00,  1, true)  == 1, "empty mask stays");
    Check(CorsairV2DpiNextStage(1, 0x05,  1, true)  == 2, "up from a disabled stage goes to the next enabled one");
    Check(CorsairV2DpiNextStage(1, 0x05, -1, true)  == 0, "down from a disabled stage goes to the previous enabled one");
    Check(CorsairV2DpiNextStage(9, 0x06,  1, false) == 1, "out of range index steps up to the first enabled stage");
    Check(CorsairV2DpiNextStage(-1, 0x06, -1, false) == 2, "out of range index steps down to the last enabled stage");
    Check(CorsairV2DpiNextStage(5, 0x21,  1, true)  == 0, "up from the highest stage slot wraps");
}

static void TestStageMask()
{
    const unsigned int R = CORSAIR_V2_DPI_REFUSED;

    unsigned int some[CORSAIR_V2_DPI_STAGES_MAX]    = { 800, R, 1600, 0, 3200, R };
    unsigned int refused[CORSAIR_V2_DPI_STAGES_MAX] = { R, R, R, R, R, R };
    unsigned int zero[CORSAIR_V2_DPI_STAGES_MAX]    = { 0, 0, 0, 0, 0, 0 };
    unsigned int all[CORSAIR_V2_DPI_STAGES_MAX]     = { 400, 800, 1200, 1600, 3200, 6400 };

    Check(CorsairV2DpiStageMask(R, some)    == 0x15, "refused mask uses the stages with a stored DPI");
    Check(CorsairV2DpiStageMask(R, refused) == 0x00, "refused mask and refused stages give no stage");
    Check(CorsairV2DpiStageMask(R, zero)    == 0x00, "refused mask and zero stage DPI give no stage");
    Check(CorsairV2DpiStageMask(R, all)     == 0x3F, "refused mask and every stage stored gives every stage");

    Check(CorsairV2DpiStageMask(0x05, all)  == 0x05, "answered mask ignores the stage DPI");
    Check(CorsairV2DpiStageMask(0x00, all)  == 0x00, "answered empty mask stays empty");
    Check(CorsairV2DpiStageMask(0xFFFFFFC3, refused) == 0x03, "answered mask limited to the stage range");
}

static void TestMergeTables()
{
    const unsigned int R = CORSAIR_V2_DPI_REFUSED;

    corsair_v2_dpi_table software;
    corsair_v2_dpi_table hardware;
    corsair_v2_dpi_table merged;

    /*---------------------------------------------------------*\
    | Field case: software mode answers only the index          |
    \*---------------------------------------------------------*/
    CorsairV2DpiTableRefused(&software);
    CorsairV2DpiTableRefused(&hardware);
    software.index      = 0;
    hardware.index      = 2;
    hardware.mask       = 0x07;
    hardware.values[0]  = 800;
    hardware.values[1]  = 1600;
    hardware.colors[0]  = 0x0000FF;

    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.index == 0, "software index preferred");
    Check(merged.mask == 0x07, "refused software mask filled from hardware");
    Check(merged.values[0] == 800 && merged.values[1] == 1600 && merged.values[2] == R, "stage DPI filled from hardware");
    Check(merged.colors[0] == 0x0000FF && merged.colors[1] == R, "stage color filled from hardware");

    /*---------------------------------------------------------*\
    | Software values win wherever answered                     |
    \*---------------------------------------------------------*/
    software.values[1]  = 3200;
    software.colors[0]  = 0x00FF00;
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.values[1] == 3200, "answered software stage DPI kept");
    Check(merged.colors[0] == 0x00FF00, "answered software color kept");

    /*---------------------------------------------------------*\
    | Refused index in software mode falls back to hardware     |
    \*---------------------------------------------------------*/
    software.index      = R;
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.index == 2, "refused software index filled from hardware");

    /*---------------------------------------------------------*\
    | A software mask leaves the software read untouched        |
    \*---------------------------------------------------------*/
    CorsairV2DpiTableRefused(&software);
    software.index      = 1;
    software.mask       = 0x03;
    software.values[0]  = 400;
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.mask == 0x03 && merged.index == 1, "answered software mask keeps the software read");
    Check(merged.values[0] == 400 && merged.values[1] == R, "answered software mask takes no hardware stage DPI");
    Check(merged.colors[0] == R, "answered software mask takes no hardware color");

    /*---------------------------------------------------------*\
    | Both refused: everything stays refused, so the stage DPI  |
    |   fallback and then host DPI off apply                    |
    \*---------------------------------------------------------*/
    CorsairV2DpiTableRefused(&software);
    CorsairV2DpiTableRefused(&hardware);
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.index == R && merged.mask == R, "both refused stays refused");
    Check(CorsairV2DpiStageMask(merged.mask, merged.values) == 0, "both refused gives no stage");

    /*---------------------------------------------------------*\
    | Hardware mask refused, hardware stage DPI present         |
    \*---------------------------------------------------------*/
    hardware.values[0]  = 800;
    hardware.values[3]  = 1600;
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(CorsairV2DpiStageMask(merged.mask, merged.values) == 0x09, "no mask anywhere uses the merged stage DPI");
}

static void TestIndicator()
{
    Check(CorsairV2DpiIndicatorDots(0, 3) == 1, "stage 0 lights one dot");
    Check(CorsairV2DpiIndicatorDots(1, 3) == 2, "stage 1 lights two dots");
    Check(CorsairV2DpiIndicatorDots(2, 3) == 3, "stage 2 lights three dots");
    Check(CorsairV2DpiIndicatorDots(4, 3) == 3, "dot count is capped at the dots the mouse has");
    Check(CorsairV2DpiIndicatorDots(-1, 3) == 0, "unknown stage lights no dot");

    Check(CorsairV2DpiColor(0x000000FF) == 0x000000FF, "red stays in the lowest byte");
    Check(CorsairV2DpiColor(0x00FF0000) == 0x00FF0000, "blue stays in the third byte");
    Check(CorsairV2DpiColor(0xFF00FF00) == 0x0000FF00, "top byte dropped");
}

int main()
{
    TestPressedButtons();
    TestNextStage();
    TestStageMask();
    TestMergeTables();
    TestIndicator();

    if(failures == 0)
    {
        printf("CorsairPeripheralV2DpiTest: all checks passed\n");
        return 0;
    }

    printf("CorsairPeripheralV2DpiTest: %d check(s) failed\n", failures);
    return 1;
}
