/*---------------------------------------------------------*\
| CorsairPeripheralV2DpiTest.cpp                            |
|                                                           |
|   Checks the host DPI logic of the Corsair V2 mice:       |
|   button report parsing (subdevice, report type, press    |
|   edges), stepping through the enabled stages with and    |
|   without wrap, the indicator dot count and the stage     |
|   color conversion.                                       |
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
    TestIndicator();

    if(failures == 0)
    {
        printf("CorsairPeripheralV2DpiTest: all checks passed\n");
        return 0;
    }

    printf("CorsairPeripheralV2DpiTest: %d check(s) failed\n", failures);
    return 1;
}
