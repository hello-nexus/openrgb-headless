/*---------------------------------------------------------*\
| MSIMotherboard761Test.cpp                                 |
|                                                           |
|   Byte-level HID feature report tests for                 |
|   MSIMotherboard761Controller across MS-7E56 (no JAF)     |
|   MS-7E42 (two JARGB), and every other 761 board row.     |
|                                                           |
|   Build and run, no OpenRGB build needed:                 |
|     c++ -std=c++17 -Wall -Wextra \                        |
|       -I . -I RGBController -I dependencies/json \        |
|       -I dependencies/hidapi-win/include \                |
|       -I Controllers/MSIMotherboardController \           |
|       -I Controllers/MSIMotherboardController/MSIMotherboard761Controller \
|       tests/MSIMotherboard761Test.cpp \                   |
|       Controllers/MSIMotherboardController/MSIMotherboard761Controller/MSIMotherboard761Controller.cpp \
|       StringUtils.cpp -o msi761_test && ./msi761_test     |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <hidapi.h>
#include "LogManager.h"
#include "MSIMotherboard761Controller.h"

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
| Deterministic fake clock for keepalive and timing tests   |
\*---------------------------------------------------------*/
static std::chrono::steady_clock::time_point fake_now =
    std::chrono::steady_clock::time_point(std::chrono::seconds(100));

static std::chrono::steady_clock::time_point FakeClock()
{
    return fake_now;
}

static void AdvanceClockMs(int ms)
{
    fake_now += std::chrono::milliseconds(ms);
}

/*---------------------------------------------------------*\
| Minimal LogManager stub for standalone compilation        |
\*---------------------------------------------------------*/
struct CapturedLog
{
    unsigned int level;
    std::string  text;
};

static std::vector<CapturedLog> captured_logs;

LogManager::LogManager() {}
LogManager::~LogManager() {}
LogManager* LogManager::get()
{
    static LogManager instance;
    return &instance;
}
void LogManager::LogEntry(const char*, int, unsigned int level, const char* fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    captured_logs.push_back({ level, std::string(buf) });
}

static bool HasWarningContaining(const std::string& needle)
{
    for(const auto& entry : captured_logs)
    {
        if((entry.level == LL_WARNING) && (entry.text.find(needle) != std::string::npos))
        {
            return true;
        }
    }
    return false;
}

static unsigned int CountWarningsContaining(const std::string& needle)
{
    unsigned int count = 0;
    for(const auto& entry : captured_logs)
    {
        if((entry.level == LL_WARNING) && (entry.text.find(needle) != std::string::npos))
        {
            count++;
        }
    }
    return count;
}

/*---------------------------------------------------------*\
| Recording HID stub                                        |
\*---------------------------------------------------------*/
struct hid_device_
{
    std::vector<std::vector<unsigned char>> sent_reports;
    std::vector<unsigned char>              setup_readback;
    std::wstring                            manufacturer = L"MSI";
    std::wstring                            product      = L"MYSTIC LIGHT";
    std::wstring                            serial       = L"7E5600000001";
    bool                                    fail_writes  = false;
    bool                                    closed       = false;
    bool                                    fail_setup_read = false;
    unsigned int                            setup_reads  = 0;
};

extern "C"
{

int hid_send_feature_report(hid_device* dev, const unsigned char* data, size_t length)
{
    if(!dev || !data)
    {
        return -1;
    }
    if(dev->fail_writes)
    {
        return -1;
    }
    dev->sent_reports.emplace_back(data, data + length);
    return (int)length;
}

int hid_get_feature_report(hid_device* dev, unsigned char* data, size_t length)
{
    if(!dev || !data || length == 0)
    {
        return -1;
    }

    if(data[0] == 0x50)
    {
        dev->setup_reads++;

        if(dev->fail_setup_read)
        {
            return -1;
        }
    }

    if((data[0] == 0x50) && !dev->setup_readback.empty())
    {
        size_t copy_len = dev->setup_readback.size() < length ? dev->setup_readback.size() : length;
        memcpy(data, dev->setup_readback.data(), copy_len);
        return (int)copy_len;
    }

    return (int)length;
}

int hid_get_manufacturer_string(hid_device* dev, wchar_t* string, size_t maxlen)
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

int hid_get_product_string(hid_device* dev, wchar_t* string, size_t maxlen)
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

int hid_get_serial_number_string(hid_device* dev, wchar_t* string, size_t maxlen)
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

void hid_close(hid_device* dev)
{
    if(dev)
    {
        dev->closed = true;
    }
}

} // extern "C"

static std::vector<unsigned char> MakeMs7E56Readback()
{
    std::vector<unsigned char> buf(290, 0x00);
    buf[0] = 0x50;
    const int active_rows[] = { 0, 1, 2, 9, 17 };
    for(int r : active_rows)
    {
        buf[r * 16 + 1]  = 0x01;
        buf[r * 16 + 2]  = 0xFF;
        buf[r * 16 + 14] = 0x03;
        buf[r * 16 + 15] = 0x15;
        buf[r * 16 + 16] = 0x3C;
    }
    return buf;
}

static void TestMs7E56NoJaf(const char* board_name)
{
    hid_device_ dev;
    dev.setup_readback = MakeMs7E56Readback();
    captured_logs.clear();

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", board_name);
    ctrl.SetClockForTesting(&FakeClock);

    CHECK(HasWarningContaining(std::string("[MSI761] init: board=") + board_name + " zones(3)=[JARGB1,JARGB2,JARGB3]"));

    const std::vector<MSI_ZONE>* zones = ctrl.GetSupportedZones();
    CHECK(zones != nullptr);
    CHECK(zones->size() == 3);
    CHECK((*zones)[0] == MSI_ZONE_JARGB_1);
    CHECK((*zones)[1] == MSI_ZONE_JARGB_2);
    CHECK((*zones)[2] == MSI_ZONE_JARGB_3);

    CHECK(dev.sent_reports.size() == 1);
    const auto& setup = dev.sent_reports[0];
    CHECK(setup.size() == 290);
    CHECK(setup[0] == 0x50);
    CHECK(setup[0 * 16 + 1] == 0x09);
    CHECK(setup[1 * 16 + 1] == 0x09);
    CHECK(setup[2 * 16 + 1] == 0x09);

    for(int col = 1; col <= 16; col++)
    {
        CHECK(setup[3 * 16 + col] == 0x00);
    }

    CHECK(setup[9 * 16 + 1] == 0x01);
    CHECK(setup[9 * 16 + 2] == 0xFF);

    dev.sent_reports.clear();
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.size() == 3);
    for(std::size_t i = 0; i < 3; i++)
    {
        CHECK(dev.sent_reports[i].size() == sizeof(FeaturePacket_PerLED_761));
        CHECK(dev.sent_reports[i][0] == 0x51);
        CHECK(dev.sent_reports[i][1] == 0x09);
        CHECK(dev.sent_reports[i][2] == 0x04);
        CHECK(dev.sent_reports[i][3] == (unsigned char)i);
    }

    /* JAF writes and zone count changes are ignored */
    dev.sent_reports.clear();
    ctrl.SetZoneLEDCount(MSI_ZONE_JAF, 60);
    ctrl.SetLedColor(MSI_ZONE_JAF, 0, 0x11, 0x22, 0x33);
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.empty());

    /* Dirty single-header write sends only JARGB 2 with exact RGB bytes */
    dev.sent_reports.clear();
    ctrl.SetLedColor(MSI_ZONE_JARGB_2, 5, 0xAA, 0xBB, 0xCC);
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.size() == 1);
    CHECK(dev.sent_reports[0][0] == 0x51);
    CHECK(dev.sent_reports[0][2] == 0x04);
    CHECK(dev.sent_reports[0][3] == 0x01);
    CHECK(dev.sent_reports[0][7 + 5 * 3 + 0] == 0xAA);
    CHECK(dev.sent_reports[0][7 + 5 * 3 + 1] == 0xBB);
    CHECK(dev.sent_reports[0][7 + 5 * 3 + 2] == 0xCC);

    /* Keepalive after clock advance never emits JAF */
    AdvanceClockMs(1100);
    dev.sent_reports.clear();
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.size() == 1);
    CHECK(dev.sent_reports[0][2] == 0x04);

    /* SetDirectMode marks only the supported headers dirty */
    dev.sent_reports.clear();
    ctrl.SetDirectMode(true);
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.size() == 3);
    for(const auto& rpt : dev.sent_reports)
    {
        CHECK(rpt[2] == 0x04);
    }
}

static void TestBoundedTimingLogsAndUnsupportedHeaderOmission()
{
    hid_device_ dev;
    dev.setup_readback = MakeMs7E56Readback();
    captured_logs.clear();

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
    ctrl.SetClockForTesting(&FakeClock);
    captured_logs.clear();

    /* Initial windows emit bounded timing summaries, then steady state goes quiet */
    for(int w = 0; w < 5; w++)
    {
        ctrl.Update(false);
        AdvanceClockMs(5100);
        ctrl.Update(false);
    }

    CHECK(CountWarningsContaining("[MSI761] timing:") == 3);
    CHECK(!HasWarningContaining(" jaf="));
    CHECK(!HasWarningContaining(" jpipe1="));
    CHECK(HasWarningContaining(" jargb1="));
    CHECK(HasWarningContaining(" jargb2="));
    CHECK(HasWarningContaining(" jargb3="));

    /* Persistent write failures back off exponentially instead of flooding */
    dev.fail_writes = true;
    for(int w = 0; w < 6; w++)
    {
        ctrl.SetLedColor(MSI_ZONE_JARGB_1, 0, (unsigned char)(w + 1), 0x02, 0x03);
        CHECK(!ctrl.Update(false));
        AdvanceClockMs(5100);
        ctrl.Update(false);
    }
    /* Backoff logs strictly fewer times than failing windows */
    CHECK(CountWarningsContaining("[MSI761] timing:") == 6);

    /* A clean window resets anomaly backoff so the next failure logs immediately */
    dev.fail_writes = false;
    ctrl.Update(false);
    AdvanceClockMs(5100);
    ctrl.Update(false);
    CHECK(CountWarningsContaining("[MSI761] timing:") == 6);

    dev.fail_writes = true;
    ctrl.SetLedColor(MSI_ZONE_JARGB_1, 0, 0x77, 0x02, 0x03);
    CHECK(!ctrl.Update(false));
    AdvanceClockMs(5100);
    dev.fail_writes = false;
    ctrl.Update(false);
    CHECK(CountWarningsContaining("[MSI761] timing:") == 7);
}

static uint64_t HashReports(const std::vector<std::vector<unsigned char>>& reports, size_t& total_bytes)
{
    uint64_t h = 14695981039346656037ULL;
    total_bytes = 0;
    for(const auto& r : reports)
    {
        total_bytes += r.size();
        uint64_t len = r.size();
        for(int b = 0; b < 8; b++)
        {
            h ^= (len >> (b * 8)) & 0xFF;
            h *= 1099511628211ULL;
        }
        for(unsigned char c : r)
        {
            h ^= c;
            h *= 1099511628211ULL;
        }
    }
    return h;
}

static void TestAllNonMs7E56BoardsMatchOriginHeadlessGolden()
{
    struct GoldenRow
    {
        const char* name;
        size_t      report_count;
        size_t      total_bytes;
        uint64_t    fnv64;
    };

    /* Generated from origin/headless over: init, Update, SetDirectMode,
       SetZoneLEDCount (including unsized headers), SetLedColor (including
       board zones), SetZoneColor, and keepalive rounds. */
    static const GoldenRow rows[] =
    {
        { "MSI MAG X870 TOMAHAWK WIFI (MS-7E51)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG B850M MORTAR WIFI (MS-7E61)",           23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MPG B850I EDGE TI WIFI (MS-7E79)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI X870 GAMING PLUS WIFI (MS-7E47)",           23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850 GAMING PLUS WIFI6E (MS-7E80)",         23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850M GAMING PLUS WIFI6E (MS-7E81)",        23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MPG X870E CARBON WIFI (MS-7E49)",           24, 16137, 0xfe7d092066b5bae1ULL },
        { "MSI Z890 GAMING PLUS WIFI (MS-7E34)",           23, 15847, 0x12f319b99ae51409ULL },
        { "MSI Z890 GAMING PLUS WIFI6E (MS-7E34)",         23, 15847, 0x12f319b99ae51409ULL },
        { "MSI X870E GAMING PLUS WIFI (MS-7E70)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG X870E TOMAHAWK WIFI (MS-7E59)",         23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850M GAMING PLUS WIFI (MS-7E66)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO X870E-P WIFI (MS-7E70)",                23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MPG X870I EDGE TI EVO WIFI (MS-7E50)",      23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO X870-P WIFI (MS-7E47)",                 23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MPG X870E EDGE TI WIFI (MS-7E59)",          27, 18755, 0xf93c6475b31474c5ULL },
        { "MSI MAG B850 TOMAHAWK MAX WIFI (MS-7E62)",      23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B850M-P WIFI (MS-7E71)",                23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG Z890 TOMAHAWK WIFI (MS-7E32)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MPG B850 EDGE TI WIFI (MS-7E62)",           27, 18755, 0xf93c6475b31474c5ULL },
        { "MSI PRO B850M-VC WIFI6E (MS-7E71)",             23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG B850 TOMAHAWK WIFI (MS-7E53)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MEG Z890 UNIFY-X (MS-7E20)",                23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO X870E-S EVO WIFI (MS-7E86)",            23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG X870E GAMING MAX WIFI (MS-7E86)",       23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO Z890-P WIFI (MS-7E34)",                 23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850 GAMING PLUS WIFI PZ (MS-7E75)",        23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG X870E TOMAHAWK MAX WIFI PZ (MS-7E84)",  23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B850M-A WIFI PZ (MS-7E78)",             23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850MPOWER (MS-7E83)",                      23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B840M GAMING WIFI6E (MS-7E76)",             23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B850M-A WIFI (MS-7E66)",                23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B850-S WIFI6E (MS-7E80)",               23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850M GAMING WIFI (MS-7E82)",               23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B850-S EVO WIFI (MS-7E97)",             23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MEG X870E GODLIKE (MS-7E48)",               27, 18755, 0x2482e3421f6b98e0ULL },
        { "MSI MEG X870E GODLIKE MAX (MS-7E48)",           27, 18755, 0x2410c9785f6a2fa0ULL },
        { "MSI B850M GAMING WIFI6E (MS-7E87)",             23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B840-P WIFI (MS-7E57)",                 23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MEG X870E ACE MAX (MS-7E85)",               23, 15847, 0x12f319b99ae51409ULL },
        { "MSI B850 GAMING PRO WIFI6E (MS-7E89)",          23, 15847, 0x12f319b99ae51409ULL },
        { "MSI PRO B860-P WIFI (MS-7E41)",                 23, 15847, 0x12f319b99ae51409ULL },
        { "MSI MAG X870E TOMAHAWK MAX WIFI (MS-7E59)",     23, 15847, 0x12f319b99ae51409ULL },
    };

    for(const auto& row : rows)
    {
        fake_now = std::chrono::steady_clock::time_point(std::chrono::seconds(100));
        hid_device_ dev;
        dev.serial = L"7E5900000001";
        MSIMotherboard761Controller ctrl(&dev, "/dev/mock", row.name);
        ctrl.SetClockForTesting(&FakeClock);

        CHECK(ctrl.Update(false));
        ctrl.SetDirectMode(true);
        CHECK(ctrl.Update(false));
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_1, 30);
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_2, 0);
        ctrl.SetZoneLEDCount(MSI_ZONE_JAF, 0);
        CHECK(ctrl.Update(false));
        ctrl.SetLedColor(MSI_ZONE_JAF, 0, 0x11, 0x22, 0x33);
        ctrl.SetLedColor(MSI_ZONE_JARGB_1, 1, 0x44, 0x55, 0x66);
        ctrl.SetLedColor(MSI_ZONE_JARGB_2, 2, 0x77, 0x88, 0x99);
        ctrl.SetLedColor(MSI_ZONE_JARGB_3, 3, 0xAA, 0xBB, 0xCC);
        ctrl.SetLedColor(MSI_ZONE_J_PIPE_1, 0, 0xDD, 0xEE, 0xFF);
        ctrl.SetLedColor(MSI_ZONE_J_PIPE_3, 0, 0x12, 0x34, 0x56);
        ctrl.SetLedColor(MSI_ZONE_J_RGB_1, 0, 0x65, 0x43, 0x21);
        CHECK(ctrl.Update(false));
        ctrl.SetZoneColor(MSI_ZONE_JARGB_1, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60);
        CHECK(ctrl.Update(false));
        for(int k = 0; k < 5; k++)
        {
            AdvanceClockMs(1100);
            CHECK(ctrl.Update(false));
        }

        size_t total_bytes = 0;
        uint64_t digest = HashReports(dev.sent_reports, total_bytes);
        CHECK(dev.sent_reports.size() == row.report_count);
        CHECK(total_bytes == row.total_bytes);
        CHECK(digest == row.fnv64);
    }
}

static void TestAllNonMs7E56BoardsKeepJafAndUnsizedKeepalive()
{
    struct NonMs7E56Board
    {
        const char* name;
        std::size_t expected_update_reports;
        unsigned char expected_pipe1_leds;
        bool has_board_zones;
    };

    static const NonMs7E56Board boards[] =
    {
        { "MSI MAG X870 TOMAHAWK WIFI (MS-7E51)",          4,  0, false },
        { "MSI MAG B850M MORTAR WIFI (MS-7E61)",           4,  0, false },
        { "MSI MPG B850I EDGE TI WIFI (MS-7E79)",          4,  0, false },
        { "MSI X870 GAMING PLUS WIFI (MS-7E47)",           4,  0, false },
        { "MSI B850 GAMING PLUS WIFI6E (MS-7E80)",         4,  0, false },
        { "MSI B850M GAMING PLUS WIFI6E (MS-7E81)",        4,  0, false },
        { "MSI MPG X870E CARBON WIFI (MS-7E49)",           4,  0, true  },
        { "MSI Z890 GAMING PLUS WIFI (MS-7E34)",           4,  0, false },
        { "MSI Z890 GAMING PLUS WIFI6E (MS-7E34)",         4,  0, false },
        { "MSI X870E GAMING PLUS WIFI (MS-7E70)",          4,  0, false },
        { "MSI MAG X870E TOMAHAWK WIFI (MS-7E59)",         4,  0, false },
        { "MSI B850M GAMING PLUS WIFI (MS-7E66)",          4,  0, false },
        { "MSI PRO X870E-P WIFI (MS-7E70)",                4,  0, false },
        { "MSI MPG X870I EDGE TI EVO WIFI (MS-7E50)",      4,  0, false },
        { "MSI PRO X870-P WIFI (MS-7E47)",                 4,  0, false },
        { "MSI MPG X870E EDGE TI WIFI (MS-7E59)",          5, 10, false },
        { "MSI MAG B850 TOMAHAWK MAX WIFI (MS-7E62)",      4,  0, false },
        { "MSI PRO B850M-P WIFI (MS-7E71)",                4,  0, false },
        { "MSI MAG Z890 TOMAHAWK WIFI (MS-7E32)",          4,  0, false },
        { "MSI MPG B850 EDGE TI WIFI (MS-7E62)",           5, 10, false },
        { "MSI PRO B850M-VC WIFI6E (MS-7E71)",             4,  0, false },
        { "MSI MAG B850 TOMAHAWK WIFI (MS-7E53)",          4,  0, false },
        { "MSI MEG Z890 UNIFY-X (MS-7E20)",                4,  0, false },
        { "MSI PRO X870E-S EVO WIFI (MS-7E86)",            4,  0, false },
        { "MSI MAG X870E GAMING MAX WIFI (MS-7E86)",       4,  0, false },
        { "MSI PRO Z890-P WIFI (MS-7E34)",                 4,  0, false },
        { "MSI B850 GAMING PLUS WIFI PZ (MS-7E75)",        4,  0, false },
        { "MSI MAG X870E TOMAHAWK MAX WIFI PZ (MS-7E84)",  4,  0, false },
        { "MSI PRO B850M-A WIFI PZ (MS-7E78)",             4,  0, false },
        { "MSI B850MPOWER (MS-7E83)",                      4,  0, false },
        { "MSI B840M GAMING WIFI6E (MS-7E76)",             4,  0, false },
        { "MSI PRO B850M-A WIFI (MS-7E66)",                4,  0, false },
        { "MSI PRO B850-S WIFI6E (MS-7E80)",               4,  0, false },
        { "MSI B850M GAMING WIFI (MS-7E82)",               4,  0, false },
        { "MSI PRO B850-S EVO WIFI (MS-7E97)",             4,  0, false },
        { "MSI MEG X870E GODLIKE (MS-7E48)",               5, 37, false },
        { "MSI MEG X870E GODLIKE MAX (MS-7E48)",           5, 37, false },
        { "MSI B850M GAMING WIFI6E (MS-7E87)",             4,  0, false },
        { "MSI PRO B840-P WIFI (MS-7E57)",                 4,  0, false },
        { "MSI MEG X870E ACE MAX (MS-7E85)",               4,  0, false },
        { "MSI B850 GAMING PRO WIFI6E (MS-7E89)",          4,  0, false },
        { "MSI PRO B860-P WIFI (MS-7E41)",                 4,  0, false },
        { "MSI MAG X870E TOMAHAWK MAX WIFI (MS-7E59)",     4,  0, false },
    };

    for(const auto& b : boards)
    {
        hid_device_ dev;
        MSIMotherboard761Controller ctrl(&dev, "/dev/mock", b.name);
        ctrl.SetClockForTesting(&FakeClock);

        const std::vector<MSI_ZONE>* zones = ctrl.GetSupportedZones();
        CHECK(zones != nullptr && !zones->empty() && (*zones)[0] == MSI_ZONE_JAF);
        CHECK(ctrl.GetBoardZones().empty() == !b.has_board_zones);

        /* Setup report keeps JAF row active */
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][3 * 16 + 1] == 0x09);
        CHECK(dev.sent_reports[0][3 * 16 + 2] == 0xFF);

        /* First Update sends JAF + JARGB1..3 (+ JPIPE1 when present) */
        dev.sent_reports.clear();
        CHECK(ctrl.Update(false));
        CHECK(dev.sent_reports.size() == b.expected_update_reports);
        CHECK(dev.sent_reports[0][2] == 0x08 && dev.sent_reports[0][3] == 0x00);
        CHECK(dev.sent_reports[1][2] == 0x04 && dev.sent_reports[1][3] == 0x00);
        CHECK(dev.sent_reports[2][2] == 0x04 && dev.sent_reports[2][3] == 0x01);
        CHECK(dev.sent_reports[3][2] == 0x04 && dev.sent_reports[3][3] == 0x02);
        if(b.expected_pipe1_leds > 0)
        {
            CHECK(dev.sent_reports[4][2] == 0x06 && dev.sent_reports[4][6] == b.expected_pipe1_leds);
        }

        /* Unsized headers still receive keepalive when clock advances */
        ctrl.SetZoneLEDCount(MSI_ZONE_JAF, 0);
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_1, 0);
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_2, 0);
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_3, 0);
        ctrl.Update(false);

        AdvanceClockMs(1100);
        dev.sent_reports.clear();
        CHECK(ctrl.Update(false));
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][0] == 0x51);
        CHECK(dev.sent_reports[0][2] == 0x08);
    }
}

/*---------------------------------------------------------*\
| Row bytes read from an MS-7E56 board, without its JARGB3  |
\*---------------------------------------------------------*/
static std::vector<unsigned char> MakeMs7E42Readback()
{
    std::vector<unsigned char> buf(290, 0x00);
    buf[0] = 0x50;
    for(int r : { 0, 1, 9, 17 })
    {
        buf[r * 16 + 1]  = 0x02;
        buf[r * 16 + 15] = 0xB5;
        buf[r * 16 + 16] = (r < 2) ? 0x1E : 0x00;
    }
    return buf;
}

static void CheckMs7E42Refused(const std::vector<unsigned char>& readback, const std::string& reason, bool fail_read = false)
{
    hid_device_ dev;
    dev.setup_readback  = readback;
    dev.fail_setup_read = fail_read;
    captured_logs.clear();

    bool refused = false;
    try
    {
        MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B860M-VC WIFI6E III (MS-7E42)");
    }
    catch(const std::runtime_error& e)
    {
        refused = (strcmp(e.what(), BOARD_UNSUPPORTED_ERROR) == 0);
    }

    CHECK(refused);
    CHECK(dev.closed);
    CHECK(dev.sent_reports.empty());
    CHECK(HasWarningContaining("does not match, nothing is sent: " + reason));
    CHECK(CountWarningsContaining("[MSI761] setup report row ") == (fail_read ? 0 : (readback.size() + 14) / 16));
}

static void TestMs7E42RefusesUnknownLayout()
{
    const std::vector<unsigned char> good = MakeMs7E42Readback();

    CheckMs7E42Refused(good, "length", true);

    std::vector<unsigned char> bad(good.begin(), good.begin() + 185);
    CheckMs7E42Refused(bad, "length");

    bad = good;
    bad.push_back(0x00);
    CheckMs7E42Refused(bad, "length");

    bad = good;
    bad[0] = 0x52;
    CheckMs7E42Refused(bad, "report id");

    bad = good;
    bad[289] = 0x01;
    CheckMs7E42Refused(bad, "last byte");

    bad = good;
    bad[5 * 16 + 1] = 0x0A;
    CheckMs7E42Refused(bad, "row 5");

    bad = good;
    bad[1 * 16 + 14] = 0x04;
    CheckMs7E42Refused(bad, "row 1");

    bad = good;
    bad[0 * 16 + 16] = 241;
    CheckMs7E42Refused(bad, "row 0");

    bad = good;
    bad[17 * 16 + 1] = 0x0A;
    CheckMs7E42Refused(bad, "row 17");

    for(int r : { 0, 1, 17 })
    {
        bad = good;
        std::fill(bad.begin() + r * 16 + 1, bad.begin() + r * 16 + 17, 0x00);
        CheckMs7E42Refused(bad, "row " + std::to_string(r));
    }

    /* An all-zero report, and one shifted by a byte */
    bad.assign(290, 0x00);
    bad[0] = 0x50;
    CheckMs7E42Refused(bad, "row 0");

    bad = good;
    bad.insert(bad.begin() + 1, 0x00);
    bad.pop_back();
    CheckMs7E42Refused(bad, "row 1");
}

/*---------------------------------------------------------*\
| A daemon restart reads back what this driver last sent    |
\*---------------------------------------------------------*/
static void TestMs7E42AcceptsItsOwnSetup()
{
    hid_device_ dev;
    dev.setup_readback = MakeMs7E42Readback();
    {
        MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B860M-VC WIFI6E III (MS-7E42)");
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_1, 0);
        ctrl.SetZoneLEDCount(MSI_ZONE_JARGB_2, 240);
        CHECK(ctrl.Update(false));
    }

    for(const std::vector<unsigned char>& report : std::vector<std::vector<unsigned char>>(dev.sent_reports))
    {
        if(report[0] != 0x50)
        {
            continue;
        }

        CHECK(report[289] == 0x00);

        hid_device_ next;
        next.setup_readback = report;
        MSIMotherboard761Controller ctrl(&next, "/dev/mock", "MSI PRO B860M-VC WIFI6E III (MS-7E42)");
        CHECK(next.sent_reports.size() == 1);
    }
}

static void TestMs7E42TwoHeaders()
{
    const char* board_name = "MSI PRO B860M-VC WIFI6E III (MS-7E42)";
    hid_device_ dev;
    dev.setup_readback = MakeMs7E42Readback();
    captured_logs.clear();

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", board_name);
    ctrl.SetClockForTesting(&FakeClock);

    CHECK(HasWarningContaining(std::string("[MSI761] init: board=") + board_name + " zones(2)=[JARGB1,JARGB2]"));

    /* The checked report is the one the setup is built from */
    CHECK(dev.setup_reads == 1);

    CHECK(dev.sent_reports.size() == 1);
    const std::vector<unsigned char> setup = dev.sent_reports[0];
    CHECK(setup.size() == 290);
    CHECK(setup[0 * 16 + 1] == 0x09);
    CHECK(setup[1 * 16 + 1] == 0x09);
    CHECK(setup[9 * 16 + 1] == 0x02);
    CHECK(setup[289] == 0x00);
    for(int col = 1; col <= 16; col++)
    {
        CHECK(setup[2 * 16 + col] == 0x00);
        CHECK(setup[3 * 16 + col] == 0x00);
    }

    /* Writes to the missing headers are ignored */
    dev.sent_reports.clear();
    ctrl.SetLedColor(MSI_ZONE_JARGB_3, 0, 0x44, 0x55, 0x66);
    ctrl.SetLedColor(MSI_ZONE_JAF, 0, 0x44, 0x55, 0x66);
    ctrl.SetLedColor(MSI_ZONE_JARGB_1, 0, 0x11, 0x22, 0x33);
    ctrl.SetLedColor(MSI_ZONE_JARGB_2, 5, 0xAA, 0xBB, 0xCC);
    CHECK(ctrl.Update(false));
    CHECK(dev.sent_reports.size() == 2);
    for(std::size_t i = 0; i < dev.sent_reports.size(); i++)
    {
        CHECK(dev.sent_reports[i][0] == 0x51);
        CHECK(dev.sent_reports[i][2] == 0x04);
        CHECK(dev.sent_reports[i][3] == (unsigned char)i);
    }
    CHECK(dev.sent_reports.size() == 2 && dev.sent_reports[0][7] == 0x11);
    CHECK(dev.sent_reports.size() == 2 && dev.sent_reports[1][7 + 5 * 3] == 0xAA);
}

int main()
{
    TestMs7E42TwoHeaders();
    TestMs7E42RefusesUnknownLayout();
    TestMs7E42AcceptsItsOwnSetup();
    TestMs7E56NoJaf("MSI PRO B850-P WIFI (MS-7E56)");
    TestMs7E56NoJaf("MSI B850 GAMING PLUS WIFI (MS-7E56)");
    TestMs7E56NoJaf("MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
    TestBoundedTimingLogsAndUnsupportedHeaderOmission();
    TestAllNonMs7E56BoardsMatchOriginHeadlessGolden();
    TestAllNonMs7E56BoardsKeepJafAndUnsizedKeepalive();

    if(failures == 0)
    {
        printf("PASS: all MSIMotherboard761 tests passed\n");
        return 0;
    }

    printf("FAIL: %d failure(s)\n", failures);
    return 1;
}
