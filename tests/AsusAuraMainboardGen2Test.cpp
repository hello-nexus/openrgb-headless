/*---------------------------------------------------------*\
| AsusAuraMainboardGen2Test.cpp                             |
|                                                           |
|   Checks the packets of the ASUS Aura mainboard           |
|   controller against a recording HID device: a board      |
|   whose config table marks no Gen2 header gets exactly    |
|   the Gen1 packets, and a Gen2 header gets its enable,    |
|   effect channel and subchannel. Build with -DGEN1_ONLY   |
|   to run the Gen1 half against a tree without Gen2.       |
|                                                           |
|   Build from the repository root:                         |
|     c++ -std=c++17 -I. -IRGBController                    |
|       -Idependencies/json                                 |
|       -IControllers/AsusAuraUSBController/                |
|        AsusAuraUSBController -I<hidapi include>           |
|       tests/AsusAuraMainboardGen2Test.cpp                 |
|       Controllers/AsusAuraUSBController/                  |
|        AsusAuraUSBController/AsusAuraUSBController.cpp    |
|       Controllers/AsusAuraUSBController/                  |
|        AsusAuraUSBController/                             |
|        AsusAuraMainboardController.cpp                    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <vector>
#include "AsusAuraMainboardController.h"
#include "LogManager.h"
#include "StringUtils.h"

static int failures = 0;

#define CHECK(cond)                                                                 \
    do                                                                              \
    {                                                                               \
        if(!(cond))                                                                 \
        {                                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                          \
            failures++;                                                             \
        }                                                                           \
    } while(0)

typedef std::vector<unsigned char> Packet;

/*---------------------------------------------------------*\
| Recording HID device                                      |
\*---------------------------------------------------------*/
static std::vector<Packet>  writes;
static unsigned char        table_reply[60];
static unsigned char        last_request;

/*---------------------------------------------------------*\
| Board state: Gen2 headers show the stored rainbow until   |
| EC 38 01 01 then EC 38 00 01 arrive, and a reset clears   |
| the enable                                                |
\*---------------------------------------------------------*/
static bool                 gen2_enable_armed;
static bool                 gen2_enabled;
static bool                 gen2_header_left_rainbow;

static void BoardReset()
{
    gen2_enable_armed        = false;
    gen2_enabled             = false;
    gen2_header_left_rainbow = false;
}

int hid_write(hid_device*, const unsigned char* data, size_t length)
{
    writes.push_back(Packet(data, data + length));
    last_request = data[1];

    if(data[1] == 0x38 && data[3] == 0x01)
    {
        if(data[2] == 0x01)
        {
            gen2_enable_armed = true;
        }
        else if(data[2] == 0x00 && gen2_enable_armed)
        {
            gen2_enabled = true;
        }
    }
    else if(data[1] == 0x35 && data[2] >= 0x10 && gen2_enabled)
    {
        gen2_header_left_rainbow = true;
    }

    return((int)length);
}

int hid_read(hid_device*, unsigned char* data, size_t length)
{
    memset(data, 0x00, length);

    if(last_request == AURA_REQUEST_FIRMWARE_VERSION)
    {
        data[1] = 0x02;
        memcpy(&data[2], "AULA3-AR42-0207", 15);
    }
    else if(last_request == AURA_REQUEST_CONFIG_TABLE)
    {
        data[1] = 0x30;
        memcpy(&data[4], table_reply, sizeof(table_reply));
    }

    return((int)length);
}

void hid_close(hid_device*)
{
}

int hid_get_serial_number_string(hid_device*, wchar_t* string, size_t)
{
    string[0] = 0;
    return(0);
}

LogManager* LogManager::get()
{
    alignas(LogManager) static unsigned char storage[sizeof(LogManager)];
    return(reinterpret_cast<LogManager*>(storage));
}

void LogManager::LogEntry(const char*, int, unsigned int, const char*, ...)
{
}

std::string StringUtils::wstring_to_string(const std::wstring)
{
    return("");
}

/*---------------------------------------------------------*\
| Helpers                                                   |
\*---------------------------------------------------------*/
static Packet Pkt(std::initializer_list<unsigned char> head)
{
    Packet p(65, 0x00);
    std::copy(head.begin(), head.end(), p.begin());
    return(p);
}

static Packet Direct(unsigned char command, unsigned char offset, unsigned char count_byte, std::size_t num_leds, RGBColor color)
{
    Packet p = Pkt({0xEC, AURA_CONTROL_MODE_DIRECT, command, offset, count_byte});

    for(std::size_t i = 0; i < num_leds; i++)
    {
        p[0x05 + (i * 3)] = RGBGetRValue(color);
        p[0x06 + (i * 3)] = RGBGetGValue(color);
        p[0x07 + (i * 3)] = RGBGetBValue(color);
    }

    return(p);
}

static void SetTable(unsigned char gen2_header_mask, bool polymo = false)
{
    memset(table_reply, 0x00, sizeof(table_reply));
    table_reply[0x02] = 3;              /* addressable headers  */
    table_reply[0x1B] = polymo ? 0 : 4; /* mainboard LEDs       */
    table_reply[0x1D] = polymo ? 0 : 1; /* RGB headers          */
    table_reply[0x27] = polymo ? 3 : 0; /* Polymo LEDs          */

    for(int i = 0; i < 4; i++)
    {
        table_reply[0x03 + (i * 6)] = 0x01;
        table_reply[0x04 + (i * 6)] = (gen2_header_mask & (1 << i)) ? 0x02 : 0x00;
    }
}

static const Packet FW_REQUEST     = Pkt({0xEC, AURA_REQUEST_FIRMWARE_VERSION});
static const Packet TABLE_REQUEST  = Pkt({0xEC, AURA_REQUEST_CONFIG_TABLE});
static const Packet SET_GEN1       = Pkt({0xEC, 0x52, 0x53, 0x00, 0x01});
static const Packet ENABLE_ON      = Pkt({0xEC, 0x38, 0x01, 0x01});
static const Packet ENABLE_OFF     = Pkt({0xEC, 0x38, 0x00, 0x01});

/*---------------------------------------------------------*\
| No Gen2 header: the exact Gen1 packets                    |
\*---------------------------------------------------------*/
static void TestGen1Board()
{
    writes.clear();
    SetTable(0x00);

    AuraMainboardController* ctrl = new AuraMainboardController(nullptr, "test", "Gen1 board");

    CHECK(writes == std::vector<Packet>({FW_REQUEST, TABLE_REQUEST, SET_GEN1}));

    const std::vector<AuraDeviceInfo>& info = ctrl->GetAuraDevices();
    CHECK(info.size() == 4);

    for(unsigned char i = 1; i < 4; i++)
    {
        CHECK(info[i].effect_channel == i);
        CHECK(info[i].direct_channel == i - 1);
    }

    for(unsigned char channel = 1; channel < 4; channel++)
    {
        writes.clear();
        ctrl->SetMode(channel, AURA_MODE_DIRECT, 0, 0, 0);
        CHECK(writes == std::vector<Packet>({Pkt({0xEC, 0x35, channel, 0x00, 0x00, 0xFF})}));

        writes.clear();
        ctrl->SetMode(channel, AURA_MODE_STATIC, 0x10, 0x20, 0x30);
        CHECK(writes.size() == 2);
        CHECK(writes[0] == Pkt({0xEC, 0x35, channel, 0x00, 0x00, AURA_MODE_STATIC}));
    }

    std::vector<RGBColor> colors(25, ToRGBColor(0x11, 0x22, 0x33));

    writes.clear();
    ctrl->SetChannelLEDs(2, colors.data(), (unsigned int)colors.size());
    CHECK(writes == std::vector<Packet>({Direct(0x01, 0x00, 0x14, 20, colors[0]), Direct(0x81, 0x14, 0x05, 5, colors[0])}));

    delete ctrl;
}

/*---------------------------------------------------------*\
| Polymo board, Gen1 first header: the header owns the      |
| first effect channel, the Polymo zone sends no effect     |
\*---------------------------------------------------------*/
static void TestGen1Polymo()
{
    writes.clear();
    SetTable(0x00, true);

    AuraMainboardController* ctrl = new AuraMainboardController(nullptr, "test", "Gen1 Polymo board", true);

    CHECK(writes == std::vector<Packet>({FW_REQUEST, TABLE_REQUEST, SET_GEN1}));

    const std::vector<AuraDeviceInfo>& info = ctrl->GetAuraDevices();
    CHECK(info.size() == 4);
    CHECK(info[0].effect_channel == 0x00);

    writes.clear();
    ctrl->SetMode(0, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(writes == std::vector<Packet>({Pkt({0xEC, 0x35, 0x00, 0x00, 0x00, 0xFF})}));

    writes.clear();
    ctrl->SetMode(3, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(writes.empty());

    delete ctrl;
}

#ifndef GEN1_ONLY
/*---------------------------------------------------------*\
| Polymo board, Gen2 first header: the Polymo zone takes    |
| over the first effect channel                             |
\*---------------------------------------------------------*/
static void TestGen2Polymo()
{
    writes.clear();
    SetTable(0x01, true);

    AuraMainboardController* ctrl = new AuraMainboardController(nullptr, "test", "Gen2 Polymo board", true);

    const std::vector<AuraDeviceInfo>& info = ctrl->GetAuraDevices();
    CHECK(info.size() == 4);
    CHECK(info[0].effect_channel == 0x10);

    writes.clear();
    ctrl->SetMode(3, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(writes == std::vector<Packet>({Pkt({0xEC, 0x35, 0x00, 0x00, 0x00, 0xFF})}));

    delete ctrl;
}

/*---------------------------------------------------------*\
| Header 2 marked Gen2: enable, channel 0x11, subchannel 1, |
| the other headers keep their Gen1 packets                 |
\*---------------------------------------------------------*/
static void TestGen2Header()
{
    writes.clear();
    SetTable(0x02);

    AuraMainboardController* ctrl = new AuraMainboardController(nullptr, "test", "Gen2 board");

    CHECK(writes == std::vector<Packet>({FW_REQUEST, TABLE_REQUEST, SET_GEN1, ENABLE_ON, ENABLE_OFF}));

    const std::vector<AuraDeviceInfo>& info = ctrl->GetAuraDevices();
    CHECK(info.size() == 4);
    CHECK(info[1].effect_channel == 0x01 && info[1].subchannel == 0);
    CHECK(info[2].effect_channel == 0x11 && info[2].direct_channel == 0x01 && info[2].subchannel == 1);
    CHECK(info[3].effect_channel == 0x03 && info[3].subchannel == 0);

    writes.clear();
    ctrl->SetMode(2, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(writes == std::vector<Packet>({ENABLE_ON, ENABLE_OFF, Pkt({0xEC, 0x35, 0x11, 0x00, 0x00, 0xFF})}));

    writes.clear();
    ctrl->SetMode(1, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(writes == std::vector<Packet>({Pkt({0xEC, 0x35, 0x01, 0x00, 0x00, 0xFF})}));

    std::vector<RGBColor> colors(3, ToRGBColor(0x44, 0x55, 0x66));

    writes.clear();
    ctrl->SetChannelLEDs(2, colors.data(), (unsigned int)colors.size());
    CHECK(writes == std::vector<Packet>({Direct(0x81, 0x00, 0x23, 3, colors[0])}));

    writes.clear();
    ctrl->SetChannelLEDs(1, colors.data(), (unsigned int)colors.size());
    CHECK(writes == std::vector<Packet>({Direct(0x80, 0x00, 0x03, 3, colors[0])}));

    delete ctrl;
}

/*---------------------------------------------------------*\
| Board reset (wake, power loss): the Gen2 header falls     |
| back to its stored rainbow, and the next mode update      |
| re-enables it before its effect packet                    |
\*---------------------------------------------------------*/
static void TestGen2EnableAfterReset()
{
    writes.clear();
    BoardReset();
    SetTable(0x02);

    AuraMainboardController* ctrl = new AuraMainboardController(nullptr, "test", "Gen2 board");

    ctrl->SetMode(2, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(gen2_header_left_rainbow);

    BoardReset();

    writes.clear();
    ctrl->SetMode(2, AURA_MODE_DIRECT, 0, 0, 0);
    CHECK(gen2_enabled);
    CHECK(gen2_header_left_rainbow);
    CHECK(writes == std::vector<Packet>({ENABLE_ON, ENABLE_OFF, Pkt({0xEC, 0x35, 0x11, 0x00, 0x00, 0xFF})}));

    delete ctrl;
}
#endif

int main()
{
    TestGen1Board();
    TestGen1Polymo();
#ifndef GEN1_ONLY
    TestGen2Header();
    TestGen2Polymo();
    TestGen2EnableAfterReset();
#endif

    printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return(failures ? 1 : 0);
}
