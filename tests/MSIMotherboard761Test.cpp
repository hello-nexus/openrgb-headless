/*---------------------------------------------------------*\
| MSIMotherboard761Test.cpp                                 |
|                                                           |
|   Byte-level HID feature report tests for                 |
|   MSIMotherboard761Controller across MS-7E56 (no JAF)     |
|   and every non-MS-7E56 MSI 761 board row.                |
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

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

    /* Constructor must not clobber the board's live effect */
    CHECK(dev.sent_reports.empty());
    CHECK(!ctrl.IsDirectModeActive());
    CHECK(ctrl.GetMode() == MSI_761_MODE_WAVE);

    /* Switching to Direct sends 0x50 with JARGB 1-3 in 0x09, JAF untouched, row 9 preserved */
    ctrl.SetDirectMode(true);
    CHECK(ctrl.IsDirectModeActive());
    CHECK(ctrl.GetMode() == MSI_761_MODE_DIRECT);
    CHECK(dev.sent_reports.size() == 1);
    const auto& setup = dev.sent_reports[0];
    CHECK(setup.size() == 290);
    CHECK(setup[0] == 0x50);
    CHECK(setup[289] == 0x00);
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
    ctrl.SetDirectMode(true);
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

static void TestHardwareModeRowEncoding()
{
    hid_device_ dev;
    dev.setup_readback = MakeMs7E56Readback();

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
    CHECK(dev.sent_reports.empty());

    /* Off (0x00) */
    ctrl.SetBoardMode(MSI_761_MODE_OFF, 1, 5, false, false, {});
    CHECK(ctrl.CommitSetup(false));
    CHECK(dev.sent_reports.size() == 1);
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r.size() == 290);
        CHECK(r[0] == 0x50);
        CHECK(r[289] == 0x00);
        for(int row = 0; row < 3; row++)
        {
            CHECK(r[row * 16 + 1] == 0x00);
            CHECK(r[row * 16 + 14] == 0x00);
            CHECK(r[row * 16 + 15] == 0x35);
            CHECK((r[row * 16 + 15] & 0x80) == 0);
            CHECK(r[row * 16 + 16] == 0x3C);
        }
        /* Unexposed JAF row stays zeroed, row 9 stays untouched */
        CHECK(r[3 * 16 + 1] == 0x00);
        CHECK(r[3 * 16 + 16] == 0x00);
        CHECK(r[9 * 16 + 1] == 0x01);
        CHECK(r[9 * 16 + 2] == 0xFF);
    }

    /* Wave (0x01): rainbow preset, speed 0..2, brightness 1..5 */
    ctrl.SetBoardMode(MSI_761_MODE_WAVE, 0, 5, true, false, {});
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x01);
        CHECK(r[0 * 16 + 2] == 0xFF && r[0 * 16 + 3] == 0x00 && r[0 * 16 + 4] == 0x00);
        CHECK(r[0 * 16 + 5] == 0x00 && r[0 * 16 + 6] == 0xFF && r[0 * 16 + 7] == 0x00);
        CHECK(r[0 * 16 + 8] == 0x00 && r[0 * 16 + 9] == 0x00 && r[0 * 16 + 10] == 0xFF);
        CHECK(r[0 * 16 + 11] == 0xFF && r[0 * 16 + 12] == 0xFF && r[0 * 16 + 13] == 0xFF);
        CHECK(r[0 * 16 + 14] == 0x03);
        CHECK(r[0 * 16 + 15] == 0x14);
        CHECK(r[0 * 16 + 16] == 0x3C);
    }

    /* Steady (0x02): 1 color, brightness 1..5, b5=1, b7=0 */
    ctrl.SetBoardMode(MSI_761_MODE_STEADY, 0, 3, false, false, { { 0x12, 0x34, 0x56 } });
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x02);
        CHECK(r[0 * 16 + 2] == 0x12 && r[0 * 16 + 3] == 0x34 && r[0 * 16 + 4] == 0x56);
        CHECK(r[0 * 16 + 5] == 0x00 && r[0 * 16 + 6] == 0x00 && r[0 * 16 + 7] == 0x00);
        CHECK(r[0 * 16 + 14] == 0x00);
        CHECK(r[0 * 16 + 15] == 0x2D);
    }

    /* Flame (0x03): 2 colors, cc=1, speed 2, brightness 4 */
    ctrl.SetBoardMode(MSI_761_MODE_FLAME, 2, 4, false, false, { { 0xFF, 0x00, 0x00 }, { 0xFF, 0x64, 0x00 } });
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x03);
        CHECK(r[0 * 16 + 2] == 0xFF && r[0 * 16 + 3] == 0x00 && r[0 * 16 + 4] == 0x00);
        CHECK(r[0 * 16 + 5] == 0xFF && r[0 * 16 + 6] == 0x64 && r[0 * 16 + 7] == 0x00);
        CHECK(r[0 * 16 + 14] == 0x01);
        CHECK(r[0 * 16 + 15] == 0x32);
    }

    /* Lightning (0x06): 1 color, cc=0, speed 0, brightness 1 */
    ctrl.SetBoardMode(MSI_761_MODE_LIGHTNING, 0, 1, false, false, { { 0x00, 0x00, 0xFF } });
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x06);
        CHECK(r[0 * 16 + 2] == 0x00 && r[0 * 16 + 3] == 0x00 && r[0 * 16 + 4] == 0xFF);
        CHECK(r[0 * 16 + 14] == 0x00);
        CHECK(r[0 * 16 + 15] == 0x24);
    }

    /* Meteor (0x08): rainbow + direction=0, then custom + direction=1 */
    ctrl.SetBoardMode(MSI_761_MODE_METEOR, 2, 5, true, false, { { 0x11, 0x22, 0x33 } });
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x08);
        CHECK(r[0 * 16 + 2] == 0xFF && r[0 * 16 + 3] == 0x00 && r[0 * 16 + 4] == 0x00);
        CHECK(r[0 * 16 + 5] == 0x00 && r[0 * 16 + 6] == 0xFF && r[0 * 16 + 7] == 0x00);
        CHECK(r[0 * 16 + 8] == 0x00 && r[0 * 16 + 9] == 0x00 && r[0 * 16 + 10] == 0xFF);
        CHECK(r[0 * 16 + 11] == 0xFF && r[0 * 16 + 12] == 0xFF && r[0 * 16 + 13] == 0xFF);
        CHECK(r[0 * 16 + 14] == 0x03);
        CHECK(r[0 * 16 + 15] == 0x16);
    }

    ctrl.SetBoardMode(MSI_761_MODE_METEOR, 2, 5, false, true, { { 0xAA, 0xBB, 0xCC } });
    CHECK(ctrl.CommitSetup(false));
    {
        const auto& r = dev.sent_reports.back();
        CHECK(r[289] == 0x00);
        CHECK(r[0 * 16 + 1] == 0x08);
        CHECK(r[0 * 16 + 2] == 0xAA && r[0 * 16 + 3] == 0xBB && r[0 * 16 + 4] == 0xCC);
        CHECK(r[0 * 16 + 14] == 0x03);
        CHECK(r[0 * 16 + 15] == 0x76);
    }

    /* Out-of-range speed/brightness clamp to 0..2 and 1..5 */
    ctrl.SetBoardMode(MSI_761_MODE_WAVE, 9, 0, true, false, {});
    CHECK(ctrl.CommitSetup(false));
    CHECK(dev.sent_reports.back()[0 * 16 + 15] == 0x06);

    ctrl.SetBoardMode(MSI_761_MODE_WAVE, 1, 9, true, false, {});
    CHECK(ctrl.CommitSetup(false));
    CHECK(dev.sent_reports.back()[0 * 16 + 15] == 0x15);

    /* Update(true) outside Direct never writes flash */
    ctrl.SetBoardMode(MSI_761_MODE_STEADY, 1, 5, false, false, { { 0x00, 0xFF, 0x00 } });
    CHECK(ctrl.Update(true));
    CHECK(dev.sent_reports.back()[289] == 0x00);
    CHECK(dev.sent_reports.back()[0 * 16 + 15] == 0x35);

    /* Byte 289 = 0x01 only on CommitSetup(true), immediately reset to 0x00 */
    CHECK(ctrl.CommitSetup(true));
    CHECK(dev.sent_reports.back()[289] == 0x01);

    ctrl.SetBoardMode(MSI_761_MODE_STEADY, 1, 5, false, false, { { 0xFF, 0xFF, 0xFF } });
    CHECK(ctrl.CommitSetup(false));
    CHECK(dev.sent_reports.back()[289] == 0x00);
    CHECK(dev.sent_reports.back()[0 * 16 + 15] == 0x35);
}

static void TestNonClobberingInitAndDestructorRestore()
{
    /* Unmodified controller never writes 0x50 on init or destroy */
    {
        hid_device_ dev;
        dev.setup_readback = MakeMs7E56Readback();
        {
            MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
            CHECK(dev.sent_reports.empty());
            CHECK(!ctrl.IsDirectModeActive());
            CHECK(ctrl.GetMode() == MSI_761_MODE_WAVE);
        }
        CHECK(dev.sent_reports.empty());
        CHECK(dev.closed);
    }

    /* Direct mode modifies rows; destructor restores pre-init rows with byte 289 = 0x00 */
    {
        hid_device_ dev;
        dev.setup_readback = MakeMs7E56Readback();
        {
            MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
            ctrl.SetDirectMode(true);
            CHECK(dev.sent_reports.size() == 1);
            CHECK(dev.sent_reports[0][0 * 16 + 1] == 0x09);
            dev.sent_reports.clear();
        }
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][0] == 0x50);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == 0x01);
        CHECK(dev.sent_reports[0][289] == 0x00);
    }

    /* Saved hardware mode updates restore baseline so exit does not roll back flash save */
    {
        hid_device_ dev;
        dev.setup_readback = MakeMs7E56Readback();
        {
            MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
            ctrl.SetBoardMode(MSI_761_MODE_FLAME, 2, 4, false, false, { { 0xFF, 0x00, 0x00 }, { 0xFF, 0x64, 0x00 } });
            CHECK(ctrl.CommitSetup(true));
            CHECK(dev.sent_reports.size() == 1);
            CHECK(dev.sent_reports[0][289] == 0x01);
            dev.sent_reports.clear();
        }
        CHECK(dev.sent_reports.empty());
    }

    /* Saved hardware mode followed by Direct restores the saved hardware mode on exit */
    {
        hid_device_ dev;
        dev.setup_readback = MakeMs7E56Readback();
        {
            MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
            ctrl.SetBoardMode(MSI_761_MODE_FLAME, 2, 4, false, false, { { 0xFF, 0x00, 0x00 }, { 0xFF, 0x64, 0x00 } });
            CHECK(ctrl.CommitSetup(true));
            ctrl.SetDirectMode(true);
            dev.sent_reports.clear();
        }
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][0 * 16 + 1] == MSI_761_MODE_FLAME);
        CHECK(dev.sent_reports[0][289] == 0x00);
    }
}

static void TestGetModeDecodesLiveRowsAndSelectAll()
{
    /* MSI Center MB mode: rows 0..16 have b7=1, Row 17 holds active Flame mode */
    hid_device_ dev;
    dev.setup_readback.assign(290, 0x00);
    dev.setup_readback[0] = 0x50;
    for(int r = 0; r < 3; r++)
    {
        dev.setup_readback[r * 16 + 1]  = 0x01;
        dev.setup_readback[r * 16 + 15] = 0x95; /* b7=1 -> follow Row 17 */
        dev.setup_readback[r * 16 + 16] = 0x1E;
    }
    dev.setup_readback[17 * 16 + 1]  = MSI_761_MODE_FLAME;
    dev.setup_readback[17 * 16 + 2]  = 0xFE;
    dev.setup_readback[17 * 16 + 3]  = 0xFF;
    dev.setup_readback[17 * 16 + 4]  = 0x0B;
    dev.setup_readback[17 * 16 + 5]  = 0x44;
    dev.setup_readback[17 * 16 + 6]  = 0x59;
    dev.setup_readback[17 * 16 + 7]  = 0xFF;
    dev.setup_readback[17 * 16 + 14] = 0x01;
    dev.setup_readback[17 * 16 + 15] = 0xB2;
    dev.setup_readback[17 * 16 + 16] = 0xFF;

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
    CHECK(ctrl.GetMode() == MSI_761_MODE_FLAME);

    MSI_761_MODE          mode       = MSI_761_MODE_OFF;
    unsigned char         speed      = 0;
    unsigned char         brightness = 0;
    bool                  rainbow    = true;
    bool                  direction  = true;
    std::vector<RGBColor> colors;

    ctrl.GetMode(MSI_ZONE_JARGB_1, mode, speed, brightness, rainbow, direction, colors);
    CHECK(mode == MSI_761_MODE_FLAME);
    CHECK(speed == 2);
    CHECK(brightness == 4);
    CHECK(!rainbow);
    CHECK(!direction);
    CHECK(colors.size() == 2);
    CHECK(colors[0] == ToRGBColor(0xFE, 0xFF, 0x0B));
    CHECK(colors[1] == ToRGBColor(0x44, 0x59, 0xFF));

    /* Writing Meteor with b7=0 decodes directly from row 0 */
    ctrl.SetBoardMode(MSI_761_MODE_METEOR, 1, 3, false, true, { { 0x10, 0x20, 0x30 } });
    CHECK(ctrl.GetMode() == MSI_761_MODE_METEOR);
    ctrl.GetMode(MSI_ZONE_JARGB_1, mode, speed, brightness, rainbow, direction, colors);
    CHECK(mode == MSI_761_MODE_METEOR);
    CHECK(speed == 1);
    CHECK(brightness == 3);
    CHECK(!rainbow);
    CHECK(direction);
    CHECK(colors.size() == 4);
    CHECK(colors[0] == ToRGBColor(0x10, 0x20, 0x30));
}

static void TestJpipeDirectRow17AndFlashSaveRestoresUnexposedRows()
{
    /* GODLIKE MAX: JAF + JARGB1-3 + JPIPE1-3 exposed; JPIPE4 and Row 17 must be handled properly */
    hid_device_ dev;
    dev.setup_readback.assign(290, 0x00);
    dev.setup_readback[0] = 0x50;
    for(int r = 0; r < 18; r++)
    {
        dev.setup_readback[r * 16 + 1]  = MSI_761_MODE_WAVE;
        dev.setup_readback[r * 16 + 2]  = 0xFF;
        dev.setup_readback[r * 16 + 14] = 0x03;
        dev.setup_readback[r * 16 + 15] = 0x95;
        dev.setup_readback[r * 16 + 16] = 0x1E;
    }
    /* Distinct marker on unexposed JPIPE4 (row 7) and JRGB1 (row 9) */
    dev.setup_readback[7 * 16 + 1] = MSI_761_MODE_STEADY;
    dev.setup_readback[7 * 16 + 2] = 0x12;
    dev.setup_readback[7 * 16 + 3] = 0x34;
    dev.setup_readback[7 * 16 + 4] = 0x56;
    dev.setup_readback[9 * 16 + 1] = MSI_761_MODE_LIGHTNING;
    dev.setup_readback[9 * 16 + 4] = 0xEE;

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI MEG X870E GODLIKE MAX (MS-7E48)");
    CHECK(dev.sent_reports.empty());

    /* Direct mode: rows 0..3 get 0x09/0x15, JPIPE1..3 (rows 4..6) get 0x09/0x95,
       unexposed rows 7..16 get zeroed (col 1..15), and Row 17 gets Direct 0x09/0x95. */
    ctrl.SetDirectMode(true);
    CHECK(dev.sent_reports.size() == 1);
    {
        const auto& r = dev.sent_reports[0];
        CHECK(r.size() == 290);
        CHECK(r[0] == 0x50);
        CHECK(r[289] == 0x00);
        for(int row = 0; row <= 3; row++)
        {
            CHECK(r[row * 16 + 1] == MSI_761_MODE_DIRECT);
            CHECK(r[row * 16 + 14] == 0x03);
            CHECK(r[row * 16 + 15] == 0x15);
        }
        for(int row = 4; row <= 6; row++)
        {
            CHECK(r[row * 16 + 1] == MSI_761_MODE_DIRECT);
            CHECK(r[row * 16 + 14] == 0x03);
            CHECK(r[row * 16 + 15] == 0x95);
        }
        for(int col = 1; col <= 15; col++)
        {
            CHECK(r[7 * 16 + col] == 0x00);
            CHECK(r[9 * 16 + col] == 0x00);
        }
        CHECK(r[17 * 16 + 1] == MSI_761_MODE_DIRECT);
        CHECK(r[17 * 16 + 14] == 0x03);
        CHECK(r[17 * 16 + 15] == 0x95);
        CHECK(r[17 * 16 + 16] == 0x1E);
    }

    /* Switching to Flame and saving to flash restores unexposed rows and Row 17 from pre_init_setup_ */
    dev.sent_reports.clear();
    ctrl.SetDirectMode(false);
    ctrl.SetBoardMode(MSI_761_MODE_FLAME, 2, 4, false, false, { { 0xFF, 0x00, 0x00 }, { 0xFF, 0x64, 0x00 } });
    CHECK(ctrl.CommitSetup(true));
    CHECK(dev.sent_reports.size() == 1);
    {
        const auto& r = dev.sent_reports[0];
        CHECK(r[289] == 0x01);
        for(int row = 0; row <= 6; row++)
        {
            CHECK(r[row * 16 + 1] == MSI_761_MODE_FLAME);
            CHECK(r[row * 16 + 15] == 0x32);
        }
        /* Unexposed JPIPE4 (row 7), JRGB1 (row 9), and Row 17 match pre_init_setup_ */
        CHECK(r[7 * 16 + 1] == MSI_761_MODE_STEADY);
        CHECK(r[7 * 16 + 2] == 0x12 && r[7 * 16 + 3] == 0x34 && r[7 * 16 + 4] == 0x56);
        CHECK(r[9 * 16 + 1] == MSI_761_MODE_LIGHTNING);
        CHECK(r[9 * 16 + 4] == 0xEE);
        CHECK(r[17 * 16 + 1] == MSI_761_MODE_WAVE);
        CHECK(r[17 * 16 + 15] == 0x95);
    }
}

static void TestCarbonBoardZoneAfterHardwareMode()
{
    hid_device_ dev;
    dev.setup_readback = MakeMs7E56Readback();

    MSIMotherboard761Controller ctrl(&dev, "/dev/mock", "MSI MPG X870E CARBON WIFI (MS-7E49)");
    ctrl.SetClockForTesting(&FakeClock);

    ctrl.SetDirectMode(true);
    ctrl.SetLedColor(MSI_ZONE_J_PIPE_1, 0, 0xFF, 0x00, 0x00);
    AdvanceClockMs(1100);
    dev.sent_reports.clear();
    CHECK(ctrl.Update(false));
    bool saw_steady_red = false;
    for(const auto& r : dev.sent_reports)
    {
        if((r.size() == 290) && (r[0] == 0x50) && (r[4 * 16 + 1] == 0x02) && (r[4 * 16 + 2] == 0xFF))
        {
            saw_steady_red = true;
        }
    }
    CHECK(saw_steady_red);

    /* Hardware mode overwrites board zones and resets cached board color state */
    ctrl.SetDirectMode(false);
    ctrl.SetBoardMode(MSI_761_MODE_WAVE, 1, 5, true, false, {});
    CHECK(ctrl.CommitSetup(false));

    /* Returning to Direct and sending the same red color must rewrite JPIPE1 to Steady red */
    ctrl.SetDirectMode(true);
    ctrl.SetLedColor(MSI_ZONE_J_PIPE_1, 0, 0xFF, 0x00, 0x00);
    AdvanceClockMs(1100);
    dev.sent_reports.clear();
    CHECK(ctrl.Update(false));
    saw_steady_red = false;
    for(const auto& r : dev.sent_reports)
    {
        if((r.size() == 290) && (r[0] == 0x50) && (r[4 * 16 + 1] == 0x02) && (r[4 * 16 + 2] == 0xFF))
        {
            saw_steady_red = true;
        }
    }
    CHECK(saw_steady_red);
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

    /* Direct path golden for all 43 non-MS-7E56 boards, adjusted from
       origin/headless for the dropped init write and the added SetDirectMode(true)
       write before the first Update. All 4 JPIPE boards match origin/headless
       byte-for-byte. On the 39 non-JPIPE boards (empty mock readback), the only
       differing bytes are in 0x50 unexposed rows 4..16 col 16 (0x00 from readback
       instead of 0x1E) and Row 17 cols 1..16 (0x00 from readback instead of
       initial_setup_array Direct), because readback is now preserved verbatim. */
    static const GoldenRow rows[] =
    {
        { "MSI MAG X870 TOMAHAWK WIFI (MS-7E51)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG B850M MORTAR WIFI (MS-7E61)",           23, 15847, 0xd53f874643859571ULL },
        { "MSI MPG B850I EDGE TI WIFI (MS-7E79)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI X870 GAMING PLUS WIFI (MS-7E47)",           23, 15847, 0xd53f874643859571ULL },
        { "MSI B850 GAMING PLUS WIFI6E (MS-7E80)",         23, 15847, 0xd53f874643859571ULL },
        { "MSI B850M GAMING PLUS WIFI6E (MS-7E81)",        23, 15847, 0xd53f874643859571ULL },
        { "MSI MPG X870E CARBON WIFI (MS-7E49)",           24, 16137, 0x67bbe6dd12d59e10ULL },
        { "MSI Z890 GAMING PLUS WIFI (MS-7E34)",           23, 15847, 0xd53f874643859571ULL },
        { "MSI Z890 GAMING PLUS WIFI6E (MS-7E34)",         23, 15847, 0xd53f874643859571ULL },
        { "MSI X870E GAMING PLUS WIFI (MS-7E70)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG X870E TOMAHAWK WIFI (MS-7E59)",         23, 15847, 0xd53f874643859571ULL },
        { "MSI B850M GAMING PLUS WIFI (MS-7E66)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO X870E-P WIFI (MS-7E70)",                23, 15847, 0xd53f874643859571ULL },
        { "MSI MPG X870I EDGE TI EVO WIFI (MS-7E50)",      23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO X870-P WIFI (MS-7E47)",                 23, 15847, 0xd53f874643859571ULL },
        { "MSI MPG X870E EDGE TI WIFI (MS-7E59)",          27, 18755, 0xf93c6475b31474c5ULL },
        { "MSI MAG B850 TOMAHAWK MAX WIFI (MS-7E62)",      23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B850M-P WIFI (MS-7E71)",                23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG Z890 TOMAHAWK WIFI (MS-7E32)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI MPG B850 EDGE TI WIFI (MS-7E62)",           27, 18755, 0xf93c6475b31474c5ULL },
        { "MSI PRO B850M-VC WIFI6E (MS-7E71)",             23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG B850 TOMAHAWK WIFI (MS-7E53)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI MEG Z890 UNIFY-X (MS-7E20)",                23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO X870E-S EVO WIFI (MS-7E86)",            23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG X870E GAMING MAX WIFI (MS-7E86)",       23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO Z890-P WIFI (MS-7E34)",                 23, 15847, 0xd53f874643859571ULL },
        { "MSI B850 GAMING PLUS WIFI PZ (MS-7E75)",        23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG X870E TOMAHAWK MAX WIFI PZ (MS-7E84)",  23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B850M-A WIFI PZ (MS-7E78)",             23, 15847, 0xd53f874643859571ULL },
        { "MSI B850MPOWER (MS-7E83)",                      23, 15847, 0xd53f874643859571ULL },
        { "MSI B840M GAMING WIFI6E (MS-7E76)",             23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B850M-A WIFI (MS-7E66)",                23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B850-S WIFI6E (MS-7E80)",               23, 15847, 0xd53f874643859571ULL },
        { "MSI B850M GAMING WIFI (MS-7E82)",               23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B850-S EVO WIFI (MS-7E97)",             23, 15847, 0xd53f874643859571ULL },
        { "MSI MEG X870E GODLIKE (MS-7E48)",               27, 18755, 0x2482e3421f6b98e0ULL },
        { "MSI MEG X870E GODLIKE MAX (MS-7E48)",           27, 18755, 0x2410c9785f6a2fa0ULL },
        { "MSI B850M GAMING WIFI6E (MS-7E87)",             23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B840-P WIFI (MS-7E57)",                 23, 15847, 0xd53f874643859571ULL },
        { "MSI MEG X870E ACE MAX (MS-7E85)",               23, 15847, 0xd53f874643859571ULL },
        { "MSI B850 GAMING PRO WIFI6E (MS-7E89)",          23, 15847, 0xd53f874643859571ULL },
        { "MSI PRO B860-P WIFI (MS-7E41)",                 23, 15847, 0xd53f874643859571ULL },
        { "MSI MAG X870E TOMAHAWK MAX WIFI (MS-7E59)",     23, 15847, 0xd53f874643859571ULL },
    };

    for(const auto& row : rows)
    {
        fake_now = std::chrono::steady_clock::time_point(std::chrono::seconds(100));
        hid_device_ dev;
        dev.serial = L"7E5900000001";
        MSIMotherboard761Controller ctrl(&dev, "/dev/mock", row.name);
        ctrl.SetClockForTesting(&FakeClock);

        CHECK(dev.sent_reports.empty());
        ctrl.SetDirectMode(true);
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

        /* Constructor does not write 0x50; Direct mode enables JAF row */
        CHECK(dev.sent_reports.empty());
        ctrl.SetDirectMode(true);
        CHECK(dev.sent_reports.size() == 1);
        CHECK(dev.sent_reports[0][3 * 16 + 1] == 0x09);
        CHECK(dev.sent_reports[0][3 * 16 + 2] == 0xFF);
        CHECK(dev.sent_reports[0][289] == 0x00);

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

int main()
{
    TestMs7E56NoJaf("MSI PRO B850-P WIFI (MS-7E56)");
    TestMs7E56NoJaf("MSI B850 GAMING PLUS WIFI (MS-7E56)");
    TestMs7E56NoJaf("MSI PRO B850-VC EVO WIFI6E (MS-7E56)");
    TestBoundedTimingLogsAndUnsupportedHeaderOmission();
    TestHardwareModeRowEncoding();
    TestNonClobberingInitAndDestructorRestore();
    TestGetModeDecodesLiveRowsAndSelectAll();
    TestJpipeDirectRow17AndFlashSaveRestoresUnexposedRows();
    TestCarbonBoardZoneAfterHardwareMode();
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
