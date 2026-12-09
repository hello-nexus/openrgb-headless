/*---------------------------------------------------------*\
| PalitGPUv2DirectTest.cpp                                  |
|                                                           |
|   Checks the Direct-mode register writes of the Palit v2  |
|   GPU controller against a recording I2C bus that also    |
|   answers register reads.                                 |
|                                                           |
|   Build from the repository root after a normal build:    |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/PalitGPUv2DirectTest.cpp RGBController.o ...  |
|     linked with the objects of the headless build, minus  |
|     the one holding main().                               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <vector>
#include "PalitGPUv2Controller.h"
#include "RGBController_PalitGPUv2.h"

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
| Holds the card's registers, records every register write  |
| and can fail the next N writes or the next write to one   |
| register                                                  |
\*---------------------------------------------------------*/
class RecordingBus : public i2c_smbus_interface
{
public:
    u8                  regs[256];
    std::vector<u8>     writes;
    int                 fail_writes = 0;
    int                 fail_reg    = -1;

    RecordingBus()
    {
        memset(regs, 0, sizeof(regs));
    }

    s32 i2c_smbus_xfer(u8, char read_write, u8 command, int, i2c_smbus_data* data) override
    {
        if(read_write == I2C_SMBUS_WRITE)
        {
            if(fail_writes > 0)
            {
                fail_writes--;
                return(-1);
            }
            if(fail_reg == command)
            {
                fail_reg = -1;
                return(-1);
            }
            writes.push_back(command);
            regs[command] = data->byte;
            return(0);
        }

        data->byte = regs[command];
        return(0);
    }

    s32 i2c_xfer(u8, char, int*, u8*) override
    {
        return(-1);
    }

    bool Wrote(u8 reg) const
    {
        for(u8 w : writes)
        {
            if(w == reg)
            {
                return(true);
            }
        }
        return(false);
    }
};

/*---------------------------------------------------------*\
| Runs mode updates directly, on the test thread, instead   |
| of through the device-call thread                         |
\*---------------------------------------------------------*/
class TestDevice : public RGBController_PalitGPUv2
{
public:
    using RGBController_PalitGPUv2::RGBController_PalitGPUv2;

    void SetModeNow(int mode)
    {
        active_mode = mode;
        DeviceUpdateMode();
    }
};

static TestDevice* MakeDevice(RecordingBus& bus)
{
    PalitGPUv2Controller* controller = new PalitGPUv2Controller(&bus, 0x49, "Test Palit");
    return(new TestDevice(controller));
}

int main()
{
    const RGBColor red   = ToRGBColor(0xFF, 0x00, 0x00);
    const RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);

    /*-----------------------------------------------------*\
    | First frame writes the full sequence even when the    |
    | startup read matches, then an unchanged color writes  |
    | nothing and a changed one only the color registers    |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        bus.regs[PALIT_V2_RED_REGISTER] = 0xFF;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_CONTROL_REGISTER));
        CHECK(bus.regs[PALIT_V2_CONTROL_REGISTER] == PALIT_V2_STATIC_SOFTWARE);

        bus.writes.clear();
        for(int i = 0; i < 100; i++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(bus.writes.empty());

        device->SetColor(0, green);
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 3);
        CHECK(!bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(!bus.Wrote(PALIT_V2_CONTROL_REGISTER));
        CHECK(!bus.Wrote(PALIT_V2_SPEED_REGISTER));
        CHECK(bus.regs[PALIT_V2_RED_REGISTER] == 0x00);
        CHECK(bus.regs[PALIT_V2_GREEN_REGISTER] == 0xFF);

        delete device;
    }

    /*-----------------------------------------------------*\
    | A failed color write sends the next frame through the |
    | full sequence, even with the same color               |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        device->DeviceUpdateLEDs();

        device->SetColor(0, green);
        bus.fail_writes = 1;
        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 2);

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | A mode update to Direct writes the Direct sequence,   |
    | after which the same color writes nothing             |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        CHECK(device->GetModeName(1) == "Direct");
        device->SetModeNow(1);
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_CONTROL_REGISTER));

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        /*-------------------------------------------------*\
        | A mode update to Off and then a frame rewrites    |
        | the full static sequence                          |
        \*-------------------------------------------------*/
        device->SetModeNow(0);
        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);

        delete device;
    }

    /*-----------------------------------------------------*\
    | A mode update after steady frames resends the full    |
    | sequence even with the same color                     |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        device->DeviceUpdateLEDs();
        device->DeviceUpdateLEDs();

        bus.regs[PALIT_V2_CONTROL_REGISTER] = 0x00;
        bus.writes.clear();
        device->SetModeNow(1);
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_CONTROL_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_BRIGHTNESS_REGISTER));
        CHECK(bus.regs[PALIT_V2_CONTROL_REGISTER] == 0x01);

        delete device;
    }

    /*-----------------------------------------------------*\
    | In Direct a failed write resends the Direct sequence  |
    | on the next frame, so the brightness comes back too   |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        device->SetModeNow(1);

        device->SetColor(0, green);
        bus.fail_writes = 1;
        device->DeviceUpdateLEDs();

        bus.regs[PALIT_V2_BRIGHTNESS_REGISTER] = 0x00;
        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_BRIGHTNESS_REGISTER));
        CHECK(bus.regs[PALIT_V2_GREEN_REGISTER] == 0xFF);
        CHECK(bus.regs[PALIT_V2_BRIGHTNESS_REGISTER] != 0x00);

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | A failed mode or control write in the static sequence |
    | sends the next frame through the full sequence again  |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        bus.fail_reg = PALIT_V2_CONTROL_REGISTER;
        device->DeviceUpdateLEDs();
        CHECK(bus.regs[PALIT_V2_CONTROL_REGISTER] != PALIT_V2_STATIC_SOFTWARE);

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.size() == 6);
        CHECK(bus.regs[PALIT_V2_CONTROL_REGISTER] == PALIT_V2_STATIC_SOFTWARE);

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.writes.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | A failed mode update into Direct sends the next frame |
    | through the Direct sequence                           |
    \*-----------------------------------------------------*/
    {
        RecordingBus bus;
        TestDevice* device = MakeDevice(bus);

        device->SetColor(0, red);
        bus.fail_reg = PALIT_V2_BRIGHTNESS_REGISTER;
        device->SetModeNow(1);
        CHECK(bus.regs[PALIT_V2_BRIGHTNESS_REGISTER] == 0x00);

        bus.writes.clear();
        device->DeviceUpdateLEDs();
        CHECK(bus.Wrote(PALIT_V2_MODE_REGISTER));
        CHECK(bus.Wrote(PALIT_V2_BRIGHTNESS_REGISTER));
        CHECK(bus.regs[PALIT_V2_BRIGHTNESS_REGISTER] != 0x00);

        delete device;
    }

    if(failures == 0)
    {
        printf("PalitGPUv2DirectTest: all checks passed\n");
        return(0);
    }

    printf("PalitGPUv2DirectTest: %d check(s) failed\n", failures);
    return(1);
}
