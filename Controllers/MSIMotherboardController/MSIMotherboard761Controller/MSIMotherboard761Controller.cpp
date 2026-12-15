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
#include <chrono>
#include <thread>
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

static const std::vector<MSI_ZONE> zone_set_jrgb1 =
{
    MSI_ZONE_JAF,
    MSI_ZONE_JARGB_1,
    MSI_ZONE_JARGB_2,
    MSI_ZONE_JARGB_3,
    MSI_ZONE_J_RGB_1,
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
    { &(board_names[31]), 0,  0,  0, 1, &zone_set_jrgb1, MSIMotherboard761Controller::DIRECT_MODE_PER_LED },     // MSI B850MPOWER (MS-7E83)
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

static unsigned char msi_mode_to_761_hw_mode(MSI_MODE mode)
{
    switch(mode)
    {
        case MSI_MODE_DISABLE:
            return 0x00;
        case MSI_MODE_COLOR_WAVE:
            return 0x01;
        case MSI_MODE_STATIC:
            return 0x02;
        case MSI_MODE_FIRE:
            return 0x03;
        case MSI_MODE_BREATHING:
            return 0x04;
        case MSI_MODE_COLOR_RING:
            return 0x05;
        case MSI_MODE_LIGHTNING:
            return 0x06;
        /* 0x07 (Recreation) requires host-driven EP2 audio level frames and is not exposed. */
        case MSI_MODE_METEOR:
            return 0x08;
        case MSI_MODE_DIRECT_DUMMY:
            return 0x09;
        default:
            return 0x02;
    }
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

/*---------------------------------------------------------*\
| The setup report switches areas on and off. Areas this    |
| driver does not expose (the board's own LEDs among them)  |
| must keep what the board already has, so read the current |
| setup back and copy those rows over the zeroed ones. Only |
| the report id and size are checked for the whole read.    |
| A row is copied only when its mode byte is a real mode    |
| (not off) and its byte 14 is in range; a board            |
| with no software runs a firmware effect there. Boards     |
| with a JPIPE1 zone are left exactly as before, since      |
| earlier fixes switch some of their areas off on purpose.  |
| Rows that follow the select-all row need that row kept    |
| as well. Returns false when the read is unusable, and     |
| the rows stay zeroed.                                     |
\*---------------------------------------------------------*/
static bool preserve_unexposed_rows
    (
    hid_device *                    dev,
    unsigned char *                 conf_arr,
    const std::vector<MSI_ZONE> *   supported_zones,
    int                             pipe1_leds,
    const std::string &             name
    )
{
    /*-----------------------------------------------------*\
    | The buffer must hold the device's largest feature     |
    | report or the read fails                              |
    \*-----------------------------------------------------*/
    unsigned char current[1024];
    memset(current, 0, sizeof(current));
    current[0] = initial_setup_array[0];

    int res = hid_get_feature_report(dev, current, sizeof(current));

    if((res < SETUP_ARRAY_SIZE) || (current[0] != initial_setup_array[0]))
    {
        LOG_WARNING("[%s] setup readback unusable (%i bytes), unexposed areas are switched off", name.c_str(), res);
        return false;
    }

    std::string headers;
    std::string kept;
    char        hex[16];

    for(int i = 0; i < 18; i++)
    {
        snprintf(hex, sizeof(hex), " %02X%02X", current[ARRAY_ROW_RAW(i, 1)], current[ARRAY_ROW_RAW(i, 2)]);
        headers.append(hex);
    }

    bool follows_select_all = false;

    if(pipe1_leds == 0)
    {
        for(int i = 4; i < 17; i++)
        {
            unsigned char mode = current[ARRAY_ROW_RAW(i, 1)];

            if(std::find(supported_zones->begin(), supported_zones->end(), setup_map[i]) != supported_zones->end())
            {
                continue;
            }

            if((mode == 0) || (mode > 0x09) || (current[ARRAY_ROW_RAW(i, 14)] > 3))
            {
                continue;
            }

            memcpy(&conf_arr[ARRAY_ROW_RAW(i, 1)], &current[ARRAY_ROW_RAW(i, 1)], 16);

            snprintf(hex, sizeof(hex), " %i:%02X", i, mode);
            kept.append(hex);

            if(current[ARRAY_ROW_RAW(i, 15)] & 0x80)
            {
                follows_select_all = true;
            }
        }

        /*-------------------------------------------------*\
        | Copied rows that follow select-all take its       |
        | settings, so keep the board's select-all row too  |
        \*-------------------------------------------------*/
        if(follows_select_all && (current[ARRAY_ROW_RAW(17, 1)] >= 1) && (current[ARRAY_ROW_RAW(17, 1)] <= 0x09))
        {
            memcpy(&conf_arr[ARRAY_ROW_RAW(17, 1)], &current[ARRAY_ROW_RAW(17, 1)], 16);
            kept.append(" select-all");
        }
    }

    LOG_WARNING("[%s] setup readback %i bytes, row headers:%s", name.c_str(), res, headers.c_str());
    LOG_WARNING("[%s] kept board setup for unexposed areas, rows (index:mode):%s", name.c_str(), kept.empty() ? " none" : kept.c_str());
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
        direct_mode         = true;
        gen1_initialized    = false;
        current_mode        = MSI_MODE_DIRECT_DUMMY;
        numof_pipe1_leds    = board_config->numof_pipe1_leds;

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

            /*---------------------------------------------*\
            | Do not switch off areas this driver does not  |
            | expose, such as the onboard LEDs              |
            \*---------------------------------------------*/
            preserve_unexposed_rows(dev, conf_arr, supported_zones, numof_pipe1_leds, name);

            /*---------------------------------------------*\
            | Push config so setting colors works           |
            \*---------------------------------------------*/
            std::chrono::steady_clock::time_point setup_start = Now();
            int res = hid_send_feature_report(dev, conf_arr, SETUP_ARRAY_SIZE);
            double setup_ms = ElapsedMs(setup_start, Now());
            LOG_INFO("Sending configuration resulted in %i\n", res);

            std::string zone_list;
            for(std::size_t i = 0; i < supported_zones->size(); i++)
            {
                if(i > 0)
                {
                    zone_list.append(",");
                }
                zone_list.append(msi_zone_label((*supported_zones)[i]));
            }

            LOG_WARNING("[MSI761] init: board=%s zones(%u)=[%s] jpipe1_leds=%d setup_ms=%.1f res=%i",
                        board_name.c_str(),
                        (unsigned int)supported_zones->size(),
                        zone_list.c_str(),
                        numof_pipe1_leds,
                        setup_ms,
                        res);

            data                        = new FeaturePacket_761;

            data->jaf.zone              = MSI_ZONE_JAF;
            data->jargb1.zone           = MSI_ZONE_JARGB_1;
            data->jargb2.zone           = MSI_ZONE_JARGB_2;
            data->jargb3.zone           = MSI_ZONE_JARGB_3;
            data->jpipe1.zone           = MSI_ZONE_J_PIPE_1;
            data->jrgb1.zone            = MSI_ZONE_J_RGB_1;

            data->jaf.packet.hdr0       = 0x08;
            data->jargb1.packet.hdr0    = 0x04;
            data->jargb2.packet.hdr0    = 0x04;
            data->jargb3.packet.hdr0    = 0x04;
            data->jpipe1.packet.hdr0    = 0x06;
            data->jrgb1.packet.hdr0     = 0x02;

            data->jaf.packet.hdr1       = 0x00;
            data->jargb1.packet.hdr1    = 0x00;
            data->jargb2.packet.hdr1    = 0x01;
            data->jargb3.packet.hdr1    = 0x02;
            data->jpipe1.packet.hdr1    = 0x00;
            data->jrgb1.packet.hdr1     = 0x00;

            init_packet(&data->jaf);
            init_packet(&data->jargb1);
            init_packet(&data->jargb2);
            init_packet(&data->jargb3);
            init_packet(&data->jpipe1);
            init_packet(&data->jrgb1);
            data->jpipe1.packet.hdr2    = numof_pipe1_leds;
            data->jrgb1.packet.hdr2     = 1;
            if(!IsZoneSupported(MSI_ZONE_JAF))
            {
                data->jaf.dirty = false;
            }
            if(!IsZoneSupported(MSI_ZONE_J_RGB_1))
            {
                data->jrgb1.dirty = false;
            }
        }

        /*-------------------------------------------------*\
        | Sent again when a zone is resized                 |
        \*-------------------------------------------------*/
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

bool MSIMotherboard761Controller::HasZone(MSI_ZONE zone)
{
    if(!supported_zones)
    {
        return false;
    }

    for(std::size_t i = 0; i < supported_zones->size(); i++)
    {
        if((*supported_zones)[i] == zone)
        {
            return true;
        }
    }

    return false;
}

void MSIMotherboard761Controller::EnsureGlobalSwitch()
{
    if(!dev)
    {
        return;
    }

    unsigned char buf[64];
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x01;
    buf[1] = 0xBA;

    if(hid_write(dev, buf, sizeof(buf)) > 0)
    {
        memset(buf, 0, sizeof(buf));
        if(hid_read_timeout(dev, buf, sizeof(buf), 50) > 0 && buf[1] == 0x5A && buf[6] == 0)
        {
            memset(buf, 0, sizeof(buf));
            buf[0] = 0x01;
            buf[1] = 0xBB;
            buf[6] = 0x01;

            if(hid_write(dev, buf, sizeof(buf)) > 0)
            {
                hid_read_timeout(dev, buf, sizeof(buf), 50);
            }
        }
    }
}

void MSIMotherboard761Controller::DisableGen2OnPorts()
{
    if(!dev)
    {
        return;
    }

    for(unsigned char port = 0; port < 4; port++)
    {
        unsigned char buf[64];
        memset(buf, 0, sizeof(buf));
        buf[0] = 0x01;
        buf[1] = 0x84;
        buf[6] = port;
        buf[7] = 0x00;

        if(hid_write(dev, buf, sizeof(buf)) > 0)
        {
            hid_read_timeout(dev, buf, sizeof(buf), 50);
        }
    }
}

bool MSIMotherboard761Controller::EnsureGen1Ready()
{
    if(gen1_initialized || !dev)
    {
        return false;
    }

    EnsureGlobalSwitch();
    DisableGen2OnPorts();
    gen1_initialized = true;
    setup_dirty      = true;
    return true;
}

void MSIMotherboard761Controller::SetMode
    (
    MSI_ZONE        zone,
    MSI_MODE        mode,
    MSI_SPEED       speed,
    MSI_BRIGHTNESS  brightness,
    bool            rainbow_color,
    bool            direction
    )
{
    int idx = get_zone_setup_index(zone);
    if(idx < 0 || !setup_data)
    {
        return;
    }

    unsigned char hw_mode   = msi_mode_to_761_hw_mode(mode);
    current_mode            = mode;

    unsigned char bri = (unsigned char)((brightness + 1) / 2);
    if(bri > 5)
    {
        bri = 5;
    }
    unsigned char spd       = (unsigned char)(speed & 0x03);
    unsigned char user_flag = rainbow_color ? 0x00 : 0x20;
    unsigned char dir_flag  = direction ? 0x40 : 0x00;
    unsigned char opt2      = (unsigned char)(dir_flag | user_flag | ((bri & 0x07) << 2) | spd);

    setup_data[ARRAY_ROW_RAW(idx, 1)]  = hw_mode;
    setup_data[ARRAY_ROW_RAW(idx, 14)] = 0x00; /* Option1: ColorCount = 1 */
    setup_data[ARRAY_ROW_RAW(idx, 15)] = opt2;
    setup_dirty = true;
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
    bool flag             = true;
    bool just_initialized = EnsureGen1Ready();
    FeaturePacket_Zone_761* packets[] = { &data->jaf, &data->jargb1, &data->jargb2, &data->jargb3, &data->jrgb1, &data->jpipe1 };
    std::chrono::steady_clock::time_point now = Now();

    if(timing_update.count == 0)
    {
        timing_window_start = now;
    }

    if(setup_data)
    {
        setup_data[SETUP_ARRAY_SIZE - 1] = save ? 0x01 : 0x00;
        if(save)
        {
            setup_dirty = true;
        }
    }

    SendConfiguration();
    SendBoardRows(now);

    if(save && setup_data)
    {
        setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if(just_initialized && direct_mode)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    if(!direct_mode)
    {
        return flag;
    }

    /*-----------------------------------------------------*\
    | Clean headers due a keepalive take turns, oldest      |
    | first, one per update, so their reports do not stall  |
    | a single update                                       |
    \*-----------------------------------------------------*/
    int keepalive_index = -1;

    for(unsigned int i = 0; i < sizeof(packets) / sizeof(packets[0]); i++)
    {
        bool unused = !IsZoneSupported(packets[i]->zone)
                   || (packets[i]->packet.hdr2 == 0)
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
        || (packet->packet.hdr2 == 0)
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
    LogWriteTiming();

    return flag;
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
        static const char* const kHeaderNames[6] = { "jaf", "jargb1", "jargb2", "jargb3", "jrgb1", "jpipe1" };
        const FeaturePacket_Zone_761* packets[6] = { &data->jaf, &data->jargb1, &data->jargb2, &data->jargb3, &data->jrgb1, &data->jpipe1 };
        std::string headers;
        char entry[64];

        for(unsigned int i = 0; i < 6; i++)
        {
            if(!IsZoneSupported(packets[i]->zone)
            || (packets[i]->packet.hdr2 == 0)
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
    for(unsigned int i = 0; i < 6; i++)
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
    int idx = get_zone_setup_index(zone);
    if(idx >= 0 && setup_data)
    {
        setup_data[ARRAY_ROW_RAW(idx, 2)] = red1;
        setup_data[ARRAY_ROW_RAW(idx, 3)] = grn1;
        setup_data[ARRAY_ROW_RAW(idx, 4)] = blu1;
        setup_data[ARRAY_ROW_RAW(idx, 5)] = red2;
        setup_data[ARRAY_ROW_RAW(idx, 6)] = grn2;
        setup_data[ARRAY_ROW_RAW(idx, 7)] = blu2;
        setup_dirty = true;
    }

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

void MSIMotherboard761Controller::SetZoneColors
    (
    MSI_ZONE                    zone,
    const std::vector<Color>&   colors
    )
{
    int idx = get_zone_setup_index(zone);
    if(idx < 0 || !setup_data || colors.empty())
    {
        return;
    }

    std::size_t count = (colors.size() < 4) ? colors.size() : 4;

    for(std::size_t c = 0; c < 4; c++)
    {
        const Color& col = (c < count) ? colors[c] : colors[count - 1];
        setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 0)] = col.R;
        setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 1)] = col.G;
        setup_data[ARRAY_ROW_RAW(idx, 2 + c * 3 + 2)] = col.B;
    }

    setup_data[ARRAY_ROW_RAW(idx, 14)] = (unsigned char)((count - 1) & 0x03);
    setup_dirty = true;

    const Color& c1 = colors[0];
    const Color& c2 = (count > 1) ? colors[1] : colors[0];

    for(std::size_t i = 0; i < zone_configs.size(); i++)
    {
        if(zone_configs[i].msi_zone == zone)
        {
            zone_configs[i].zone_data->color  = c1;
            zone_configs[i].zone_data->color2 = c2;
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
    case MSI_ZONE_J_RGB_1:
        ptr = &data->jrgb1;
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

MSI_MODE MSIMotherboard761Controller::GetMode()
{
    return direct_mode ? MSI_MODE_DIRECT_DUMMY : current_mode;
}

void MSIMotherboard761Controller::GetMode
    (
    MSI_ZONE            zone,
    MSI_MODE &          mode,
    MSI_SPEED &         speed,
    MSI_BRIGHTNESS &    brightness,
    bool &              rainbow_color,
    unsigned int &      color
    )
{
    /*-----------------------------------------------------*\
    | Get data for given zone                               |
    \*-----------------------------------------------------*/
    ZoneData *zone_data = GetZoneData(*data, zone);

    /*-----------------------------------------------------*\
    | Return if zone is invalid                             |
    \*-----------------------------------------------------*/
    if(!zone_data)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | Update pointers with data                             |
    \*-----------------------------------------------------*/
    // Actual support of non direct modes needs to be further investigated
    mode            = (MSI_MODE)zone_data->effect;
    speed           = (MSI_SPEED)(zone_data->speedAndBrightnessFlags & 0x03);
    brightness      = (MSI_BRIGHTNESS)((zone_data->speedAndBrightnessFlags >> 2) & 0x1F);
    rainbow_color   = (zone_data->colorFlags & 0x80) == 0 ? true : false;
    color           = ToRGBColor(zone_data->color.R, zone_data->color.G, zone_data->color.B);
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
        case MSI_ZONE_J_RGB_1:
            packet = &data->jrgb1;
            break;
        default:
            return;
    }

    /*-----------------------------------------------------*\
    | LED count is the last byte of the zone's config row   |
    \*-----------------------------------------------------*/
    if(setup_data[ARRAY_ROW(zone, 16)] != led_num)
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

    /*-----------------------------------------------------*\
    | Stays dirty on failure so the next update tries again |
    \*-----------------------------------------------------*/
    if(hid_send_feature_report(dev, setup_data, SETUP_ARRAY_SIZE) < 0)
    {
        LOG_ERROR("[%s]: failed to send configuration", name.c_str());
        return;
    }

    setup_dirty = false;
    board_last_sent.assign(setup_data, setup_data + SETUP_ARRAY_SIZE);
    MarkAllDirty();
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

    /*-----------------------------------------------------*\
    | Stays dirty on failure so a later update tries again  |
    \*-----------------------------------------------------*/
    if(hid_send_feature_report(dev, setup_data, SETUP_ARRAY_SIZE) < 0)
    {
        LOG_ERROR("[%s]: failed to send board rows", name.c_str());
        return;
    }

    board_last_sent.assign(setup_data, setup_data + SETUP_ARRAY_SIZE);
    board_dirty     = false;
    last_board_sent = now;
}

void MSIMotherboard761Controller::SetDirectMode
    (
    bool mode
    )
{
    bool was_direct = direct_mode;
    direct_mode     = mode;

    if(mode)
    {
        current_mode = MSI_MODE_DIRECT_DUMMY;
    }

    if(mode && !was_direct && setup_data && supported_zones)
    {
        EnsureGen1Ready();

        for(std::size_t i = 0; i < supported_zones->size(); i++)
        {
            int idx = get_zone_setup_index((*supported_zones)[i]);
            if(idx >= 0)
            {
                setup_data[ARRAY_ROW_RAW(idx, 1)]  = 0x09;
                setup_data[ARRAY_ROW_RAW(idx, 14)] = 0x03;
                setup_data[ARRAY_ROW_RAW(idx, 15)] = (idx <= 3) ? 0x15 : 0x95;
            }
        }
        setup_data[SETUP_ARRAY_SIZE - 1] = 0x00;
        setup_dirty = true;
        SendConfiguration();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    SelectPerLedProtocol();
    timing_windows_logged  = 0;
    timing_anomaly_stride  = 1;
    timing_anomaly_skipped = 0;

    /*-----------------------------------------------------*\
    | Resend every header on the first update after a mode  |
    | change                                                |
    \*-----------------------------------------------------*/
    MarkAllDirty();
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
    data->jrgb1.dirty  = IsZoneSupported(MSI_ZONE_J_RGB_1);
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

bool MSIMotherboard761Controller::IsDirectModeActive()
{
    return direct_mode;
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
