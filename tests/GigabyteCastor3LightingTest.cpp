/*---------------------------------------------------------*\
| GigabyteCastor3LightingTest.cpp                           |
|                                                           |
|   Checks which HID reports the Gigabyte Castor3 AIO       |
|   controller sends for SDK frames and mode updates,       |
|   against a recording HID stub.                           |
|                                                           |
|   Linked with the objects of the headless build, minus    |
|   the one holding main(); the hid_* functions below take  |
|   the place of the shared hidapi library's.               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>
#include <hidapi.h>
#include "GigabyteCastor3Controller.h"
#include "RGBController_GigabyteCastor3.h"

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
| Recording HID stub: keeps the first payload bytes of each |
| report (after the report ID) and can fail the next N      |
| writes                                                    |
\*---------------------------------------------------------*/
struct hid_device_
{
    std::vector<std::vector<unsigned char>> sent;
    int                                     fail_writes = 0;
};

extern "C"
{
    int HID_API_EXPORT_CALL hid_write(hid_device* dev, const unsigned char* data, size_t length)
    {
        if(dev->fail_writes > 0)
        {
            dev->fail_writes--;
            return(-1);
        }
        dev->sent.emplace_back(data + 1, data + 8);
        return((int)length);
    }

    int HID_API_EXPORT_CALL hid_read_timeout(hid_device*, unsigned char*, size_t, int)
    {
        return(0);
    }

    int HID_API_EXPORT_CALL hid_get_serial_number_string(hid_device*, wchar_t* string, size_t maxlen)
    {
        if(maxlen > 0)
        {
            string[0] = L'\0';
        }
        return(0);
    }

    void HID_API_EXPORT_CALL hid_close(hid_device*)
    {
    }
}

/*---------------------------------------------------------*\
| Runs updates on the test thread instead of through the    |
| device-call thread                                        |
\*---------------------------------------------------------*/
class TestDevice : public RGBController_GigabyteCastor3
{
public:
    using RGBController_GigabyteCastor3::RGBController_GigabyteCastor3;

    void SetModeNow(int mode)
    {
        active_mode = mode;
        DeviceUpdateMode();
    }

    int ModeIndex(const char* name)
    {
        for(std::size_t i = 0; i < modes.size(); i++)
        {
            if(modes[i].name == name)
            {
                return((int)i);
            }
        }
        return(-1);
    }

    void SetActiveMode(int mode)
    {
        active_mode = mode;
    }

    void SetActiveBrightness(unsigned int brightness)
    {
        modes[active_mode].brightness = brightness;
    }

    const mode& Mode(int index)
    {
        return(modes[index]);
    }
};

static bool Sent(const hid_device_& dev, unsigned char command)
{
    for(const std::vector<unsigned char>& report : dev.sent)
    {
        if(report[0] == command)
        {
            return(true);
        }
    }
    return(false);
}

static const std::vector<unsigned char>* LastReport(const hid_device_& dev, unsigned char command)
{
    for(std::size_t i = dev.sent.size(); i > 0; i--)
    {
        if(dev.sent[i - 1][0] == command)
        {
            return(&dev.sent[i - 1]);
        }
    }
    return(nullptr);
}

int main()
{
    const RGBColor red   = ToRGBColor(0xFF, 0x00, 0x00);
    const RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);

    /*-----------------------------------------------------*\
    | Static takes SDK colors: the first frame writes the   |
    | effect with colors[0], an unchanged frame writes      |
    | nothing, a new color or brightness writes again       |
    \*-----------------------------------------------------*/
    {
        hid_device_ dev;
        TestDevice* device = new TestDevice(new GigabyteCastor3Controller(&dev, "test"));
        const int static_mode = device->ModeIndex("Static");
        CHECK(static_mode >= 0);
        CHECK(device->Mode(static_mode).color_mode == MODE_COLORS_PER_LED);
        CHECK((device->Mode(static_mode).flags & MODE_FLAG_HAS_PER_LED_COLOR) != 0);
        device->SetActiveMode(static_mode);

        dev.sent.clear();
        device->SetColor(0, red);
        device->DeviceUpdateLEDs();
        CHECK(dev.sent.size() == 3);
        CHECK(Sent(dev, 0xC9));
        CHECK(Sent(dev, 0xB6));
        const std::vector<unsigned char>* cd = LastReport(dev, 0xCD);
        CHECK(cd != nullptr && (*cd)[1] == 0xFF && (*cd)[2] == 0x00 && (*cd)[3] == 0x00);

        dev.sent.clear();
        for(int i = 0; i < 100; i++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(dev.sent.empty());

        device->SetColor(0, green);
        device->DeviceUpdateLEDs();
        cd = LastReport(dev, 0xCD);
        CHECK(dev.sent.size() == 3);
        CHECK(cd != nullptr && (*cd)[1] == 0x00 && (*cd)[2] == 0xFF && (*cd)[3] == 0x00);

        dev.sent.clear();
        device->SetActiveBrightness(device->Mode(static_mode).brightness_min);
        device->DeviceUpdateLEDs();
        CHECK(dev.sent.size() == 3);

        /*-------------------------------------------------*\
        | An explicit mode update always re-applies         |
        \*-------------------------------------------------*/
        dev.sent.clear();
        device->DeviceUpdateMode();
        CHECK(dev.sent.size() == 3);
        dev.sent.clear();
        device->DeviceUpdateLEDs();
        CHECK(dev.sent.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | A failed write leaves the next identical frame        |
    | eligible, so it is retried                            |
    \*-----------------------------------------------------*/
    {
        hid_device_ dev;
        TestDevice* device = new TestDevice(new GigabyteCastor3Controller(&dev, "test"));
        device->SetActiveMode(device->ModeIndex("Static"));
        device->SetColor(0, red);

        dev.sent.clear();
        dev.fail_writes = 1;
        device->DeviceUpdateLEDs();
        CHECK(dev.sent.empty());

        device->DeviceUpdateLEDs();
        CHECK(dev.sent.size() == 3);

        dev.sent.clear();
        device->DeviceUpdateLEDs();
        CHECK(dev.sent.empty());

        delete device;
    }

    /*-----------------------------------------------------*\
    | In a hardware effect, SDK frames do not restart the   |
    | animation; only a mode update writes                  |
    \*-----------------------------------------------------*/
    {
        hid_device_ dev;
        TestDevice* device = new TestDevice(new GigabyteCastor3Controller(&dev, "test"));
        const int pulse_mode = device->ModeIndex("Pulse");
        CHECK(pulse_mode >= 0);

        dev.sent.clear();
        device->SetModeNow(pulse_mode);
        CHECK(Sent(dev, 0xC9));
        CHECK(Sent(dev, 0xB6));

        dev.sent.clear();
        device->SetColor(0, green);
        for(int i = 0; i < 10; i++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(dev.sent.empty());

        delete device;
    }

    if(failures == 0)
    {
        printf("GigabyteCastor3LightingTest: all checks passed\n");
        return(0);
    }
    printf("GigabyteCastor3LightingTest: %d check(s) failed\n", failures);
    return(1);
}
