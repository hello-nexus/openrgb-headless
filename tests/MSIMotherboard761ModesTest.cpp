/*---------------------------------------------------------*\
| MSIMotherboard761ModesTest.cpp                            |
|                                                           |
|   Tests RGBController_MSIMotherboard761 mode catalog,     |
|   live readback decoding, live mode updates, and flash    |
|   save behavior.                                          |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include <hidapi.h>
#include "MSIMotherboard761Controller.h"
#include "RGBController_MSIMotherboard761.h"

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

struct hid_device_
{
    std::vector<std::vector<unsigned char>> sent_reports;
    std::vector<unsigned char>              setup_readback;
    std::wstring                            manufacturer = L"MSI";
    std::wstring                            product      = L"MYSTIC LIGHT";
    std::wstring                            serial       = L"7E5600000001";
    bool                                    fail_writes  = false;
    bool                                    closed       = false;
};

extern "C"
{

int HID_API_EXPORT_CALL hid_send_feature_report(hid_device* dev, const unsigned char* data, size_t length)
{
    if(!dev || !data || dev->fail_writes)
    {
        return -1;
    }
    dev->sent_reports.emplace_back(data, data + length);
    return (int)length;
}

int HID_API_EXPORT_CALL hid_get_feature_report(hid_device* dev, unsigned char* data, size_t length)
{
    if(!dev || !data || length == 0)
    {
        return -1;
    }
    if((data[0] == 0x50) && !dev->setup_readback.empty())
    {
        size_t copy_len = dev->setup_readback.size() < length ? dev->setup_readback.size() : length;
        memcpy(data, dev->setup_readback.data(), copy_len);
        return (int)copy_len;
    }
    return (int)length;
}

int HID_API_EXPORT_CALL hid_get_manufacturer_string(hid_device* dev, wchar_t* string, size_t maxlen)
{
    if(!dev || !string || maxlen == 0)
    {
        return -1;
    }
    size_t n = dev->manufacturer.size() < (maxlen - 1) ? dev->manufacturer.size() : (maxlen - 1);
    memcpy(string, dev->manufacturer.c_str(), n * sizeof(wchar_t));
    string[n] = L'\0';
    return 0;
}

int HID_API_EXPORT_CALL hid_get_product_string(hid_device* dev, wchar_t* string, size_t maxlen)
{
    if(!dev || !string || maxlen == 0)
    {
        return -1;
    }
    size_t n = dev->product.size() < (maxlen - 1) ? dev->product.size() : (maxlen - 1);
    memcpy(string, dev->product.c_str(), n * sizeof(wchar_t));
    string[n] = L'\0';
    return 0;
}

int HID_API_EXPORT_CALL hid_get_serial_number_string(hid_device* dev, wchar_t* string, size_t maxlen)
{
    if(!dev || !string || maxlen == 0)
    {
        return -1;
    }
    size_t n = dev->serial.size() < (maxlen - 1) ? dev->serial.size() : (maxlen - 1);
    memcpy(string, dev->serial.c_str(), n * sizeof(wchar_t));
    string[n] = L'\0';
    return 0;
}

void HID_API_EXPORT_CALL hid_close(hid_device* dev)
{
    if(dev)
    {
        dev->closed = true;
    }
}

} // extern "C"

static std::vector<unsigned char> MakeWaveReadback()
{
    std::vector<unsigned char> buf(290, 0x00);
    buf[0] = 0x50;
    const int active_rows[] = { 0, 1, 2, 9, 17 };
    for(int r : active_rows)
    {
        buf[r * 16 + 1]  = 0x01;
        buf[r * 16 + 2]  = 0xFF;
        buf[r * 16 + 6]  = 0xFF;
        buf[r * 16 + 10] = 0xFF;
        buf[r * 16 + 11] = 0xFF;
        buf[r * 16 + 12] = 0xFF;
        buf[r * 16 + 13] = 0xFF;
        buf[r * 16 + 14] = 0x03;
        buf[r * 16 + 15] = 0x12;
        buf[r * 16 + 16] = 0x1E;
    }
    return buf;
}

class TestDevice : public RGBController_MSIMotherboard761
{
public:
    using RGBController_MSIMotherboard761::RGBController_MSIMotherboard761;
    using RGBController::modes;
    using RGBController::active_mode;
};

static int FindMode(TestDevice& ctrl, const char* name)
{
    for(std::size_t i = 0; i < ctrl.modes.size(); i++)
    {
        if(ctrl.modes[i].name == name)
        {
            return (int)i;
        }
    }
    return -1;
}

static void TestModeCatalogAndLiveDecode()
{
    hid_device_ dev;
    dev.setup_readback = MakeWaveReadback();

    {
        auto* low = new MSIMotherboard761Controller(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
        TestDevice rgb(low);

        /* Init including zone setup must not send a setup report */
        CHECK(dev.sent_reports.empty());

        /* Exposed mode catalog matches contract */
        CHECK(rgb.modes.size() == 7);
        int idx_direct    = FindMode(rgb, "Direct");
        int idx_off       = FindMode(rgb, "Off");
        int idx_wave      = FindMode(rgb, "Wave");
        int idx_steady    = FindMode(rgb, "Steady");
        int idx_flame     = FindMode(rgb, "Flame");
        int idx_lightning = FindMode(rgb, "Lightning");
        int idx_meteor    = FindMode(rgb, "Meteor");

        CHECK(idx_direct    >= 0);
        CHECK(idx_off       >= 0);
        CHECK(idx_wave      >= 0);
        CHECK(idx_steady    >= 0);
        CHECK(idx_flame     >= 0);
        CHECK(idx_lightning >= 0);
        CHECK(idx_meteor    >= 0);

        /* Active mode and parameters decoded from Wave readback */
        CHECK(rgb.active_mode == idx_wave);
        CHECK(rgb.modes[idx_wave].speed == 2);
        CHECK(rgb.modes[idx_wave].brightness == 4);
        CHECK(rgb.modes[idx_wave].speed_min == 0 && rgb.modes[idx_wave].speed_max == 2);
        CHECK(rgb.modes[idx_wave].brightness_min == 1 && rgb.modes[idx_wave].brightness_max == 5);
        CHECK(rgb.modes[idx_wave].color_mode == MODE_COLORS_RANDOM);

        /* Mode-specific color counts and capability flags */
        CHECK(rgb.modes[idx_steady].colors_min == 1 && rgb.modes[idx_steady].colors_max == 1);
        CHECK(rgb.modes[idx_flame].colors_min == 2 && rgb.modes[idx_flame].colors_max == 2);
        CHECK(rgb.modes[idx_lightning].colors_min == 1 && rgb.modes[idx_lightning].colors_max == 1);
        CHECK(rgb.modes[idx_meteor].colors_min == 1 && rgb.modes[idx_meteor].colors_max == 1);
        CHECK((rgb.modes[idx_meteor].flags & MODE_FLAG_HAS_RANDOM_COLOR) != 0);
        CHECK((rgb.modes[idx_meteor].flags & MODE_FLAG_HAS_DIRECTION_LR) != 0);

        /* Meteor through RGBController: rainbow vs custom and direction */
        dev.sent_reports.clear();
        rgb.active_mode = idx_meteor;
        rgb.modes[idx_meteor].color_mode = MODE_COLORS_RANDOM;
        rgb.modes[idx_meteor].direction  = MODE_DIRECTION_LEFT;
        rgb.modes[idx_meteor].speed      = 1;
        rgb.modes[idx_meteor].brightness = 4;
        rgb.DeviceUpdateMode();
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][289] == 0x00);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == MSI_761_MODE_METEOR);
        CHECK(dev.sent_reports[0][0 * 16 + 14] == 0x03);
        CHECK(dev.sent_reports[0][0 * 16 + 15] == 0x11);

        dev.sent_reports.clear();
        rgb.modes[idx_meteor].color_mode = MODE_COLORS_MODE_SPECIFIC;
        rgb.modes[idx_meteor].direction  = MODE_DIRECTION_RIGHT;
        rgb.modes[idx_meteor].colors[0]  = ToRGBColor(0x11, 0x22, 0x33);
        rgb.DeviceUpdateMode();
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][289] == 0x00);
        CHECK(dev.sent_reports[0][0 * 16 + 2] == 0x11);
        CHECK(dev.sent_reports[0][0 * 16 + 3] == 0x22);
        CHECK(dev.sent_reports[0][0 * 16 + 4] == 0x33);
        CHECK(dev.sent_reports[0][0 * 16 + 15] == 0x71);

        /* Live mode update writes RAM only */
        dev.sent_reports.clear();
        rgb.active_mode = idx_flame;
        rgb.modes[idx_flame].speed      = 2;
        rgb.modes[idx_flame].brightness = 3;
        rgb.modes[idx_flame].colors[0]  = ToRGBColor(0xAA, 0x11, 0x22);
        rgb.modes[idx_flame].colors[1]  = ToRGBColor(0x33, 0x44, 0xBB);
        rgb.DeviceUpdateMode();

        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][0] == 0x50);
        CHECK(dev.sent_reports[0][289] == 0x00);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == MSI_761_MODE_FLAME);
        CHECK(dev.sent_reports[0][0 * 16 + 2] == 0xAA);
        CHECK(dev.sent_reports[0][0 * 16 + 5] == 0x33);
        CHECK(dev.sent_reports[0][0 * 16 + 14] == 0x01);
        CHECK(dev.sent_reports[0][0 * 16 + 15] == 0x2E);

        /* A save writes flash once and reports success */
        dev.sent_reports.clear();
        CHECK(rgb.SaveModeChecked());
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][289] == 0x01);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == MSI_761_MODE_FLAME);

        /* A save the board did not take reports failure */
        dev.fail_writes = true;
        CHECK(!rgb.SaveModeChecked());
        dev.fail_writes = false;
        CHECK(rgb.SaveModeChecked());

        /* Switching to Direct writes RAM only; saving in Direct is a no-op */
        dev.sent_reports.clear();
        rgb.active_mode = idx_direct;
        rgb.DeviceUpdateMode();
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == MSI_761_MODE_DIRECT);
        CHECK(dev.sent_reports[0][289] == 0x00);

        dev.sent_reports.clear();
        CHECK(!rgb.SaveModeChecked());
        CHECK(dev.sent_reports.empty());
    }

    /* Destructor sends no setup report */
    CHECK(dev.sent_reports.empty());
    CHECK(dev.closed);
}

static void TestUnexposedLiveModeReportsMinusOne()
{
    const unsigned char unexposed_modes[] = { 0x04, 0x05, 0x07, 0x0A };
    for(unsigned char raw : unexposed_modes)
    {
        hid_device_ dev;
        dev.setup_readback = MakeWaveReadback();
        for(int r = 0; r < 3; r++)
        {
            dev.setup_readback[r * 16 + 1] = raw;
        }

        auto* low = new MSIMotherboard761Controller(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
        TestDevice rgb(low);

        CHECK(rgb.active_mode == -1);
        CHECK(rgb.GetActiveMode() == -1);
        CHECK(dev.sent_reports.empty());

        rgb.DeviceUpdateMode();
        CHECK(!rgb.SaveModeChecked());
        CHECK(dev.sent_reports.empty());
    }

    /* Linked rows following an unexposed select-all mode also report no active mode */
    {
        hid_device_ dev;
        dev.setup_readback = MakeWaveReadback();
        for(int r = 0; r < 3; r++)
        {
            dev.setup_readback[r * 16 + 15] = 0x95;
        }
        dev.setup_readback[17 * 16 + 1] = 0x07;

        auto* low = new MSIMotherboard761Controller(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
        TestDevice rgb(low);

        CHECK(rgb.active_mode == -1);
        CHECK(rgb.GetActiveMode() == -1);
        CHECK(dev.sent_reports.empty());
    }
}

int main()
{
    TestModeCatalogAndLiveDecode();
    TestUnexposedLiveModeReportsMinusOne();

    if(failures == 0)
    {
        printf("PASS: all MSIMotherboard761Modes tests passed\n");
        return 0;
    }

    printf("FAIL: %d failure(s)\n", failures);
    return 1;
}
