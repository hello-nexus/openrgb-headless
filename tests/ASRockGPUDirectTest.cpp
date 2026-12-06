/*---------------------------------------------------------*\
| ASRockGPUDirectTest.cpp                                   |
|                                                           |
|   Checks the Direct-mode packets and write pacing of the  |
|   ASRock GPU controller against a recording I2C bus, for  |
|   the tested card and for untested cards.                 |
|                                                           |
|   Build from the repository root after a normal build:    |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/ASRockGPUDirectTest.cpp RGBController.o ...   |
|     linked with the objects of the headless build, minus  |
|     the one holding main().                               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include "ASRockGPUSMBusController.h"
#include "RGBController_ASRockGPUSMBus.h"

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

struct Write
{
    std::vector<u8>                         bytes;
    std::chrono::steady_clock::time_point   time;
};

/*---------------------------------------------------------*\
| Records every write and answers the detection queries     |
\*---------------------------------------------------------*/
class RecordingBus : public i2c_smbus_interface
{
public:
    std::vector<Write>  writes;
    u8                  last_query = 0;

    s32 i2c_smbus_xfer(u8, char, u8, int, i2c_smbus_data*) override
    {
        return(-1);
    }

    s32 i2c_xfer(u8, char read_write, int* size, u8* data) override
    {
        if(read_write == I2C_SMBUS_WRITE)
        {
            Write w;
            w.bytes.assign(data, data + *size);
            w.time = std::chrono::steady_clock::now();
            writes.push_back(w);
            last_query = (data[0] == 0x14) ? data[2] : 0;
            return(0);
        }

        memset(data, 0, *size);

        if(last_query == 0x01)
        {
            data[4] = 0xC8;
        }
        else if(last_query == 0x02)
        {
            const u8 counts[8] = { 0x01, 0x01, 0x50, 0x50, 0x01, 0x01, 0x1A, 0x1A };
            memcpy(&data[4], counts, sizeof(counts));
        }

        return(0);
    }
};

static bool IsPacket(const Write& w, u8 channel, u8 mode, RGBColor color)
{
    const u8 expected[12] =
    {
        0x10, 0x00, channel, mode,
        (u8)RGBGetRValue(color), (u8)RGBGetGValue(color), (u8)RGBGetBValue(color),
        0x80, 0xFF, 0x00, 0x1A, 0x00
    };

    return((w.bytes.size() == 12) && (memcmp(w.bytes.data(), expected, 12) == 0));
}

static long long MsBetween(const Write& a, const Write& b)
{
    return(std::chrono::duration_cast<std::chrono::milliseconds>(b.time - a.time).count());
}

static RGBController_ASRockGPUSMBus* MakeDevice(RecordingBus& bus, bool tested_direct)
{
    ASRockGPUSMBusController* controller = new ASRockGPUSMBusController(&bus, ASROCK_GPU_SMBUS_ADDRESS, "test", tested_direct);

    CHECK(controller->DetectChannels());
    CHECK(controller->num_channels == 3);

    RGBController_ASRockGPUSMBus* device = new RGBController_ASRockGPUSMBus(controller);

    CHECK(device->GetModeName(device->GetActiveMode()) == "Direct");

    bus.writes.clear();
    return(device);
}

static void SetColors(RGBController_ASRockGPUSMBus* device, RGBColor c0, RGBColor c1, RGBColor c2)
{
    device->SetColor(0, c0);
    device->SetColor(1, c1);
    device->SetColor(2, c2);
}

int main()
{
    const RGBColor red   = ToRGBColor(0xFF, 0x00, 0x00);
    const RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);
    const RGBColor blue  = ToRGBColor(0x00, 0x00, 0xFF);
    const RGBColor white = ToRGBColor(0xFF, 0xFF, 0xFF);

    /*-----------------------------------------------------*\
    | Tested card                                           |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        RGBController_ASRockGPUSMBus* device = MakeDevice(bus, true);

        /*-------------------------------------------------*\
        | One color on all zones: a single 0x11 packet      |
        \*-------------------------------------------------*/
        SetColors(device, blue, blue, blue);
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.size() == 1);
        CHECK(bus.writes.size() >= 1 && IsPacket(bus.writes[0], 3, 0x11, blue));

        /*-------------------------------------------------*\
        | Different colors: paced Static packet per channel |
        \*-------------------------------------------------*/
        SetColors(device, red, green, blue);
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.size() == 4);
        if(bus.writes.size() == 4)
        {
            CHECK(IsPacket(bus.writes[1], 3, 0x01, red));
            CHECK(IsPacket(bus.writes[2], 6, 0x01, green));
            CHECK(IsPacket(bus.writes[3], 7, 0x01, blue));
            CHECK(MsBetween(bus.writes[0], bus.writes[1]) >= 20);
            CHECK(MsBetween(bus.writes[1], bus.writes[2]) >= 5);
            CHECK(MsBetween(bus.writes[2], bus.writes[3]) >= 5);
        }

        /*-------------------------------------------------*\
        | Only the changed zone is sent again               |
        \*-------------------------------------------------*/
        bus.writes.clear();
        SetColors(device, red, white, blue);
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.size() == 1);
        CHECK(bus.writes.size() >= 1 && IsPacket(bus.writes[0], 6, 0x01, white));

        /*-------------------------------------------------*\
        | Nothing changed: nothing is sent                  |
        \*-------------------------------------------------*/
        bus.writes.clear();
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | Untested card: per-channel 0xE1 on every update       |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        RGBController_ASRockGPUSMBus* device = MakeDevice(bus, false);

        /*-------------------------------------------------*\
        | Mode switch to Direct: unpaced 0xE1 per channel   |
        \*-------------------------------------------------*/
        SetColors(device, red, green, blue);
        device->DeviceUpdateMode();

        CHECK(bus.writes.size() == 3);
        if(bus.writes.size() == 3)
        {
            CHECK(IsPacket(bus.writes[0], 3, 0xE1, red));
            CHECK(IsPacket(bus.writes[1], 6, 0xE1, green));
            CHECK(IsPacket(bus.writes[2], 7, 0xE1, blue));
            CHECK(MsBetween(bus.writes[0], bus.writes[2]) < 10);
        }

        bus.writes.clear();
        SetColors(device, blue, blue, blue);
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.size() == 3);
        if(bus.writes.size() == 3)
        {
            CHECK(IsPacket(bus.writes[0], 3, 0xE1, blue));
            CHECK(IsPacket(bus.writes[1], 6, 0xE1, blue));
            CHECK(IsPacket(bus.writes[2], 7, 0xE1, blue));
        }

        bus.writes.clear();
        SetColors(device, red, green, blue);
        device->DeviceUpdateLEDs();
        device->DeviceUpdateLEDs();

        CHECK(bus.writes.size() == 6);
        if(bus.writes.size() == 6)
        {
            CHECK(IsPacket(bus.writes[0], 3, 0xE1, red));
            CHECK(IsPacket(bus.writes[1], 6, 0xE1, green));
            CHECK(IsPacket(bus.writes[2], 7, 0xE1, blue));
            CHECK(IsPacket(bus.writes[3], 3, 0xE1, red));
            CHECK(IsPacket(bus.writes[4], 6, 0xE1, green));
            CHECK(IsPacket(bus.writes[5], 7, 0xE1, blue));
        }

        delete device;
    }

    if(failures == 0)
    {
        printf("ASRockGPUDirectTest: all checks passed\n");
        return(0);
    }

    printf("ASRockGPUDirectTest: %d check(s) failed\n", failures);
    return(1);
}
