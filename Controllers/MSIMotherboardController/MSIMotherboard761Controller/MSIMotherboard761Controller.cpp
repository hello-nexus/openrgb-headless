/*---------------------------------------------------------*\
| MSIMotherboard761Controller.cpp                           |
|                                                           |
|   Driver for MSI Mystic Light 761-byte motherboard        |
|                                                           |
|   Direct mode functionality has been implemented based on |
|   the SignalRGB project                                   |
|   (https://signalrgb.com/)                                |
|                                                           |
|   rom4ster                                    11 Jun 2025 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <vector>
#include "LogManager.h"
#include "MSIMotherboard761Controller.h"
#include "StringUtils.h"

#define NUM_CONFS sizeof(board_configs) / sizeof(mystic_light_761_config)
#define COLOR_BLACK {0, 0, 0}
#define IS_JARGB(X) (X == MSI_ZONE_JARGB_1 || X == MSI_ZONE_JARGB_2 || X == MSI_ZONE_JARGB_3)
#define GET_CHAR_PTR_REF(X) (unsigned char *) &(X)
#define ARRAY_ROW(X, Y) (get_zone_setup_index(X) * 16 + (Y))
#define ARRAY_ROW_RAW(X, Y) ((X) * 16 + (Y))
#define SETUP_ARRAY_SIZE 290

/*---------------------------------------------------------*\
| Unchanged headers are still resent this often so a        |
| firmware fallback or another writer gets repaired         |
\*---------------------------------------------------------*/
static const std::chrono::milliseconds kKeepaliveMs(1000);
static const double kTimingLogWindowSeconds     = 5.0;
static const unsigned int kInitialTimingWindows = 3;
static const unsigned int kMaxAnomalyBackoff    = 64;
static const double kAnomalyUpdateMs            = 500.0;

/*---------------------------------------------------------*\
| The board takes about 93 ms to accept each report, so an  |
| update writing three headers takes about 280 ms. A report |
| is slow for this controller past this budget.             |
\*---------------------------------------------------------*/
static const unsigned int kSlowReportMs         = 150;

static std::chrono::steady_clock::time_point DefaultSteadyClock()
{
    return(std::chrono::steady_clock::now());
}

static double ElapsedMs(std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end)
{
    return(std::chrono::duration<double, std::milli>(end - start).count());
}

static const char* msi_zone_label(MSI_ZONE zone)
{
    switch(zone)
    {
    case MSI_ZONE_JAF:      return "JAF";
    case MSI_ZONE_JARGB_1:  return "JARGB1";
    case MSI_ZONE_JARGB_2:  return "JARGB2";
    case MSI_ZONE_JARGB_3:  return "JARGB3";
    case MSI_ZONE_J_PIPE_1: return "JPIPE1";
    case MSI_ZONE_J_PIPE_2: return "JPIPE2";
    case MSI_ZONE_J_PIPE_3: return "JPIPE3";
    case MSI_ZONE_J_PIPE_4: return "JPIPE4";
    case MSI_ZONE_J_PIPE_5: return "JPIPE5";
    case MSI_ZONE_J_RGB_1:  return "JRGB1";
    case MSI_ZONE_J_RGB_2:  return "JRGB2";
    default:                return "UNKNOWN";
    }
}

struct mystic_light_761_config
{
    const std::string *                      name;                  // Name of the board
    int                                      numof_onboard_leds;    // number of onboard leds
    int                                      numof_pipe1_leds;      // number of pipe 1 leds (used in per LED mode only)
    int                                      numof_pipe2_leds;      // number of pipe 2 leds (used in per LED mode only)
    int                                      numof_JRGBs;           // number of supported JRGB headers (used in per LED mode only)
    const std::vector<MSI_ZONE>*             supported_zones;       // pointer to vector of supported zones
    MSIMotherboard761Controller::DIRECT_MODE per_led_mode;          // type of direct mode support
};

static const std::vector<MSI_ZONE> zone_set1 =
{
        MSI_ZONE_JAF,
        MSI_ZONE_JARGB_1,
        MSI_ZONE_JARGB_2,
        MSI_ZONE_JARGB_3,
};

static const std::vector<MSI_ZONE> zone_set2 =
{
    MSI_ZONE_JAF,
    MSI_ZONE_JARGB_1,
    MSI_ZONE_JARGB_2,
    MSI_ZONE_JARGB_3,
    MSI_ZONE_J_PIPE_1,
};

/*---------------------------------------------------------*\
| The IO Shield packet (0x06, Mystic Light's SelectAll)     |
| only lights the JPIPE areas switched on in the setup      |
| report. Boards whose own LEDs span several JPIPE areas    |
| list all of them here; J_PIPE_2 to J_PIPE_4 add no zone   |
| of their own, their LEDs belong to the IO Shield zone.    |
\*---------------------------------------------------------*/
static const std::vector<MSI_ZONE> zone_set3 =
{
    MSI_ZONE_JAF,
    MSI_ZONE_JARGB_1,
    MSI_ZONE_JARGB_2,
    MSI_ZONE_JARGB_3,
    MSI_ZONE_J_PIPE_1,
    MSI_ZONE_J_PIPE_2,
    MSI_ZONE_J_PIPE_3,
    MSI_ZONE_J_PIPE_4,
};

/*---------------------------------------------------------*\
| The GODLIKE MAX has the GODLIKE's 37 logo LEDs, but MSI   |
| Center switches on only JPIPE1 to JPIPE3 there. With      |
| JPIPE4 on as well (zone_set3), all of its LEDs go dark.   |
\*---------------------------------------------------------*/
static const std::vector<MSI_ZONE> zone_set4 =
{
    MSI_ZONE_JAF,
    MSI_ZONE_JARGB_1,
    MSI_ZONE_JARGB_2,
    MSI_ZONE_JARGB_3,
    MSI_ZONE_J_PIPE_1,
    MSI_ZONE_J_PIPE_2,
    MSI_ZONE_J_PIPE_3,
};

/*---------------------------------------------------------*\
| MS-7E56 boards expose JARGB headers only and have no JAF |
| header (setup readback leaves the JAF row zeroed).       |
\*---------------------------------------------------------*/
static const std::vector<MSI_ZONE> zone_set_no_jaf =
{
    MSI_ZONE_JARGB_1,
    MSI_ZONE_JARGB_2,
    MSI_ZONE_JARGB_3,
};

static const std::string board_names[] =
{
    "MSI MAG X870 TOMAHAWK WIFI (MS-7E51)",
    "MSI MAG B850M MORTAR WIFI (MS-7E61)",
    "MSI MPG B850I EDGE TI WIFI (MS-7E79)",
    "MSI X870 GAMING PLUS WIFI (MS-7E47)",
    "MSI B850 GAMING PLUS WIFI6E (MS-7E80)",
    "MSI B850M GAMING PLUS WIFI6E (MS-7E81)",
    "MSI MPG X870E CARBON WIFI (MS-7E49)",
    "MSI Z890 GAMING PLUS WIFI (MS-7E34)",
    "MSI Z890 GAMING PLUS WIFI6E (MS-7E34)",
    "MSI X870E GAMING PLUS WIFI (MS-7E70)",
    "MSI MAG X870E TOMAHAWK WIFI (MS-7E59)",
    "MSI PRO B850-P WIFI (MS-7E56)",
    "MSI B850M GAMING PLUS WIFI (MS-7E66)",
    "MSI PRO X870E-P WIFI (MS-7E70)",
    "MSI MPG X870I EDGE TI EVO WIFI (MS-7E50)",
    "MSI B850 GAMING PLUS WIFI (MS-7E56)",
    "MSI PRO X870-P WIFI (MS-7E47)",
    "MSI MPG X870E EDGE TI WIFI (MS-7E59)",
    "MSI MAG B850 TOMAHAWK MAX WIFI (MS-7E62)",
    "MSI PRO B850M-P WIFI (MS-7E71)",
    "MSI MAG Z890 TOMAHAWK WIFI (MS-7E32)",
    "MSI MPG B850 EDGE TI WIFI (MS-7E62)",
    "MSI PRO B850M-VC WIFI6E (MS-7E71)",
    "MSI MAG B850 TOMAHAWK WIFI (MS-7E53)",
    "MSI MEG Z890 UNIFY-X (MS-7E20)",
    "MSI PRO X870E-S EVO WIFI (MS-7E86)",
    "MSI MAG X870E GAMING MAX WIFI (MS-7E86)",
    "MSI PRO Z890-P WIFI (MS-7E34)",
    "MSI B850 GAMING PLUS WIFI PZ (MS-7E75)",
    "MSI MAG X870E TOMAHAWK MAX WIFI PZ (MS-7E84)",
    "MSI PRO B850M-A WIFI PZ (MS-7E78)",
    "MSI B850MPOWER (MS-7E83)",
    "MSI B840M GAMING WIFI6E (MS-7E76)",
    "MSI PRO B850M-A WIFI (MS-7E66)",
    "MSI PRO B850-S WIFI6E (MS-7E80)",
    "MSI B850M GAMING WIFI (MS-7E82)",
    "MSI PRO B850-S EVO WIFI (MS-7E97)",
    "MSI MEG X870E GODLIKE (MS-7E48)",
    "MSI MEG X870E GODLIKE MAX (MS-7E48)",
    "MSI B850M GAMING WIFI6E (MS-7E87)",
    "MSI PRO B850-VC EVO WIFI6E (MS-7E56)",
    "MSI PRO B840-P WIFI (MS-7E57)",
    "MSI MEG X870E ACE MAX (MS-7E85)",
    "MSI B850 GAMING PRO WIFI6E (MS-7E89)",
    "MSI PRO B860-P WIFI (MS-7E41)",
    "MSI MAG X870E TOMAHAWK MAX WIFI (MS-7E59)",
    "MSI MAG B550 TOMAHAWK WIFI (MS-7C91)"
};

static const mystic_light_761_config board_configs[] =
{
    { &(board_names[0]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI X870 TOMAHAWK WIFI
    { &(board_names[1]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI MAG B850M MORTAR WIFI
    { &(board_names[2]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI MPG B850I EDGE TI WIFI
    { &(board_names[3]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI X870 GAMING PLUS WIFI
    { &(board_names[4]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI B850 GAMING PLUS WIFI6E
    { &(board_names[5]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI B850M GAMING PLUS WIFI6E
    { &(board_names[6]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI MPG X870E CARBON WIFI
    { &(board_names[7]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI Z890 GAMING PLUS WIFI
    { &(board_names[8]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI Z890 GAMING PLUS WIFI 6E
    { &(board_names[9]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI X870E GAMING PLUS WIFI
    { &(board_names[10]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },      // MSI MAG X870E TOMAHAWK WIFI
    { &(board_names[11]), 0,  0,  0, 1, &zone_set_no_jaf, MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },   // MSI PRO B850-P WIFI (MS-7E56)
    { &(board_names[12]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850M GAMING PLUS WIFI
    { &(board_names[13]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO X870E-P WIFI
    { &(board_names[14]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MPG X870I EDGE TI EVO WIFI (MS-7E50)
    { &(board_names[15]), 0,  0,  0, 1, &zone_set_no_jaf, MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },   // MSI B850 GAMING PLUS WIFI (MS-7E56)
    { &(board_names[16]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO X870-P WIFI
    { &(board_names[17]), 0,  10, 0, 1, &zone_set2,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MPG X870E EDGE TI WIFI
    { &(board_names[18]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG B850 TOMAHAWK MAX WIFI
    { &(board_names[19]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850M-P WIFI (MS-7E71)
    { &(board_names[20]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG Z890 TOMAHAWK WIFI (MS-7E32)
    { &(board_names[21]), 0,  10, 0, 1, &zone_set2,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MPG B850 EDGE TI WIFI (MS-7E62)
    { &(board_names[22]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850M-VC WIFI6E (MS-7E71)
    { &(board_names[23]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG B850 TOMAHAWK WIFI (MS-7E53)
    { &(board_names[24]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MEG Z890 UNIFY-X (MS-7E20)
    { &(board_names[25]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO X870E-S EVO WIFI (MS-7E86)
    { &(board_names[26]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG X870E GAMING MAX WIFI (MS-7E86)
    { &(board_names[27]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO Z890-P WIFI (MS-7E34)
    { &(board_names[28]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850 GAMING PLUS WIFI PZ (MS-7E75)
    { &(board_names[29]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG X870E TOMAHAWK MAX WIFI PZ (MS-7E84)
    { &(board_names[30]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850M-A WIFI PZ (MS-7E78)
    { &(board_names[31]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850MPOWER (MS-7E83)
    { &(board_names[32]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B840M GAMING WIFI6E (MS-7E76)
    { &(board_names[33]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850M-A WIFI (MS-7E66)
    { &(board_names[34]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850-S WIFI6E (MS-7E80)
    { &(board_names[35]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850M GAMING WIFI (MS-7E82)
    { &(board_names[36]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B850-S EVO WIFI (MS-7E97)
    { &(board_names[37]), 0,  37, 0, 1, &zone_set3,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MEG X870E GODLIKE (MS-7E48)
    { &(board_names[38]), 0,  37, 0, 1, &zone_set4,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MEG X870E GODLIKE MAX (MS-7E48)
    { &(board_names[39]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850M GAMING WIFI6E (MS-7E87)
    { &(board_names[40]), 0,  0,  0, 1, &zone_set_no_jaf, MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },   // MSI PRO B850-VC EVO WIFI6E (MS-7E56)
    { &(board_names[41]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B840-P WIFI (MS-7E57)
    { &(board_names[42]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MEG X870E ACE MAX (MS-7E85)
    { &(board_names[43]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI B850 GAMING PRO WIFI6E (MS-7E89)
    { &(board_names[44]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI PRO B860-P WIFI (MS-7E41)
    { &(board_names[45]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG X870E TOMAHAWK MAX WIFI (MS-7E59)
    { &(board_names[46]), 0,  0,  0, 1, &zone_set1,  MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED },     // MSI MAG B550 TOMAHAWK WIFI (MS-7C91)
};

enum MSI_ZONE setup_map [] =
    {
        MSI_ZONE_JARGB_1,
        MSI_ZONE_JARGB_2,
        MSI_ZONE_JARGB_3,
        MSI_ZONE_JAF,
        MSI_ZONE_J_PIPE_1,
        MSI_ZONE_J_PIPE_2,
        MSI_ZONE_J_PIPE_3,
        MSI_ZONE_J_PIPE_4,
        MSI_ZONE_J_PIPE_5,
        MSI_ZONE_J_RGB_1,
        MSI_ZONE_J_RGB_2,
        MSI_ZONE_ON_BOARD_LED_0,
        MSI_ZONE_ON_BOARD_LED_1,
        MSI_ZONE_ON_BOARD_LED_2,
        MSI_ZONE_ON_BOARD_LED_3,
        MSI_ZONE_ON_BOARD_LED_4,
        MSI_ZONE_ON_BOARD_LED_5,

};

int get_zone_setup_index(MSI_ZONE index)
{
    int size = sizeof(setup_map) / sizeof(setup_map[0]);
    for(int i = 0; i < size; i++)
    {
        if(setup_map[i] == index)
        {
            return i;
        }
    }
    return -1;
}

// Copying from signal plugin
// DO NOT MODIFY THIS ARRAY DIRECTLY, MAKE COPY
unsigned char initial_setup_array[] =
{
    0x50,
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x15, 0x78, //JARGB 1
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x15, 0x78, //JARGB 2
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x15, 0x78, //JARGB 3
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x15, 0x78, //JAF //Fans go here with the weird connector
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x95, 0x1E, //JPIPE1
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //JPIPE2
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x95, 0x1E, //JPIPE3
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //JPIPE4
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //JPIPE5
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x95, 0x1E, //JRGB1
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //JRGB2
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard1
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard2
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard3
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard4
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard5
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x94, 0x1E, //Onboard6
    0x09, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x95, 0x1E, //Select all?
    0x00
};

unsigned char * initializer_array()
{
    unsigned char * arr = (unsigned char *) malloc(SETUP_ARRAY_SIZE);
    for(int i = 0; i < SETUP_ARRAY_SIZE; i++)
    {
        arr[i] = initial_setup_array[i];
    }
    return arr;
}

static bool read_current_setup
    (
    hid_device *            dev,
    unsigned char *         out_setup,
    const std::string &     name
    )
{
    /* The buffer must hold the device's largest feature report or the read fails. */
    unsigned char current[1024];
    memset(current, 0, sizeof(current));
    current[0] = initial_setup_array[0];

    int res = hid_get_feature_report(dev, current, sizeof(current));

    if((res < SETUP_ARRAY_SIZE) || (current[0] != initial_setup_array[0]))
    {
        LOG_WARNING("[%s] setup readback unusable (%i bytes)", name.c_str(), res);
        return false;
    }

    std::string headers;
    char        hex[16];

    for(int i = 0; i < 18; i++)
    {
        snprintf(hex, sizeof(hex), " %02X%02X", current[ARRAY_ROW_RAW(i, 1)], current[ARRAY_ROW_RAW(i, 2)]);
        headers.append(hex);
    }

    memcpy(out_setup, current, SETUP_ARRAY_SIZE);
    out_setup[SETUP_ARRAY_SIZE - 1] = 0x00;

    LOG_WARNING("[%s] setup readback %i bytes, row headers:%s", name.c_str(), res, headers.c_str());
    return true;
}

void init_packet(FeaturePacket_Zone_761 * packet)
{
    packet->dirty         = true;
    packet->packet.fixed1 = 0x09;
    packet->packet.fixed2 = 0x00;
    packet->packet.fixed3 = 0x00;
    packet->packet.hdr2   = 240;

    for(int i = 0; i < NUM_LEDS_761; i++)
    {
        packet->packet.colors[i] = 0x0;
    }

}

MSIMotherboard761Controller::MSIMotherboard761Controller(hid_device* handle, const char* path, std::string dev_name)
{
    dev                                             = handle;
    location                                        = path;
    name                                            = dev_name;

    data                                            = nullptr;
    setup_data                                      = nullptr;
    setup_dirty                                     = false;
    direct_mode_active_                             = false;
    memset(configured_led_count_, 0, sizeof(configured_led_count_));
    memset(led_count_configured_, 0, sizeof(led_count_configured_));
    numof_pipe1_leds                                = 0;
    numof_jrgbs_                                    = 0;
    numof_onboard_leds_                             = 0;

    board_dirty                                     = false;
    last_board_sent                                 = std::chrono::steady_clock::time_point();
    memset(board_colors, 0, sizeof(board_colors));
    memset(board_color_set, 0, sizeof(board_color_set));
    memset(board_claimed, 0, sizeof(board_claimed));

    clock_fn                                        = &DefaultSteadyClock;
    timing_keepalives                               = 0;
    timing_failures                                 = 0;
    timing_last_error                               = 0;
    timing_windows_logged                           = 0;
    timing_anomaly_stride                           = 1;
    timing_anomaly_skipped                          = 0;
    timing_window_start                             = Now();
    update_reports                                  = 0;
    slow_update_budget_ms                           = kSlowReportMs;

    const mystic_light_761_config * board_config    = nullptr;
    for(std::size_t i = 0; i < NUM_CONFS; i++)
    {
        if(*(board_configs[i].name) == name)
        {
            board_config = &board_configs[i];
            break;
        }
    }

    if(board_config != nullptr)
    {
        board_name          = *(board_config->name);
        supported_zones     = (std::vector<MSI_ZONE>*) board_config->supported_zones;
        numof_pipe1_leds    = board_config->numof_pipe1_leds;
        numof_jrgbs_        = board_config->numof_JRGBs;
        numof_onboard_leds_ = board_config->numof_onboard_leds;

        /*-------------------------------------------------*\
        | The CARBON has lit areas on rows no header or     |
        | zone covers. Which one is which is unknown, so    |
        | they are exposed under their row names            |
        \*-------------------------------------------------*/
        if((board_config->name == &(board_names[6])) && (numof_pipe1_leds == 0))
        {
            board_zones.push_back(MSI_ZONE_J_PIPE_1);
            board_zones.push_back(MSI_ZONE_J_PIPE_3);
            board_zones.push_back(MSI_ZONE_J_RGB_1);
        }

        unsigned int max    = 0;

        for(std::size_t i = 0; i < board_config->supported_zones[0].size(); i++)
        {
            unsigned int curr_val = (unsigned int) (board_config->supported_zones[0][i]);

            if(curr_val > max)
            {
                max = curr_val;
            }
        }

        /*-------------------------------------------------*\
        | Need to send configuration to board               |
        \*-------------------------------------------------*/
        unsigned char * conf_arr = initializer_array();

        /*-------------------------------------------------*\
        | First set everything off                          |
        \*-------------------------------------------------*/
        if(!IsZoneSupported(MSI_ZONE_JAF))
        {
            for(int col = 1; col <= 16; col++)
            {
                conf_arr[ARRAY_ROW(MSI_ZONE_JAF, col)] = 0x00;
            }
        }

        for(int i = 4; i < 17; i++)
        {
            conf_arr[ARRAY_ROW_RAW(i, 1)]  = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 2)]  = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 6)]  = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 10)] = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 11)] = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 12)] = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 13)] = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 14)] = 0x00;
            conf_arr[ARRAY_ROW_RAW(i, 15)] = 0x00;
        }

        for(std::size_t i = 0; i < supported_zones->size(); i++)
        {
            MSI_ZONE supp_zone = (*supported_zones)[i];
            ZoneConfig conf;
            conf.msi_zone = supp_zone;
            /*---------------------------------------------*\
            | Turn on relevant zones (0-3 are always        |
            | active)                                       |
            \*---------------------------------------------*/
            if(get_zone_setup_index(supp_zone) > 3)
            {
                conf_arr[ARRAY_ROW(supp_zone,1 )] = 0x09;
                conf_arr[ARRAY_ROW(supp_zone,2 )] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,6 )] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,10)] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,11)] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,12)] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,13)] = 0xFF;
                conf_arr[ARRAY_ROW(supp_zone,14)] = 0x03;
                conf_arr[ARRAY_ROW(supp_zone,15)] = 0x95;
            }
            ZoneData * dat = new ZoneData;
            conf.zone_data = dat;
            zone_configs.push_back(conf);
        }

        if(dev)
        {
            ReadName();
            ReadFwVersion();
            ReadSettings();

            /* Keep the board's current setup rows untouched until a mode is selected. */
            unsigned char readback[SETUP_ARRAY_SIZE];
            if(read_current_setup(dev, readback, name))
            {
                pre_init_setup_.assign(readback, readback + SETUP_ARRAY_SIZE);
                pre_init_setup_[SETUP_ARRAY_SIZE - 1] = 0x00;
                memcpy(conf_arr, readback, SETUP_ARRAY_SIZE);
                conf_arr[SETUP_ARRAY_SIZE - 1] = 0x00;
            }

            std::string zone_list;
            for(std::size_t i = 0; i < supported_zones->size(); i++)
            {
                if(i > 0)
                {
                    zone_list.append(",");
                }
                zone_list.append(msi_zone_label((*supported_zones)[i]));
            }

            data                        = new FeaturePacket_761;

            data->jaf.zone              = MSI_ZONE_JAF;
            data->jargb1.zone           = MSI_ZONE_JARGB_1;
            data->jargb2.zone           = MSI_ZONE_JARGB_2;
            data->jargb3.zone           = MSI_ZONE_JARGB_3;
            data->jpipe1.zone           = MSI_ZONE_J_PIPE_1;

            data->jaf.packet.hdr0       = 0x08;
            data->jargb1.packet.hdr0    = 0x04;
            data->jargb2.packet.hdr0    = 0x04;
            data->jargb3.packet.hdr0    = 0x04;
            data->jpipe1.packet.hdr0    = 0x06;

            data->jaf.packet.hdr1       = 0x00;
            data->jargb1.packet.hdr1    = 0x00;
            data->jargb2.packet.hdr1    = 0x01;
            data->jargb3.packet.hdr1    = 0x02;
            data->jpipe1.packet.hdr1    = 0x00;

            init_packet(&data->jaf);
            init_packet(&data->jargb1);
            init_packet(&data->jargb2);
            init_packet(&data->jargb3);
            init_packet(&data->jpipe1);
            data->jpipe1.packet.hdr2 = numof_pipe1_leds;
            if(!IsZoneSupported(MSI_ZONE_JAF))
            {
                data->jaf.dirty = false;
            }

            setup_data = conf_arr;

            if(!pre_init_setup_.empty())
            {
                for(std::size_t i = 0; i < supported_zones->size(); i++)
                {
                    int row = GetEffectiveRowIndex((*supported_zones)[i]);
                    if((row >= 0) && (setup_data[ARRAY_ROW_RAW(row, 1)] == MSI_761_MODE_DIRECT))
                    {
                        direct_mode_active_ = true;
                        break;
                    }
                }
            }

            LOG_WARNING("[MSI761] init: board=%s zones(%u)=[%s] jpipe1_leds=%d direct=%d",
                        board_name.c_str(),
                        (unsigned int)supported_zones->size(),
                        zone_list.c_str(),
                        numof_pipe1_leds,
                        direct_mode_active_ ? 1 : 0);
        }

        setup_data  = conf_arr;
        setup_dirty = false;

        if(dev)
        {
            board_last_sent.assign(conf_arr, conf_arr + SETUP_ARRAY_SIZE);
        }
    }
    else
    {
        throw std::runtime_error(BOARD_UNSUPPORTED_ERROR);
    }

}

MSIMotherboard761Controller::~MSIMotherboard761Controller()
{
    hid_close(dev);

    if(data)
    {
        delete data;
        data = nullptr;
    }

    if(setup_data)
    {
        free(setup_data);
        setup_data = nullptr;
    }

    for(ZoneConfig& zone : zone_configs)
    {
        if(zone.zone_data)
        {
            delete zone.zone_data;
            zone.zone_data = nullptr;
        }
    }
    zone_configs.clear();
}

static bool encode_hw_row
    (
    unsigned char*              row_bytes,
    MSI_761_MODE                mode,
    unsigned char               speed,
    unsigned char               brightness,
    bool                        rainbow_color,
    bool                        direction,
    const std::vector<Color>&   colors,
    bool                        follow_select_all,
    unsigned char               led_count
    )
{
    unsigned char clamped_spd = (speed > 2) ? 2 : speed;
    unsigned char clamped_bri = brightness;
    if(clamped_bri < 1)
    {
        clamped_bri = 1;
    }
    else if(clamped_bri > 5)
    {
        clamped_bri = 5;
    }

    static const unsigned char kPresetPalette[4][3] =
    {
        { 0xFF, 0x00, 0x00 },
        { 0x00, 0xFF, 0x00 },
        { 0x00, 0x00, 0xFF },
        { 0xFF, 0xFF, 0xFF },
    };

    unsigned char row_colors[4][3];
    memset(row_colors, 0, sizeof(row_colors));

    unsigned char cc  = 0x00;
    unsigned char opt = 0x00;

    switch(mode)
    {
        case MSI_761_MODE_OFF:
            cc  = 0x00;
            opt = 0x35;
            break;

        case MSI_761_MODE_WAVE:
            memcpy(row_colors, kPresetPalette, sizeof(row_colors));
            cc  = 0x03;
            opt = (unsigned char)(((clamped_bri & 0x07) << 2) | (clamped_spd & 0x03));
            break;

        case MSI_761_MODE_STEADY:
            if(!colors.empty())
            {
                row_colors[0][0] = colors[0].R;
                row_colors[0][1] = colors[0].G;
                row_colors[0][2] = colors[0].B;
            }
            cc  = 0x00;
            opt = (unsigned char)(0x20 | ((clamped_bri & 0x07) << 2) | 0x01);
            break;

        case MSI_761_MODE_FLAME:
            if(!colors.empty())
            {
                row_colors[0][0] = colors[0].R;
                row_colors[0][1] = colors[0].G;
                row_colors[0][2] = colors[0].B;
                const Color& c2  = (colors.size() > 1) ? colors[1] : colors[0];
                row_colors[1][0] = c2.R;
                row_colors[1][1] = c2.G;
                row_colors[1][2] = c2.B;
            }
            cc  = 0x01;
            opt = (unsigned char)(0x20 | ((clamped_bri & 0x07) << 2) | (clamped_spd & 0x03));
            break;

        case MSI_761_MODE_LIGHTNING:
            if(!colors.empty())
            {
                row_colors[0][0] = colors[0].R;
                row_colors[0][1] = colors[0].G;
                row_colors[0][2] = colors[0].B;
            }
            cc  = 0x00;
            opt = (unsigned char)(0x20 | ((clamped_bri & 0x07) << 2) | (clamped_spd & 0x03));
            break;

        case MSI_761_MODE_METEOR:
            cc = 0x03;
            if(rainbow_color)
            {
                memcpy(row_colors, kPresetPalette, sizeof(row_colors));
            }
            else if(!colors.empty())
            {
                for(int c = 0; c < 4; c++)
                {
                    row_colors[c][0] = colors[0].R;
                    row_colors[c][1] = colors[0].G;
                    row_colors[c][2] = colors[0].B;
                }
            }
            opt = (unsigned char)((direction ? 0x40 : 0x00)
                                | (rainbow_color ? 0x00 : 0x20)
                                | ((clamped_bri & 0x07) << 2)
                                | (clamped_spd & 0x03));
            break;

        default:
            return false;
    }

    if(follow_select_all)
    {
        opt |= 0x80;
    }

    row_bytes[0] = (unsigned char)mode;
    for(int c = 0; c < 4; c++)
    {
        row_bytes[1 + c * 3 + 0] = row_colors[c][0];
        row_bytes[1 + c * 3 + 1] = row_colors[c][1];
        row_bytes[1 + c * 3 + 2] = row_colors[c][2];
    }
    row_bytes[13] = cc;
    row_bytes[14] = opt;
    row_bytes[15] = led_count;
    return true;
}

void MSIMotherboard761Controller::SetMode
    (
    MSI_ZONE                    zone,
    MSI_761_MODE                mode,
    unsigned char               speed,
    unsigned char               brightness,
    bool                        rainbow_color,
    bool                        direction,
    const std::vector<Color>&   colors
    )
{
    int idx = get_zone_setup_index(zone);
    if((idx < 0) || !setup_data)
    {
        return;
    }

    if(mode == MSI_761_MODE_DIRECT)
    {
        static const unsigned char kDirectPalette[4][3] =
        {
            { 0xFF, 0x00, 0x00 },
            { 0x00, 0xFF, 0x00 },
            { 0x00, 0x00, 0xFF },
            { 0xFF, 0xFF, 0xFF },
        };
        setup_data[ARRAY_ROW_RAW(idx, 1)] = MSI_761_MODE_DIRECT;
        for(int c = 0; c < 4; c++)
        {
            setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 0)] = kDirectPalette[c][0];
            setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 1)] = kDirectPalette[c][1];
            setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 2)] = kDirectPalette[c][2];
        }
        setup_data[ARRAY_ROW_RAW(idx, 14)] = 0x03;
        setup_data[ARRAY_ROW_RAW(idx, 15)] = (idx <= 3) ? 0x15 : 0x95;
        setup_dirty = true;
        return;
    }

    if(encode_hw_row(&setup_data[ARRAY_ROW_RAW(idx, 1)], mode, speed, brightness, rainbow_color, direction, colors, false, GetHardwareLedCount(idx)))
    {
        setup_dirty = true;
    }
}

void MSIMotherboard761Controller::SetBoardMode
    (
    MSI_761_MODE                mode,
    unsigned char               speed,
    unsigned char               brightness,
    bool                        rainbow_color,
    bool                        direction,
    const std::vector<Color>&   colors
    )
{
    if(!setup_data || (mode == MSI_761_MODE_DIRECT))
    {
        return;
    }

    /* Unbacked rows match Direct, except readback Direct rows stay off; backed rows and select-all carry the hardware effect. */
    ApplyDirectModeRows(true);

    for(int r = 0; r < 17; r++)
    {
        if(IsZoneExposed(setup_map[r]))
        {
            SetMode(setup_map[r], mode, speed, brightness, rainbow_color, direction, colors);
        }
        else if(IsRowBackedForHardwareMode(r))
        {
            encode_hw_row(&setup_data[ARRAY_ROW_RAW(r, 1)], mode, speed, brightness, rainbow_color, direction, colors, true, GetHardwareLedCount(r));
        }
    }

    encode_hw_row(&setup_data[ARRAY_ROW_RAW(17, 1)], mode, speed, brightness, rainbow_color, direction, colors, true, 0xFF);
    setup_dirty = true;

    board_dirty = false;
    memset(board_claimed, 0, sizeof(board_claimed));
    memset(board_color_set, 0, sizeof(board_color_set));
    memset(board_colors, 0, sizeof(board_colors));
}

bool MSIMotherboard761Controller::CommitSetup
    (
    bool save_to_flash
    )
{
    if(!dev || !setup_data)
    {
        return false;
    }

    if(save_to_flash)
    {
        if(direct_mode_active_)
        {
            LOG_WARNING("[MSI761] flash save refused: Direct mode is active");
            return false;
        }
        if(pre_init_setup_.size() != SETUP_ARRAY_SIZE)
        {
            LOG_WARNING("[%s] setup readback unavailable, skipping flash save", name.c_str());
            return false;
        }
        for(int r = 0; r < 18; r++)
        {
            if(setup_data[ARRAY_ROW_RAW(r, 1)] == MSI_761_MODE_DIRECT)
            {
                LOG_WARNING("[MSI761] flash save refused: setup row %d is Direct", r);
                return false;
            }
        }
    }

    setup_data[SETUP_ARRAY_SIZE - 1] = save_to_flash ? 0x01 : 0x00;
    int res = hid_send_feature_report(dev, setup_data, SETUP_ARRAY_SIZE);
    setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;
    slow_update_budget_ms = kSlowReportMs;

    if(res < 0)
    {
        LOG_ERROR("[%s]: failed to commit setup (save=%d)", name.c_str(), save_to_flash ? 1 : 0);
        return false;
    }

    if(save_to_flash)
    {
        LOG_WARNING("[MSI761] flash save sent: row 17 mode=0x%02X", setup_data[ARRAY_ROW_RAW(17, 1)]);
    }

    setup_dirty = false;
    board_last_sent.assign(setup_data, setup_data + SETUP_ARRAY_SIZE);

    return true;
}

std::string MSIMotherboard761Controller::GetDeviceName()
{
    return name;
}

std::string MSIMotherboard761Controller::GetFWVersion()
{
    return std::string("AP/LD ").append(version_aprom).append(" / ").append(version_ldrom);
}

std::string MSIMotherboard761Controller::GetDeviceLocation()
{
    return("HID: " + location);
}

std::string MSIMotherboard761Controller::GetSerial()
{
    wchar_t serial_string[128];
    int ret = hid_get_serial_number_string(dev, serial_string, 128);

    if(ret != 0)
    {
        return("");
    }

    return(StringUtils::wstring_to_string(serial_string));
}

bool MSIMotherboard761Controller::ReadSettings()
{
    /*-----------------------------------------------------*\
    | Read packet from hardware, return true if successful  |
    \*-----------------------------------------------------*/
    unsigned char buffer [500];
    buffer[0] = 0x51;
    return (hid_get_feature_report(dev, buffer, 500)) > 0 ;
}

void MSIMotherboard761Controller::SetClockForTesting(ClockFn fn)
{
    clock_fn            = (fn != nullptr) ? fn : &DefaultSteadyClock;
    timing_window_start = Now();
}

std::chrono::steady_clock::time_point MSIMotherboard761Controller::Now() const
{
    return(clock_fn());
}

bool MSIMotherboard761Controller::Update
    (
    bool save
    )
{
    if(!direct_mode_active_)
    {
        if(save || setup_dirty)
        {
            return CommitSetup(false);
        }
        return true;
    }

    bool flag = true;
    FeaturePacket_Zone_761* packets[] = { &data->jaf, &data->jargb1, &data->jargb2, &data->jargb3, &data->jpipe1 };
    std::chrono::steady_clock::time_point now = Now();

    if(timing_update.count == 0)
    {
        timing_window_start = now;
    }

    update_reports = 0;

    SendConfiguration();
    SendBoardRows(now);

    /*-----------------------------------------------------*\
    | Clean headers due a keepalive take turns, oldest      |
    | first, one per update, so their reports do not stall  |
    | a single update                                       |
    \*-----------------------------------------------------*/
    int keepalive_index = -1;

    for(unsigned int i = 0; i < sizeof(packets) / sizeof(packets[0]); i++)
    {
        bool unused = !IsZoneSupported(packets[i]->zone)
                   || ((packets[i]->zone == MSI_ZONE_J_PIPE_1) && (numof_pipe1_leds == 0));

        if(!unused && !packets[i]->dirty && ((now - last_sent[i]) >= kKeepaliveMs)
        && ((keepalive_index == -1) || (last_sent[i] < last_sent[keepalive_index])))
        {
            keepalive_index = (int)i;
        }
    }

    /*-----------------------------------------------------*\
    | Only send changed zones, plus a keepalive. Each       |
    | report is slow, so resending unchanged headers caps   |
    | the update rate, and on boards with JPIPE1 updating   |
    | onboard LEDs would clear the headers.                 |
    \*-----------------------------------------------------*/
    for(unsigned int i = 0; i < sizeof(packets) / sizeof(packets[0]); i++)
    {
        FeaturePacket_Zone_761* packet = packets[i];

        if(!IsZoneSupported(packet->zone)
        || ((packet->zone == MSI_ZONE_J_PIPE_1) && (numof_pipe1_leds == 0)))
        {
            continue;
        }

        bool is_keepalive = !packet->dirty && ((int)i == keepalive_index);

        if(!packet->dirty && !is_keepalive)
        {
            continue;
        }

        std::chrono::steady_clock::time_point send_start = Now();
        int res = hid_send_feature_report(dev, GET_CHAR_PTR_REF(packet->packet), sizeof(FeaturePacket_PerLED_761));
        timing_header[i].Add(ElapsedMs(send_start, Now()));
        update_reports++;

        if(is_keepalive)
        {
            timing_keepalives++;
        }

        if(res < 0)
        {
            timing_failures++;
            timing_last_error = res;
            flag = false;
        }
        else
        {
            packet->dirty = false;
            last_sent[i]  = now;
        }
    }

    timing_update.Add(ElapsedMs(now, Now()));
    slow_update_budget_ms = ((update_reports > 0) ? update_reports : 1) * kSlowReportMs;
    LogWriteTiming();

    return flag;
}

unsigned int MSIMotherboard761Controller::GetSlowUpdateBudgetMs()
{
    return(slow_update_budget_ms.load());
}

/*---------------------------------------------------------*\
| Bounded per-header write timing summary at LOG_WARNING so |
| it appears in default support bundles without flooding    |
| steady-state logs: logs the initial startup/mode-change   |
| windows, then only when a write fails or latency spikes.  |
\*---------------------------------------------------------*/
void MSIMotherboard761Controller::LogWriteTiming()
{
    std::chrono::steady_clock::time_point now = Now();
    double window_s = std::chrono::duration<double>(now - timing_window_start).count();

    if(window_s < kTimingLogWindowSeconds)
    {
        return;
    }

    bool is_anomaly = (timing_failures > 0) || (timing_update.max_ms >= kAnomalyUpdateMs);
    bool should_log = false;

    if(timing_windows_logged < kInitialTimingWindows)
    {
        should_log = true;
        timing_windows_logged++;
        if(!is_anomaly)
        {
            timing_anomaly_stride  = 1;
            timing_anomaly_skipped = 0;
        }
    }
    else if(is_anomaly)
    {
        if(timing_anomaly_skipped == 0)
        {
            should_log             = true;
            timing_anomaly_skipped = timing_anomaly_stride;
            if(timing_anomaly_stride < kMaxAnomalyBackoff)
            {
                timing_anomaly_stride *= 2;
            }
        }
        else
        {
            timing_anomaly_skipped--;
        }
    }
    else
    {
        timing_anomaly_stride  = 1;
        timing_anomaly_skipped = 0;
    }

    if(should_log)
    {
        static const char* const kHeaderNames[5] = { "jaf", "jargb1", "jargb2", "jargb3", "jpipe1" };
        const FeaturePacket_Zone_761* packets[5] = { &data->jaf, &data->jargb1, &data->jargb2, &data->jargb3, &data->jpipe1 };
        std::string headers;
        char entry[64];

        for(unsigned int i = 0; i < 5; i++)
        {
            if(!IsZoneSupported(packets[i]->zone)
            || ((packets[i]->zone == MSI_ZONE_J_PIPE_1) && (numof_pipe1_leds == 0)))
            {
                continue;
            }
            snprintf(entry, sizeof(entry), " %s=%u(%.1fms,%uLED)",
                     kHeaderNames[i],
                     timing_header[i].count,
                     timing_header[i].Avg(),
                     (unsigned int)packets[i]->packet.hdr2);
            headers.append(entry);
        }

        LOG_WARNING("[MSI761] timing: board=%s updates=%u/%.1fs (%.1f/s) DeviceUpdateLEDs_ms=%.1f/%.1f/%.1f keepalives=%u failures=%u(last=%d)%s",
                    board_name.c_str(),
                    timing_update.count,
                    window_s,
                    timing_update.count / window_s,
                    timing_update.min_ms,
                    timing_update.Avg(),
                    timing_update.max_ms,
                    timing_keepalives,
                    timing_failures,
                    timing_last_error,
                    headers.c_str());
    }

    timing_update = MSI761WriteStat();
    for(unsigned int i = 0; i < 5; i++)
    {
        timing_header[i] = MSI761WriteStat();
    }
    timing_keepalives   = 0;
    timing_failures     = 0;
    timing_last_error   = 0;
    timing_window_start = now;
}

void MSIMotherboard761Controller::SetZoneColor
    (
    MSI_ZONE        zone,
    unsigned char   red1,
    unsigned char   grn1,
    unsigned char   blu1,
    unsigned char   red2,
    unsigned char   grn2,
    unsigned char   blu2
    )
{
    for(std::size_t i = 0; i < zone_configs.size(); i++)
    {
        if(zone_configs[i].msi_zone == zone)
        {
            zone_configs[i].zone_data->color.R = red1;
            zone_configs[i].zone_data->color.G = grn1;
            zone_configs[i].zone_data->color.B = blu1;
            zone_configs[i].zone_data->color2.R = red2;
            zone_configs[i].zone_data->color2.G = grn2;
            zone_configs[i].zone_data->color2.B = blu2;
        }
    }
}

void set_data_color(FeaturePacket_Zone_761 * packet, std::size_t index, unsigned char color_val)
{
    if(packet == nullptr)
    {
        return;
    }
    packet->packet.colors[index] = color_val;
}

void MSIMotherboard761Controller::SetLedColor
    (
    MSI_ZONE        zone,
    std::size_t     index,
    unsigned char   red,
    unsigned char   grn,
    unsigned char   blu
    )
{
    for(std::size_t i = 0; i < board_zones.size(); i++)
    {
        if(board_zones[i] == zone)
        {
            SetBoardZoneColor(zone, red, grn, blu);
            return;
        }
    }

    if(!IsZoneSupported(zone))
    {
        return;
    }

    FeaturePacket_Zone_761 * ptr = nullptr;
    switch(zone)
    {
    case MSI_ZONE_JAF:
        ptr = &data->jaf;
        break;
    case MSI_ZONE_JARGB_1:
        ptr = &data->jargb1;
        break;
    case MSI_ZONE_JARGB_2:
        ptr = &data->jargb2;
        break;
    case MSI_ZONE_JARGB_3:
        ptr = &data->jargb3;
        break;
    case MSI_ZONE_J_PIPE_1:
        ptr = &data->jpipe1;
        break;
    default:
        break;
    }

    std::size_t candidate_index = (index * 3);

    if((ptr != nullptr) && (index < GetMaxDirectLeds(zone)))
    {
        unsigned char * color = &ptr->packet.colors[candidate_index];

        if((color[0] != red) || (color[1] != grn) || (color[2] != blu))
        {
            set_data_color(ptr, candidate_index,     red);
            set_data_color(ptr, candidate_index + 1, grn);
            set_data_color(ptr, candidate_index + 2, blu);
            ptr->dirty = true;
        }
    }
}

ZoneData *MSIMotherboard761Controller::GetZoneData
    (
    FeaturePacket_761&  /*data_packet*/,
    MSI_ZONE            zone
    )
{
    for(std::size_t i = 0; i < zone_configs.size(); i++)
    {
        if(zone_configs[i].msi_zone == zone)
        {
            return zone_configs[i].zone_data;
        }
    }

    return nullptr;
}

Color *MSIMotherboard761Controller::GetPerLedZoneData
    (
    MSI_ZONE  zone
    )
{
    return &(GetZoneData(*data, zone)->color);
}

RainbowZoneData *MSIMotherboard761Controller::GetRainbowZoneData
    (
    MSI_ZONE /*zone*/
    )
{
    return nullptr;
}

bool MSIMotherboard761Controller::ReadFwVersion()
{
    return true;
}
void MSIMotherboard761Controller::ReadName()
{
    wchar_t tname[256];

    /*-----------------------------------------------------*\
    | Get the manufacturer string from HID                  |
    \*-----------------------------------------------------*/
    hid_get_manufacturer_string(dev, tname, 256);

    /*-----------------------------------------------------*\
    | Convert to std::string                                |
    \*-----------------------------------------------------*/
    name = StringUtils::wstring_to_string(tname);

    /*-----------------------------------------------------*\
    | Get the product string from HID                       |
    \*-----------------------------------------------------*/
    hid_get_product_string(dev, tname, 256);

    /*-----------------------------------------------------*\
    | Append the product string to the manufacturer string  |
    \*-----------------------------------------------------*/
    name.append(" ").append(StringUtils::wstring_to_string(tname));
}

int MSIMotherboard761Controller::GetEffectiveRowIndex
    (
    MSI_ZONE zone
    ) const
{
    int idx = get_zone_setup_index(zone);
    if((idx < 0) || !setup_data)
    {
        return -1;
    }

    /* Linked rows obey the select-all master row in MSI Center motherboard mode. */
    if((setup_data[ARRAY_ROW_RAW(idx, 15)] & 0x80) != 0)
    {
        if(setup_data[ARRAY_ROW_RAW(17, 1)] <= MSI_761_MODE_DIRECT)
        {
            return 17;
        }
    }

    return idx;
}

unsigned char MSIMotherboard761Controller::GetHardwareLedCount
    (
    int row
    ) const
{
    if((row >= 0) && (row < 4) && led_count_configured_[row] && (configured_led_count_[row] > 0))
    {
        return configured_led_count_[row];
    }

    /* Without a resize the row keeps the count the board reported before init */
    if((row >= 0) && (row < 17) && (pre_init_setup_.size() == SETUP_ARRAY_SIZE) && (pre_init_setup_[ARRAY_ROW_RAW(row, 16)] > 0))
    {
        return pre_init_setup_[ARRAY_ROW_RAW(row, 16)];
    }

    return 0x1E;
}

MSI_761_MODE MSIMotherboard761Controller::GetMode()
{
    if(!setup_data || !supported_zones || supported_zones->empty())
    {
        return MSI_761_MODE_DIRECT;
    }

    int row = GetEffectiveRowIndex((*supported_zones)[0]);
    if(row < 0)
    {
        return MSI_761_MODE_DIRECT;
    }

    return (MSI_761_MODE)setup_data[ARRAY_ROW_RAW(row, 1)];
}

void MSIMotherboard761Controller::GetMode
    (
    MSI_ZONE                zone,
    MSI_761_MODE&           mode,
    unsigned char&          speed,
    unsigned char&          brightness,
    bool&                   rainbow_color,
    bool&                   direction,
    std::vector<RGBColor>&  colors
    )
{
    int row = GetEffectiveRowIndex(zone);
    if(row < 0)
    {
        return;
    }

    unsigned char raw_mode = setup_data[ARRAY_ROW_RAW(row, 1)];
    unsigned char opt      = setup_data[ARRAY_ROW_RAW(row, 15)];

    mode = (MSI_761_MODE)raw_mode;

    unsigned char spd = opt & 0x03;
    speed = (spd > 2) ? 2 : spd;

    unsigned char bri = (opt >> 2) & 0x07;
    if(bri < 1)
    {
        bri = 1;
    }
    else if(bri > 5)
    {
        bri = 5;
    }
    brightness = bri;

    rainbow_color = (opt & 0x20) == 0;
    direction     = (opt & 0x40) != 0;

    unsigned char cc = setup_data[ARRAY_ROW_RAW(row, 14)];
    std::size_t color_count = (cc <= 3) ? (std::size_t)(cc + 1) : 1;

    colors.clear();
    colors.reserve(color_count);
    for(std::size_t c = 0; c < color_count; c++)
    {
        unsigned char r = setup_data[ARRAY_ROW_RAW(row, 2 + c * 3 + 0)];
        unsigned char g = setup_data[ARRAY_ROW_RAW(row, 2 + c * 3 + 1)];
        unsigned char b = setup_data[ARRAY_ROW_RAW(row, 2 + c * 3 + 2)];
        colors.push_back(ToRGBColor(r, g, b));
    }
}

void MSIMotherboard761Controller::SetZoneLEDCount
    (
    MSI_ZONE        zone,
    unsigned char   led_num
    )
{
    FeaturePacket_Zone_761* packet = nullptr;

    if(!dev || !IsZoneSupported(zone))
    {
        return;
    }

    switch(zone)
    {
        case MSI_ZONE_JAF:
            packet = &data->jaf;
            break;
        case MSI_ZONE_JARGB_1:
            packet = &data->jargb1;
            break;
        case MSI_ZONE_JARGB_2:
            packet = &data->jargb2;
            break;
        case MSI_ZONE_JARGB_3:
            packet = &data->jargb3;
            break;
        default:
            return;
    }

    int idx = get_zone_setup_index(zone);
    if((idx >= 0) && (idx < 4))
    {
        configured_led_count_[idx] = led_num;
        led_count_configured_[idx] = true;
    }

    if(direct_mode_active_ && (setup_data[ARRAY_ROW(zone, 16)] != led_num))
    {
        setup_data[ARRAY_ROW(zone, 16)] = led_num;
        setup_dirty                     = true;
    }

    if(packet->packet.hdr2 != led_num)
    {
        packet->packet.hdr2 = led_num;
        packet->dirty       = true;
    }
}

void MSIMotherboard761Controller::SendConfiguration()
{
    if(!dev || !setup_dirty)
    {
        return;
    }

    setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;

    /*-----------------------------------------------------*\
    | Stays dirty on failure so the next update tries again |
    \*-----------------------------------------------------*/
    update_reports++;

    if(hid_send_feature_report(dev, setup_data, SETUP_ARRAY_SIZE) < 0)
    {
        LOG_ERROR("[%s]: failed to send configuration", name.c_str());
        return;
    }

    setup_dirty = false;
    board_last_sent.assign(setup_data, setup_data + SETUP_ARRAY_SIZE);
    if(direct_mode_active_)
    {
        MarkAllDirty();
    }
}

/*---------------------------------------------------------*\
| A setup report is slow, so board rows are sent at most    |
| this often, and only when their bytes changed. A color    |
| change that arrives sooner waits for the next update,     |
| except when every claimed area is going dark, so a        |
| shutdown or blackout reaches the board.                   |
\*---------------------------------------------------------*/
static const std::chrono::milliseconds kBoardRowMs(1000);

/*---------------------------------------------------------*\
| Row layout: mode, color 1, three unused colors, color     |
| count minus one, options, LED count.                      |
| Options: user colors, full brightness, medium speed, not  |
| following the select-all row.                             |
\*---------------------------------------------------------*/
static const unsigned char kModeOff      = 0x00;
static const unsigned char kModeSteady   = 0x02;
static const unsigned char kBoardOptions = 0x35;

void MSIMotherboard761Controller::SetBoardZoneColor
    (
    MSI_ZONE        zone,
    unsigned char   red,
    unsigned char   grn,
    unsigned char   blu
    )
{
    if(!dev || !setup_data)
    {
        return;
    }

    for(std::size_t i = 0; i < board_zones.size(); i++)
    {
        if(board_zones[i] != zone)
        {
            continue;
        }

        bool black = (red == 0) && (grn == 0) && (blu == 0);

        /*-------------------------------------------------*\
        | The whole device buffer is pushed, so an area     |
        | nobody assigned receives black. Keep the board's  |
        | own effect until a real color arrives.            |
        \*-------------------------------------------------*/
        if(!board_claimed[i])
        {
            if(black)
            {
                return;
            }

            board_claimed[i] = true;
        }

        if(board_color_set[i]
        && (board_colors[i][0] == red) && (board_colors[i][1] == grn) && (board_colors[i][2] == blu))
        {
            return;
        }

        board_colors[i][0]  = red;
        board_colors[i][1]  = grn;
        board_colors[i][2]  = blu;
        board_color_set[i]  = true;

        for(int col = 2; col <= 14; col++)
        {
            setup_data[ARRAY_ROW(zone, col)] = 0x00;
        }

        setup_data[ARRAY_ROW(zone, 1)]  = black ? kModeOff : kModeSteady;
        setup_data[ARRAY_ROW(zone, 2)]  = red;
        setup_data[ARRAY_ROW(zone, 3)]  = grn;
        setup_data[ARRAY_ROW(zone, 4)]  = blu;
        setup_data[ARRAY_ROW(zone, 15)] = kBoardOptions;
        board_dirty                     = true;
        return;
    }
}

void MSIMotherboard761Controller::SendBoardRows
    (
    std::chrono::steady_clock::time_point now
    )
{
    if(!dev || !board_dirty)
    {
        return;
    }

    bool all_dark   = false;

    for(std::size_t i = 0; i < board_zones.size(); i++)
    {
        if(board_claimed[i])
        {
            all_dark = true;

            if((board_colors[i][0] != 0) || (board_colors[i][1] != 0) || (board_colors[i][2] != 0))
            {
                all_dark = false;
                break;
            }
        }
    }

    if(!all_dark && ((now - last_board_sent) < kBoardRowMs))
    {
        return;
    }

    if((board_last_sent.size() == SETUP_ARRAY_SIZE) && (memcmp(board_last_sent.data(), setup_data, SETUP_ARRAY_SIZE) == 0))
    {
        board_dirty = false;
        return;
    }

    setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;

    /*-----------------------------------------------------*\
    | Stays dirty on failure so a later update tries again  |
    \*-----------------------------------------------------*/
    update_reports++;

    if(hid_send_feature_report(dev, setup_data, SETUP_ARRAY_SIZE) < 0)
    {
        LOG_ERROR("[%s]: failed to send board rows", name.c_str());
        return;
    }

    board_last_sent.assign(setup_data, setup_data + SETUP_ARRAY_SIZE);
    board_dirty     = false;
    last_board_sent = now;
}

void MSIMotherboard761Controller::ApplyDirectModeRows
    (
    bool for_hardware_mode
    )
{
    if(!setup_data || !supported_zones)
    {
        return;
    }

    /* Rebuild the Direct setup table from the board defaults and preserved unexposed rows. */
    memcpy(setup_data, initial_setup_array, SETUP_ARRAY_SIZE);

    if(!IsZoneSupported(MSI_ZONE_JAF))
    {
        for(int col = 1; col <= 16; col++)
        {
            setup_data[ARRAY_ROW(MSI_ZONE_JAF, col)] = 0x00;
        }
    }

    for(int i = 4; i < 17; i++)
    {
        setup_data[ARRAY_ROW_RAW(i, 1)]  = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 2)]  = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 6)]  = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 10)] = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 11)] = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 12)] = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 13)] = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 14)] = 0x00;
        setup_data[ARRAY_ROW_RAW(i, 15)] = 0x00;
    }

    for(std::size_t i = 0; i < supported_zones->size(); i++)
    {
        MSI_ZONE supp_zone = (*supported_zones)[i];
        int idx = get_zone_setup_index(supp_zone);
        if(idx > 3)
        {
            setup_data[ARRAY_ROW_RAW(idx, 1)]  = MSI_761_MODE_DIRECT;
            setup_data[ARRAY_ROW_RAW(idx, 2)]  = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 6)]  = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 10)] = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 11)] = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 12)] = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 13)] = 0xFF;
            setup_data[ARRAY_ROW_RAW(idx, 14)] = 0x03;
            setup_data[ARRAY_ROW_RAW(idx, 15)] = 0x95;
        }
        if((idx >= 0) && (idx < 4) && led_count_configured_[idx])
        {
            setup_data[ARRAY_ROW_RAW(idx, 16)] = configured_led_count_[idx];
        }
    }

    if((numof_pipe1_leds == 0) && (pre_init_setup_.size() == SETUP_ARRAY_SIZE))
    {
        bool follows_select_all = false;
        for(int i = 4; i < 17; i++)
        {
            if(IsZoneSupported(setup_map[i]))
            {
                continue;
            }

            unsigned char mode = pre_init_setup_[ARRAY_ROW_RAW(i, 1)];
            if((mode == 0) || (mode > MSI_761_MODE_DIRECT) || (pre_init_setup_[ARRAY_ROW_RAW(i, 14)] > 3))
            {
                continue;
            }

            /* CommitSetup(true) refuses any Direct row, so a hardware-mode write leaves this row off */
            if(for_hardware_mode && (mode == MSI_761_MODE_DIRECT))
            {
                continue;
            }

            memcpy(&setup_data[ARRAY_ROW_RAW(i, 1)], &pre_init_setup_[ARRAY_ROW_RAW(i, 1)], 16);

            if((pre_init_setup_[ARRAY_ROW_RAW(i, 15)] & 0x80) != 0)
            {
                follows_select_all = true;
            }
        }

        if(follows_select_all
        && (pre_init_setup_[ARRAY_ROW_RAW(17, 1)] >= 1)
        && (pre_init_setup_[ARRAY_ROW_RAW(17, 1)] <= MSI_761_MODE_DIRECT))
        {
            memcpy(&setup_data[ARRAY_ROW_RAW(17, 1)], &pre_init_setup_[ARRAY_ROW_RAW(17, 1)], 16);
        }
    }
}

void MSIMotherboard761Controller::SetDirectMode
    (
    bool mode
    )
{
    bool was_direct     = direct_mode_active_;
    direct_mode_active_ = mode;

    if(mode)
    {
        bool needs_direct_rows = !was_direct;
        if(!needs_direct_rows && setup_data && supported_zones)
        {
            for(std::size_t i = 0; i < supported_zones->size(); i++)
            {
                int idx = get_zone_setup_index((*supported_zones)[i]);
                if((idx >= 0) && (setup_data[ARRAY_ROW_RAW(idx, 1)] != MSI_761_MODE_DIRECT))
                {
                    needs_direct_rows = true;
                    break;
                }
            }
        }

        if(needs_direct_rows)
        {
            ApplyDirectModeRows(false);
            setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;
            setup_dirty = true;
            SendConfiguration();
        }

        SelectPerLedProtocol();
        timing_windows_logged  = 0;
        timing_anomaly_stride  = 1;
        timing_anomaly_skipped = 0;
        MarkAllDirty();
    }
}

void MSIMotherboard761Controller::MarkAllDirty()
{
    if(!dev)
    {
        return;
    }

    data->jaf.dirty    = IsZoneSupported(MSI_ZONE_JAF);
    data->jargb1.dirty = IsZoneSupported(MSI_ZONE_JARGB_1);
    data->jargb2.dirty = IsZoneSupported(MSI_ZONE_JARGB_2);
    data->jargb3.dirty = IsZoneSupported(MSI_ZONE_JARGB_3);
    data->jpipe1.dirty = IsZoneSupported(MSI_ZONE_J_PIPE_1) && (numof_pipe1_leds > 0);
}

bool MSIMotherboard761Controller::IsZoneSupported
    (
    MSI_ZONE zone
    ) const
{
    return (supported_zones != nullptr)
        && (std::find(supported_zones->begin(), supported_zones->end(), zone) != supported_zones->end());
}

bool MSIMotherboard761Controller::IsZoneExposed
    (
    MSI_ZONE zone
    ) const
{
    return IsZoneSupported(zone)
        || (std::find(board_zones.begin(), board_zones.end(), zone) != board_zones.end());
}

bool MSIMotherboard761Controller::IsRowBackedForHardwareMode
    (
    int row
    ) const
{
    if((row < 0) || (row >= 17))
    {
        return false;
    }

    if(IsZoneExposed(setup_map[row]))
    {
        return true;
    }

    if((row == 9) && (numof_jrgbs_ >= 1))
    {
        return true;
    }

    if((row == 10) && (numof_jrgbs_ >= 2))
    {
        return true;
    }

    if((row >= 11) && (row <= 16) && (numof_onboard_leds_ > 0))
    {
        return true;
    }

    return false;
}

bool MSIMotherboard761Controller::IsDirectModeActive()
{
    return direct_mode_active_;
}

size_t MSIMotherboard761Controller::GetMaxDirectLeds
    (
    MSI_ZONE zone
    )
{
    for(std::size_t i = 0; i < board_zones.size(); i++)
    {
        if(board_zones[i] == zone)
        {
            return 1;
        }
    }

    switch(zone)
    {
        case MSI_ZONE_JAF:
        case MSI_ZONE_JARGB_1:
        case MSI_ZONE_JARGB_2:
        case MSI_ZONE_JARGB_3:
            return 240;
            break;
        case MSI_ZONE_J_PIPE_1:
            return numof_pipe1_leds;
            break;
        default:
            return 1;
    }
}

void MSIMotherboard761Controller::SelectPerLedProtocol()
{
    return;
}
