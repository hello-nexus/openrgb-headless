/*---------------------------------------------------------*\
| GigabyteBlackwellGPUWriteTest.cpp                         |
|                                                           |
|   Checks which zone packets the Gigabyte RGB Fusion 2     |
|   Blackwell GPU controller writes, against a recording    |
|   I2C bus.                                                |
|                                                           |
|   Linked with the objects of the headless build, minus    |
|   the one holding main().                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include "GigabyteRGBFusion2BlackwellGPUController.h"
#include "RGBController_GigabyteRGBFusion2BlackwellGPU.h"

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

/*---------------------------------------------------------*\
| Records every block write and can fail the next N         |
\*---------------------------------------------------------*/
class RecordingBus : public i2c_smbus_interface
{
public:
    std::vector<std::vector<u8>>    writes;
    int                             fail_writes = 0;

    s32 i2c_smbus_xfer(u8, char, u8, int, i2c_smbus_data*) override
    {
        return(-1);
    }

    s32 i2c_xfer(u8, char read_write, int* size, u8* data) override
    {
        if(read_write != I2C_SMBUS_WRITE)
        {
            return(-1);
        }
        if(fail_writes > 0)
        {
            fail_writes--;
            return(-1);
        }
        writes.emplace_back(data, data + *size);
        return(0);
    }

    /*-----------------------------------------------------*\
    | Zone byte of each written zone packet                 |
    \*-----------------------------------------------------*/
    std::vector<u8> Zones() const
    {
        std::vector<u8> zones;
        for(const std::vector<u8>& w : writes)
        {
            zones.push_back(w[9]);
        }
        return(zones);
    }
};

/*---------------------------------------------------------*\
| Runs updates on the test thread instead of through the    |
| device-call thread                                        |
\*---------------------------------------------------------*/
class TestDevice : public RGBController_RGBFusion2BlackwellGPU
{
public:
    using RGBController_RGBFusion2BlackwellGPU::RGBController_RGBFusion2BlackwellGPU;

    void SetActiveMode(const char* name)
    {
        for(std::size_t i = 0; i < modes.size(); i++)
        {
            if(modes[i].name == name)
            {
                active_mode = (int)i;
            }
        }
    }
};

static TestDevice* MakeDevice(RecordingBus& bus, RGBFusion2BlackwellGPUController** controller_out = nullptr)
{
    RGBFusion2BlackwellGPUController* controller =
        new RGBFusion2BlackwellGPUController(&bus, 0x75, "Test Blackwell", RGB_FUSION2_BLACKWELL_GPU_GAMING_LAYOUT);
    TestDevice* device = new TestDevice(controller, RGB_FUSION2_BLACKWELL_GPU_GAMING_LAYOUT);
    device->SetActiveMode("Direct");
    if(controller_out != nullptr)
    {
        *controller_out = controller;
    }
    return(device);
}

int main()
{
    const RGBColor red   = ToRGBColor(0xFF, 0x00, 0x00);
    const RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);
    const RGBColor blue  = ToRGBColor(0x00, 0x00, 0xFF);

    /*-----------------------------------------------------*\
    | The first frame writes every hardware zone, an        |
    | unchanged frame writes nothing, and a change to the   |
    | first zone writes only that zone                      |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);
        device->SetAllColors(red);

        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);

        bus.writes.clear();
        for(int i = 0; i < 100; i++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(bus.writes.empty());

        device->SetColor(0, green);
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 1);
        CHECK(bus.Zones() == std::vector<u8>{ 0 });

        /*-------------------------------------------------*\
        | An explicit mode update resends every zone        |
        \*-------------------------------------------------*/
        bus.writes.clear();
        device->DeviceUpdateMode();
        CHECK(bus.writes.size() == 6);

        delete device;
    }

    /*-----------------------------------------------------*\
    | A failed write is retried on the next frame even when |
    | nothing changed                                       |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);
        device->SetAllColors(red);
        device->DeviceUpdateLEDs();

        device->SetColor(0, blue);
        bus.writes.clear();
        bus.fail_writes = 1;
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 1);
        CHECK(bus.Zones() == std::vector<u8>{ 0 });

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | Unchanged zones are resent once the resend window has |
    | passed                                                |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        RGBFusion2BlackwellGPUController* controller = nullptr;
        TestDevice* device = MakeDevice(bus, &controller);
        device->SetAllColors(red);
        device->DeviceUpdateLEDs();

        controller->resend_unchanged_after = std::chrono::steady_clock::duration::zero();
        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);

        delete device;
    }

    if(failures == 0)
    {
        printf("GigabyteBlackwellGPUWriteTest: all checks passed\n");
        return(0);
    }
    printf("GigabyteBlackwellGPUWriteTest: %d check(s) failed\n", failures);
    return(1);
}
