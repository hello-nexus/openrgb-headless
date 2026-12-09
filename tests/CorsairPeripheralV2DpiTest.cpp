/*---------------------------------------------------------*\
| CorsairPeripheralV2DpiTest.cpp                            |
|                                                           |
|   Checks the host DPI logic of the Corsair V2 mice:       |
|   button report parsing (subdevice, report type, press    |
|   edges), stepping through the enabled stages with and    |
|   without wrap, the stage mask with and without the       |
|   mouse's enabled stage mask, merging the software mode   |
|   read with the hardware mode read, the indicator dot     |
|   count and the stage color conversion, and the Nexus      |
|   host stage packet bodies (validation, wire bytes).      |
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
#include <vector>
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

    Check(CorsairV2DpiStageMask(R)          == 0x00, "refused mask gives no stage");
    Check(CorsairV2DpiStageMask(0x05)       == 0x05, "answered mask used");
    Check(CorsairV2DpiStageMask(0x00)       == 0x00, "answered empty mask stays empty");
    Check(CorsairV2DpiStageMask(0xFFFFFFC3) == 0x03, "answered mask limited to the stage range");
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
    | A software mask with a refused index takes the hardware   |
    |   index                                                   |
    \*---------------------------------------------------------*/
    CorsairV2DpiTableRefused(&software);
    software.mask       = 0x03;
    hardware.index      = 1;
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.index == 1 && merged.mask == 0x03, "answered software mask takes the hardware index when its own is refused");

    /*---------------------------------------------------------*\
    | Both refused: everything stays refused, so there are no   |
    |   mouse stages and the stages come from Nexus             |
    \*---------------------------------------------------------*/
    CorsairV2DpiTableRefused(&software);
    CorsairV2DpiTableRefused(&hardware);
    merged = CorsairV2DpiMergeTables(software, hardware);
    Check(merged.index == R && merged.mask == R, "both refused stays refused");
    Check(CorsairV2DpiStageMask(merged.mask) == 0, "both refused gives no stage");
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

static void PutEntry(std::vector<unsigned char>& body, unsigned int dpi, unsigned char r, unsigned char g, unsigned char b)
{
    body.push_back(dpi & 0xFF);
    body.push_back((dpi >> 8) & 0xFF);
    body.push_back((dpi >> 16) & 0xFF);
    body.push_back((dpi >> 24) & 0xFF);
    body.push_back(r);
    body.push_back(g);
    body.push_back(b);
    body.push_back(0);
}

static void TestHostStages()
{
    const corsair_v2_dpi_limits limits = { 100, 18000, 1, 6 };
    corsair_v2_host_stage       stages[6];

    /*---------------------------------------------------------*\
    | Wire bytes of a SET_STAGES body                           |
    \*---------------------------------------------------------*/
    std::vector<unsigned char> body = { 1, 2 };

    PutEntry(body, 800, 0x11, 0x22, 0x33);
    PutEntry(body, 18000, 0, 255, 0);
    Check(body.size() == 18, "two stage body is 18 bytes");
    Check(CorsairV2DpiParseStages(body.data(), (unsigned int)body.size(), &limits, stages) == 2, "valid body parsed");
    Check(stages[0].dpi == 800 && stages[1].dpi == 18000, "stage DPI parsed");
    Check(stages[0].color == 0x00332211, "stage color is 0x00BBGGRR");
    Check(stages[1].color == 0x0000FF00, "green stage color");

    std::vector<unsigned char> clear = { 1, 0 };
    Check(CorsairV2DpiParseStages(clear.data(), 2, &limits, stages) == 0, "empty list clears");

    /*---------------------------------------------------------*\
    | Rejected bodies                                           |
    \*---------------------------------------------------------*/
    Check(CorsairV2DpiParseStages(body.data(), 17, &limits, stages) == -1, "short body rejected");
    Check(CorsairV2DpiParseStages(body.data(), 19, &limits, stages) == -1, "long body rejected");
    Check(CorsairV2DpiParseStages(body.data(), 1, &limits, stages) == -1, "body without a count rejected");
    Check(CorsairV2DpiParseStages(nullptr, 0, &limits, stages) == -1, "empty body rejected");

    std::vector<unsigned char> version = body;
    version[0] = 2;
    Check(CorsairV2DpiParseStages(version.data(), (unsigned int)version.size(), &limits, stages) == -1, "unknown version rejected");

    std::vector<unsigned char> low = { 1, 1 };
    PutEntry(low, 99, 0, 0, 0);
    Check(CorsairV2DpiParseStages(low.data(), (unsigned int)low.size(), &limits, stages) == -1, "DPI below the minimum rejected");

    std::vector<unsigned char> high = { 1, 1 };
    PutEntry(high, 18001, 0, 0, 0);
    Check(CorsairV2DpiParseStages(high.data(), (unsigned int)high.size(), &limits, stages) == -1, "DPI above the maximum rejected");

    std::vector<unsigned char> many = { 1, 7 };
    for(int i = 0; i < 7; i++)
    {
        PutEntry(many, 800, 0, 0, 0);
    }
    Check(CorsairV2DpiParseStages(many.data(), (unsigned int)many.size(), &limits, stages) == -1, "more stages than the mouse has rejected");

    const corsair_v2_dpi_limits stepped = { 100, 1000, 50, 3 };
    std::vector<unsigned char> grid = { 1, 1 };
    PutEntry(grid, 125, 0, 0, 0);
    Check(CorsairV2DpiParseStages(grid.data(), (unsigned int)grid.size(), &stepped, stages) == -1, "DPI off the step grid rejected");
    grid = { 1, 1 };
    PutEntry(grid, 150, 0, 0, 0);
    Check(CorsairV2DpiParseStages(grid.data(), (unsigned int)grid.size(), &stepped, stages) == 1, "DPI on the step grid accepted");

    /*---------------------------------------------------------*\
    | GET_INFO reply bytes                                      |
    \*---------------------------------------------------------*/
    corsair_v2_host_stage host[2]       = { { 800, 0x00FFFF00 }, { 1600, 0x000000FF } };
    corsair_v2_host_stage defaults[1]   = { { 1000, 0x00FFFF00 } };
    std::vector<unsigned char> info;

    CorsairV2DpiBuildInfo(info, &limits, true, true, 1, host, 2, defaults, 1, nullptr, 0);
    Check(info.size() == 24 + 3 * 8, "info length");
    Check(info[0] == 1 && info[1] == 0x03 && info[2] == 6 && info[3] == 2, "info version, flags, max stages, count");
    const corsair_v2_dpi_limits big = { 100, 18000, 1, 200 };
    std::vector<unsigned char> capped;
    CorsairV2DpiBuildInfo(capped, &big, true, false, -1, nullptr, 0, nullptr, 0, nullptr, 0);
    Check(capped[2] == 6, "info max stages capped at the stage slots");
    Check(info[4] == 100 && info[8] == (18000 & 0xFF) && info[9] == (18000 >> 8) && info[12] == 1, "info limits");
    Check(info[16] == 1 && info[17] == 0 && info[18] == 0 && info[19] == 0, "info current stage");
    Check(info[20] == 0 && info[21] == 1, "info own and default counts");
    Check(info[24] == (800 & 0xFF) && info[25] == (800 >> 8) && info[28] == 0x00 && info[29] == 0xFF && info[30] == 0xFF, "info first host stage entry");
    Check(info[40] == (1000 & 0xFF) && info[41] == (1000 >> 8), "info default entry follows host entries");

    CorsairV2DpiBuildInfo(info, &limits, false, false, -1, nullptr, 0, nullptr, 0, host, 1);
    Check(info[1] == 0x00 && info[16] == 0xFF && info[19] == 0xFF, "unknown current stage is -1");
    Check(info[20] == 1 && info.size() == 24 + 8, "own stage entry reported");

    /*---------------------------------------------------------*\
    | Host stages step without wrap, a stage per entry          |
    \*---------------------------------------------------------*/
    unsigned int mask = (1u << 3) - 1;
    Check(CorsairV2DpiNextStage(0, mask, 1, false) == 1, "host up 0 -> 1");
    Check(CorsairV2DpiNextStage(2, mask, 1, false) == 2, "host up stops at the last stage");
    Check(CorsairV2DpiNextStage(0, mask, -1, false) == 0, "host down stops at the first stage");
    Check(CorsairV2DpiNextStage(0, 0, 1, false) == 0, "cleared stages stay put");
    Check(CorsairV2DpiIndicatorDots(0, 3) == 1 && CorsairV2DpiIndicatorDots(5, 3) == 3, "indicator dots follow the stage");

    /*---------------------------------------------------------*\
    | A black frame keeps the dots dark; any lit LED does not   |
    \*---------------------------------------------------------*/
    unsigned int frame[12] = { 0 };
    Check(CorsairV2DpiFrameIsBlack(frame, 12), "all zero frame is black");
    Check(CorsairV2DpiFrameIsBlack(frame, 0), "empty frame is black");
    frame[3] = 0x000001;
    Check(!CorsairV2DpiFrameIsBlack(frame, 12), "one lit LED is not black");

    /*---------------------------------------------------------*\
    | The parse never exceeds the stage slots, even when the    |
    |   device table claims more                                |
    \*---------------------------------------------------------*/
    const corsair_v2_dpi_limits large = { 100, 18000, 1, 200 };
    std::vector<unsigned char> seven = { 1, 7 };
    for(int i = 0; i < 7; i++)
    {
        PutEntry(seven, 800, 0, 0, 0);
    }
    Check(CorsairV2DpiParseStages(seven.data(), (unsigned int)seven.size(), &large, stages) == -1, "stage count above the slots rejected despite a larger table limit");
}

int main()
{
    TestPressedButtons();
    TestNextStage();
    TestStageMask();
    TestMergeTables();
    TestIndicator();
    TestHostStages();

    if(failures == 0)
    {
        printf("CorsairPeripheralV2DpiTest: all checks passed\n");
        return 0;
    }

    printf("CorsairPeripheralV2DpiTest: %d check(s) failed\n", failures);
    return 1;
}
