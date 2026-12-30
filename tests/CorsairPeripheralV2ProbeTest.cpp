/*---------------------------------------------------------*\
| CorsairPeripheralV2ProbeTest.cpp                          |
|                                                           |
|   Exercises the Corsair V2 lighting endpoint probe,       |
|   stale-input drain, pinned PIDs, skip_reads behavior,    |
|   and SW-mode / LightingControl init retries against a    |
|   fake hidapi layer.                                      |
|                                                           |
|   Build and run from the repository root:                 |
|     c++ -std=c++17 \                                      |
|       -I . -I RGBController -I KeyboardLayoutManager \    |
|       -I Controllers/CorsairPeripheralV2Controller \      |
|       -I dependencies/hidapi-win/include \                |
|       -I dependencies/json \                              |
|       tests/CorsairPeripheralV2ProbeTest.cpp \            |
|       Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Controller.cpp \
|       Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2HardwareController.cpp \
|       Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2SoftwareController.cpp \
|       Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Devices.cpp \
|       Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Dpi.cpp \
|       StringUtils.cpp \                                   |
|       RGBController/RGBControllerKeyNames.cpp \           |
|       KeyboardLayoutManager/KeyboardLayoutManager.cpp \   |
|       -o /tmp/corsair_v2_probe_test && \                  |
|       /tmp/corsair_v2_probe_test                          |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <hidapi.h>
#include "LogManager.h"
#include "CorsairPeripheralV2HardwareController.h"
#include "CorsairPeripheralV2SoftwareController.h"

static std::vector<std::string> g_info_logs;

LogManager* LogManager::instance = nullptr;
LogManager::LogManager() : loglevel(LL_INFO), verbosity(LL_INFO), log_console_enabled(false), print_source(false) {}
LogManager::~LogManager() {}
LogManager* LogManager::get()
{
    static LogManager mgr;
    return &mgr;
}
void LogManager::LogEntry(const char* /*filename*/, int /*line*/, unsigned int level, const char* fmt, ...)
{
    if(level != LL_INFO)
    {
        return;
    }
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    g_info_logs.emplace_back(buf);
}

typedef std::vector<uint8_t> Bytes;

struct ReadOutcome
{
    int     ret;        /* positive: bytes copied; zero: timeout; negative: read error */
    Bytes   data;
};

struct WriteRecord
{
    Bytes   data;
};

static std::deque<ReadOutcome>                     g_reads;
static std::vector<WriteRecord>                    g_writes;
static int                                         g_read_calls = 0;
static std::function<int(const uint8_t*, size_t)>  g_on_write;

static void ResetMock()
{
    g_reads.clear();
    g_writes.clear();
    g_info_logs.clear();
    g_read_calls = 0;
    g_on_write   = nullptr;
}

static bool HasInfoLog(const char* needle)
{
    for(const std::string& line : g_info_logs)
    {
        if(line.find(needle) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

static Bytes MakeReply(uint8_t status, size_t len = 64)
{
    Bytes r(len, 0);
    r[0] = 0x00;
    r[1] = 0x00;
    r[2] = status;
    return r;
}

extern "C" {

int hid_write(hid_device*, const unsigned char* data, size_t length)
{
    g_writes.push_back({ Bytes(data, data + length) });
    if(g_on_write)
    {
        return g_on_write(data, length);
    }
    return (int)length;
}

int hid_read_timeout(hid_device*, unsigned char* data, size_t length, int /*milliseconds*/)
{
    g_read_calls++;
    if(g_reads.empty())
    {
        return 0;
    }

    ReadOutcome out = g_reads.front();
    g_reads.pop_front();

    if(out.ret > 0)
    {
        size_t n = std::min(length, out.data.size());
        memcpy(data, out.data.data(), n);
        return (int)n;
    }

    return out.ret;
}

int hid_get_serial_number_string(hid_device*, wchar_t* string, size_t maxlen)
{
    if(maxlen > 0)
    {
        string[0] = L'\0';
    }
    return 0;
}

void hid_close(hid_device*)
{
}

hid_device* hid_open_path(const char*)
{
    return nullptr;
}

} /* extern "C" */

static int g_failures = 0;

#define CHECK(cond)                                                             \
    do                                                                          \
    {                                                                           \
        if(!(cond))                                                             \
        {                                                                       \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                      \
            g_failures++;                                                       \
        }                                                                       \
    } while(0)

static int CountWrites(uint8_t cmd, int opt1 = -1, int opt2 = -1)
{
    int count = 0;
    for(const WriteRecord& w : g_writes)
    {
        if(w.data.size() < 5)
        {
            continue;
        }
        if(w.data[2] == cmd
           && (opt1 < 0 || w.data[3] == (uint8_t)opt1)
           && (opt2 < 0 || w.data[4] == (uint8_t)opt2))
        {
            count++;
        }
    }
    return count;
}

static bool LastBlockWriteHasDirectHeader()
{
    for(auto it = g_writes.rbegin(); it != g_writes.rend(); ++it)
    {
        if(it->data.size() >= 10 && it->data[2] == CORSAIR_V2_CMD_BLK_W1)
        {
            return it->data[8] == (CORSAIR_V2_MODE_DIRECT & 0xFF)
                && it->data[9] == (CORSAIR_V2_MODE_DIRECT >> 8);
        }
    }
    return false;
}

static void TestProbeCleanEndpoint2()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x11)
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        else if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0)
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 1);

    RGBColor red = ToRGBColor(0xFF, 0x00, 0x00);
    std::vector<RGBColor*> colors = { &red };
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(LastBlockWriteHasDirectHeader());
    CHECK(HasInfoLog("Lighting endpoint 22 (probe reply 0, 0 retries)"));
    CHECK(HasInfoLog("SetRenderMode(SW): reply code 0 (0 retries)"));
    CHECK(HasInfoLog("LightingControl(0x5F): reply code 0 (0 retries)"));
}

static void TestProbeCleanEndpoint1Fallback()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0 && data[4] == CORSAIR_V2_LIGHT_CTRL2)
        {
            /* Real device reply: secondary endpoint unsupported */
            g_reads.push_back({ 64, MakeReply(5, 64) });
        }
        else
        {
            g_reads.push_back({ 64, MakeReply(0, 64) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB TKL",
                                         0x1B1C, CORSAIR_K70_RGB_TKL_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 1);

    RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);
    std::vector<RGBColor*> colors = { &green };
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 0);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 2);
    CHECK(!LastBlockWriteHasDirectHeader());
    CHECK(HasInfoLog("Lighting endpoint 01 (endpoint 22 probe reply 5 (Unsupported), close-retry reply 5 (Unsupported), 0 retries)"));
}

static void TestProbeStaleInputDrained()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x11)
        {
            /* Reply to initial VID query followed by stale reports with error bytes */
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
            g_reads.push_back({ 1024, MakeReply(0x0D, 1024) });
            g_reads.push_back({ 1024, MakeReply(0x05, 1024) });
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);

    RGBColor blue = ToRGBColor(0x00, 0x00, 0xFF);
    std::vector<RGBColor*> colors = { &blue };
    ctrl.SetLedsDirect(colors);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
}

static void TestProbeTimeoutThenRecover()
{
    ResetMock();
    int probe_attempts = 0;
    g_on_write = [&probe_attempts](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0)
        {
            probe_attempts++;
            if(probe_attempts <= 2)
            {
                g_reads.push_back({ 0, {} }); /* timeout */
            }
            else
            {
                g_reads.push_back({ 1024, MakeReply(0, 1024) });
            }
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(probe_attempts == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);

    RGBColor white = ToRGBColor(0xFF, 0xFF, 0xFF);
    std::vector<RGBColor*> colors = { &white };
    ctrl.SetLedsDirect(colors);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(LastBlockWriteHasDirectHeader());
    CHECK(HasInfoLog("Lighting endpoint 22 (probe reply 0, 2 retries)"));
}

static void TestProbeReadErrorThenFallback()
{
    ResetMock();
    int probe_attempts = 0;
    g_on_write = [&probe_attempts](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0 && data[4] == CORSAIR_V2_LIGHT_CTRL2)
        {
            probe_attempts++;
            if(probe_attempts == 1)
            {
                g_reads.push_back({ -1, {} }); /* HID read error */
            }
            else
            {
                g_reads.push_back({ 64, MakeReply(5, 64) }); /* real device error */
            }
        }
        else
        {
            g_reads.push_back({ 64, MakeReply(0, 64) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB TKL",
                                         0x1B1C, CORSAIR_K70_RGB_TKL_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(probe_attempts == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 1);

    RGBColor c = ToRGBColor(0x10, 0x20, 0x30);
    std::vector<RGBColor*> colors = { &c };
    ctrl.SetLedsDirect(colors);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(!LastBlockWriteHasDirectHeader());
}

static void TestProbeAllTimeoutsKeepsEndpoint2()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0)
        {
            g_reads.push_back({ 0, {} }); /* always timeout */
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == CORSAIR_V2_PROBE_RETRIES);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);

    RGBColor c = ToRGBColor(0x11, 0x22, 0x33);
    std::vector<RGBColor*> colors = { &c };
    ctrl.SetLedsDirect(colors);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(LastBlockWriteHasDirectHeader());
    CHECK(HasInfoLog("no valid probe reply after 4 attempts, keeping default"));
}

static void TestPinnedPidsSkipProbe()
{
    const uint16_t pinned_pids[] =
    {
        CORSAIR_K100_OPTICAL_V1_PID,
        CORSAIR_K100_OPTICAL_V2_PID,
        CORSAIR_K100_MXRED_PID,
        CORSAIR_K70_PRO_MINI_WIRELESS_B_PID,
        CORSAIR_K70_PRO_MINI_WIRELESS_W_PID,
        CORSAIR_K65_MINI_PID,
    };

    for(uint16_t pid : pinned_pids)
    {
        ResetMock();
        g_on_write = [](const uint8_t* data, size_t len) -> int
        {
            if(data[2] == CORSAIR_V2_CMD_GET && data[3] == 0x11)
            {
                /* Reply plus a stale packet that must be drained before SW mode init */
                g_reads.push_back({ 64, MakeReply(0, 64) });
                g_reads.push_back({ 64, MakeReply(0x05, 64) });
            }
            else
            {
                g_reads.push_back({ 64, MakeReply(0, 64) });
            }
            return (int)len;
        };

        CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Pinned Device", 0x1B1C, pid);
        CHECK(ctrl.IsDeviceSupported());
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 0);
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);
        CHECK(HasInfoLog("SetRenderMode(SW): reply code 0 (0 retries)"));

        RGBColor c = ToRGBColor(0xAA, 0xBB, 0xCC);
        std::vector<RGBColor*> colors = { &c };
        ctrl.SetLedsDirect(colors);
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
        CHECK(LastBlockWriteHasDirectHeader());
        CHECK(HasInfoLog("Lighting endpoint 22 (pinned for PID"));
    }
}

static void TestSkipReadsK57WiredUnchanged()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        if(data[2] == CORSAIR_V2_CMD_GET && data[3] == 0x11)
        {
            g_reads.push_back({ 64, MakeReply(0, 64) });
        }
        return (int)len;
    };

    {
        CorsairPeripheralV2SWController ctrl((hid_device*)1, "mock", "Corsair K57 RGB (Wired)",
                                             0x1B1C, CORSAIR_K57_RGB_WIRED_PID);
        CHECK(ctrl.IsDeviceSupported());
        /* Only the initial VID query read in the base constructor should occur */
        CHECK(g_read_calls == 1);
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0) == 0);
        CHECK(CountWrites(CORSAIR_V2_CMD_SET, CORSAIR_V2_VALUE_MODE) == 1);
        CHECK(CountWrites(CORSAIR_V2_CMD_GET, 0x5F) == 1);
    }

    /* Destructor SetRenderMode(HW) also skips reads */
    CHECK(g_read_calls == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_SET, CORSAIR_V2_VALUE_MODE) == 2);
}

static void TestInitRetriesSetRenderModeAndLightingControl()
{
    ResetMock();
    int mode_sw_attempts = 0;
    int light_ctrl_attempts = 0;
    int mode_hw_attempts = 0;

    g_on_write = [&](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_SET && data[3] == CORSAIR_V2_VALUE_MODE && data[5] == CORSAIR_V2_MODE_SW)
        {
            mode_sw_attempts++;
            if(mode_sw_attempts <= 2)
            {
                g_reads.push_back({ 0, {} }); /* timeout */
            }
            else
            {
                g_reads.push_back({ 1024, MakeReply(0, 1024) });
            }
        }
        else if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x5F)
        {
            light_ctrl_attempts++;
            if(light_ctrl_attempts == 1)
            {
                g_reads.push_back({ -1, {} }); /* read error */
            }
            else
            {
                g_reads.push_back({ 1024, MakeReply(0, 1024) });
            }
        }
        else if(cmd == CORSAIR_V2_CMD_SET && data[3] == CORSAIR_V2_VALUE_MODE && data[5] == CORSAIR_V2_MODE_HW)
        {
            mode_hw_attempts++;
            g_reads.push_back({ 0, {} }); /* timeout on destructor should not retry */
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    {
        CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                             0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
        CHECK(ctrl.IsDeviceSupported());
        CHECK(mode_sw_attempts == 3);
        CHECK(light_ctrl_attempts == 2);
        CHECK(HasInfoLog("SetRenderMode(SW): reply code 0 (2 retries)"));
        CHECK(HasInfoLog("LightingControl(0x5F): reply code 0 (1 retries)"));
    }

    CHECK(mode_hw_attempts == 1);
}

static void TestProbeShortReadAndWriteFailureRetry()
{
    ResetMock();
    int probe_attempts = 0;
    g_on_write = [&probe_attempts](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0)
        {
            probe_attempts++;
            if(probe_attempts == 1)
            {
                return -1; /* write error */
            }
            if(probe_attempts == 2)
            {
                Bytes short_reply = { 0x00, 0x00 };
                g_reads.push_back({ 2, short_reply }); /* truncated reply */
                return (int)len;
            }
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
            return (int)len;
        }
        g_reads.push_back({ 1024, MakeReply(0, 1024) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(probe_attempts == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 3);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(HasInfoLog("Lighting endpoint 22 (probe reply 0, 2 retries)"));
}

static void TestDrainCapOnChattyDevice()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x11)
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
            /* Flood more stale packets than the drain bound */
            for(int i = 0; i < 64; i++)
            {
                g_reads.push_back({ 1024, MakeReply(0, 1024) });
            }
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    /* Initial read + bounded drain + probe + stop + SW mode + lighting control */
    CHECK(g_read_calls < 50);
}

static void TestInitExhaustedRetriesLogsFailure()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_SET && data[3] == CORSAIR_V2_VALUE_MODE && data[5] == CORSAIR_V2_MODE_SW)
        {
            return -1; /* write error on every attempt */
        }
        if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x5F)
        {
            g_reads.push_back({ 0, {} }); /* timeout on every attempt */
            return (int)len;
        }
        g_reads.push_back({ 1024, MakeReply(0, 1024) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_SET, CORSAIR_V2_VALUE_MODE) == CORSAIR_V2_PROBE_RETRIES);
    CHECK(CountWrites(CORSAIR_V2_CMD_GET, 0x5F) == CORSAIR_V2_PROBE_RETRIES);
    CHECK(HasInfoLog("SetRenderMode(SW): failed (write=-1, read=-1) after 4 attempts"));
    CHECK(HasInfoLog("LightingControl(0x5F): failed (write=1025, read=0) after 4 attempts"));
}

static bool IsSoftwareControllerPid(uint16_t pid)
{
    switch(pid)
    {
        case CORSAIR_K55_RGB_PRO_PID:
        case CORSAIR_K57_RGB_WIRED_PID:
        case CORSAIR_K60_RGB_PRO_PID:
        case CORSAIR_K60_RGB_PRO_SE_PID:
        case CORSAIR_K60_RGB_PRO_LP_PID:
        case CORSAIR_HARPOON_WIRELESS_PID:
        case CORSAIR_IRONCLAW_WIRELESS_PID:
        case CORSAIR_IRONCLAW_WIRELESS_SE_PID:
        case CORSAIR_SLIPSTREAM_IRONCLAW_SE_PID:
        case CORSAIR_M55_RGB_PRO_PID:
        case CORSAIR_M65_RGB_ULTRA_WIRED_PID:
        case CORSAIR_SLIPSTREAM_WIRELESS_PID2:
        case CORSAIR_SLIPSTREAM_WIRELESS_V2_PID1:
        case CORSAIR_MM700_PID:
        case CORSAIR_MM700_3XL_PID:
            return true;
        default:
            return false;
    }
}

/* Highest LED index is the logo key */
static const size_t K65_PRO_MINI_LED_COUNT = 130;

struct GoldenDeviceSpec
{
    uint16_t    detector_pid;
    uint16_t    resolved_pid;
    bool        is_sw;
    uint16_t    list_pkt_size;
};

struct GoldenPacket
{
    char        phase;  /* 'C' construct, 'F' frame, 'D' destruct */
    Bytes       data;
};

struct GoldenSession
{
    uint16_t                    detector_pid;
    uint16_t                    resolved_pid;
    bool                        is_sw;
    std::vector<GoldenPacket>   packets;
};

static std::vector<GoldenDeviceSpec> BuildGoldenDeviceSpecs()
{
    std::vector<GoldenDeviceSpec> specs;
    for(unsigned int i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        const corsair_v2_device* dev = corsair_v2_device_list[i];
        specs.push_back({
            dev->pid,
            dev->pid,
            IsSoftwareControllerPid(dev->pid),
            dev->pkt_size
        });
    }

    /* Slipstream receivers resolving to concrete wireless devices */
    struct SlipstreamPair
    {
        uint16_t receiver_pid;
        uint16_t target_pid;
        bool     is_sw;
    };
    const SlipstreamPair slipstream_cases[] =
    {
        { CORSAIR_SLIPSTREAM_WIRELESS_PID1,     CORSAIR_K70_PRO_MINI_WIRELESS_B_PID, false },
        { CORSAIR_SLIPSTREAM_WIRELESS_V2_PID1,  CORSAIR_HARPOON_WIRELESS_PID,        true  },
        { CORSAIR_SLIPSTREAM_WIRELESS_PID2,     CORSAIR_DARK_CORE_RGB_PRO_PID,       true  },
        { CORSAIR_SLIPSTREAM_M75_PID,           CORSAIR_M75_WIRELESS_PID,            false },
        { CORSAIR_SLIPSTREAM_IRONCLAW_SE_PID,   CORSAIR_IRONCLAW_WIRELESS_SE_PID,    true  },
    };

    for(const SlipstreamPair& sp : slipstream_cases)
    {
        uint16_t target_pkt = CORSAIR_V2_WRITE_SIZE;
        for(unsigned int i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
        {
            if(corsair_v2_device_list[i]->pid == sp.target_pid)
            {
                target_pkt = corsair_v2_device_list[i]->pkt_size;
                break;
            }
        }
        specs.push_back({ sp.receiver_pid, sp.target_pid, sp.is_sw, target_pkt });
    }

    return specs;
}

/* A busy PC must not cut the checked hand-back short of its packet count */
class UnhurriedHWController : public CorsairPeripheralV2HWController
{
public:
    UnhurriedHWController(hid_device* dev_handle, const char* path, std::string name, uint16_t vid, uint16_t pid)
        : CorsairPeripheralV2HWController(dev_handle, path, name, vid, pid)
    {
        hand_back_limit = 60000;
    }
};

static GoldenSession CaptureDeviceWireStream(const GoldenDeviceSpec& spec)
{
    ResetMock();
    const size_t reply_len = (spec.list_pkt_size > CORSAIR_V2_WRITE_SIZE) ? 1024 : 64;
    const bool   is_k57    = (spec.detector_pid == CORSAIR_K57_RGB_WIRED_PID);

    g_on_write = [spec, reply_len, is_k57](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x12 && spec.detector_pid != spec.resolved_pid)
        {
            Bytes r = MakeReply(0, reply_len);
            r[3] = (uint8_t)(spec.resolved_pid & 0xFF);
            r[4] = (uint8_t)((spec.resolved_pid >> 8) & 0xFF);
            g_reads.push_back({ (int)reply_len, r });
            return (int)len;
        }
        if(is_k57)
        {
            if(cmd == CORSAIR_V2_CMD_GET && data[3] == 0x11)
            {
                g_reads.push_back({ (int)reply_len, MakeReply(0, reply_len) });
            }
            return (int)len;
        }
        Bytes r = MakeReply(0, reply_len);
        if(spec.detector_pid == CORSAIR_K70_CORE_SE_RGB_PID && data[3] == CORSAIR_V2_VALUE_MODE)
        {
            /* The checked hand-back needs the command echo and the mode it reads back */
            r[1] = cmd;
            r[3] = (cmd == CORSAIR_V2_CMD_GET) ? CORSAIR_V2_MODE_HW : 0;
        }
        g_reads.push_back({ (int)reply_len, r });
        return (int)len;
    };

    /* Use enough LEDs that shorter-report devices also exercise multi-packet BLK_WN writes.
       The K65 PRO MINI sends its full frame, since the default count fits in one packet. */
    const size_t led_count = (spec.detector_pid == CORSAIR_K65_PRO_MINI_PID) ? K65_PRO_MINI_LED_COUNT : 24;
    std::vector<RGBColor> color_storage(led_count);
    std::vector<RGBColor*> color_ptrs(led_count);
    for(size_t i = 0; i < led_count; i++)
    {
        color_ptrs[i] = &color_storage[i];
    }

    size_t construct_end = 0;
    size_t frames_end    = 0;

    {
        std::unique_ptr<CorsairPeripheralV2Controller> ctrl;
        if(spec.is_sw)
        {
            ctrl.reset(new CorsairPeripheralV2SWController((hid_device*)1, "mock", "Golden Device",
                                                           0x1B1C, spec.detector_pid));
        }
        else
        {
            ctrl.reset(new UnhurriedHWController((hid_device*)1, "mock", "Golden Device",
                                                 0x1B1C, spec.detector_pid));
        }

        CHECK(ctrl->IsDeviceSupported());
        construct_end = g_writes.size();

        for(int frame = 0; frame < 3; frame++)
        {
            for(size_t i = 0; i < led_count; i++)
            {
                uint8_t r = (uint8_t)((frame * 67 + i * 11 + 17) & 0xFF);
                uint8_t g = (uint8_t)((frame * 43 + i * 23 + 31) & 0xFF);
                uint8_t b = (uint8_t)((frame * 29 + i * 37 + 53) & 0xFF);
                color_storage[i] = ToRGBColor(r, g, b);
            }
            ctrl->SetLedsDirect(color_ptrs);
        }

        frames_end = g_writes.size();
    }

    GoldenSession session;
    session.detector_pid = spec.detector_pid;
    session.resolved_pid = spec.resolved_pid;
    session.is_sw        = spec.is_sw;

    for(size_t i = 0; i < g_writes.size(); i++)
    {
        char phase = (i < construct_end) ? 'C' : ((i < frames_end) ? 'F' : 'D');
        session.packets.push_back({ phase, g_writes[i].data });
    }

    return session;
}

static bool WriteGoldenFile(const char* path)
{
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if(!out)
    {
        printf("ERROR: cannot open %s for writing\n", path);
        return false;
    }

    std::vector<GoldenDeviceSpec> specs = BuildGoldenDeviceSpecs();
    out << "CV2_GOLDEN_V1 " << specs.size() << "\n";

    for(const GoldenDeviceSpec& spec : specs)
    {
        GoldenSession s = CaptureDeviceWireStream(spec);
        out << "D " << std::hex << s.detector_pid << " " << s.resolved_pid << std::dec
            << " " << (s.is_sw ? 1 : 0) << " " << s.packets.size() << "\n";
        for(const GoldenPacket& pkt : s.packets)
        {
            size_t trimmed = pkt.data.size();
            while(trimmed > 0 && pkt.data[trimmed - 1] == 0)
            {
                trimmed--;
            }
            out << "P " << pkt.phase << " " << pkt.data.size() << " ";
            for(size_t i = 0; i < trimmed; i++)
            {
                char hex[3];
                snprintf(hex, sizeof(hex), "%02x", pkt.data[i]);
                out << hex;
            }
            if(trimmed == 0)
            {
                out << "-";
            }
            out << "\n";
        }
    }

    return true;
}

static bool ReadGoldenFile(const char* path, std::vector<GoldenSession>& sessions)
{
    std::ifstream in(path);
    if(!in)
    {
        return false;
    }

    std::string magic;
    size_t count = 0;
    if(!(in >> magic >> count) || magic != "CV2_GOLDEN_V1")
    {
        return false;
    }

    sessions.clear();
    sessions.reserve(count);

    for(size_t i = 0; i < count; i++)
    {
        std::string tag;
        unsigned int det_pid = 0;
        unsigned int res_pid = 0;
        int is_sw = 0;
        size_t pkt_count = 0;
        if(!(in >> tag >> std::hex >> det_pid >> res_pid >> std::dec >> is_sw >> pkt_count) || tag != "D")
        {
            return false;
        }

        GoldenSession s;
        s.detector_pid = (uint16_t)det_pid;
        s.resolved_pid = (uint16_t)res_pid;
        s.is_sw        = (is_sw != 0);
        s.packets.reserve(pkt_count);

        for(size_t p = 0; p < pkt_count; p++)
        {
            std::string ptag;
            char phase = 0;
            size_t full_len = 0;
            std::string hex;
            if(!(in >> ptag >> phase >> full_len >> hex) || ptag != "P")
            {
                return false;
            }

            Bytes data(full_len, 0);
            if(hex != "-")
            {
                if(hex.size() % 2 != 0 || hex.size() / 2 > full_len)
                {
                    return false;
                }
                for(size_t b = 0; b < hex.size() / 2; b++)
                {
                    unsigned int byte_val = 0;
                    sscanf(hex.c_str() + b * 2, "%2x", &byte_val);
                    data[b] = (uint8_t)byte_val;
                }
            }
            s.packets.push_back({ phase, std::move(data) });
        }

        sessions.push_back(std::move(s));
    }

    return true;
}

static void TestGoldenWireByteStreamAllDevices()
{
    std::vector<GoldenSession> golden;
    const char* golden_path = "tests/CorsairPeripheralV2GoldenBefore.txt";
    bool loaded = ReadGoldenFile(golden_path, golden);
    CHECK(loaded);
    if(!loaded)
    {
        printf("FAIL: could not load golden file %s\n", golden_path);
        return;
    }

    std::vector<GoldenDeviceSpec> specs = BuildGoldenDeviceSpecs();
    CHECK(golden.size() == specs.size());
    if(golden.size() != specs.size())
    {
        return;
    }

    int total_stop_tx_diff_verified = 0;

    for(size_t idx = 0; idx < specs.size(); idx++)
    {
        const GoldenSession& before = golden[idx];
        GoldenSession after = CaptureDeviceWireStream(specs[idx]);

        CHECK(before.detector_pid == after.detector_pid);
        CHECK(before.resolved_pid == after.resolved_pid);
        CHECK(before.is_sw == after.is_sw);
        CHECK(before.packets.size() == after.packets.size());
        if(before.packets.size() != after.packets.size())
        {
            printf("FAIL: packet count mismatch for pid 0x%04X (before=%zu after=%zu)\n",
                   specs[idx].detector_pid, before.packets.size(), after.packets.size());
            continue;
        }

        int frame_stop_tx_count = 0;
        for(size_t p = 0; p < before.packets.size(); p++)
        {
            const GoldenPacket& bp = before.packets[p];
            const GoldenPacket& ap = after.packets[p];

            CHECK(bp.phase == ap.phase);
            CHECK(bp.data.size() == ap.data.size());
            if(bp.data.size() != ap.data.size())
            {
                continue;
            }

            bool is_frame_stop_tx = (ap.phase == 'F'
                                     && ap.data.size() >= 5
                                     && ap.data[2] == CORSAIR_V2_CMD_STOP_TX);

            if(is_frame_stop_tx)
            {
                frame_stop_tx_count++;
                total_stop_tx_diff_verified++;
                CHECK(bp.data[4] == 0x00);
                CHECK(ap.data[4] == 0x01);

                Bytes patched = bp.data;
                patched[4] = 0x01;
                CHECK(patched == ap.data);
            }
            else
            {
                if(bp.data != ap.data)
                {
                    printf("FAIL: unexpected wire diff for pid 0x%04X phase=%c pkt=%zu\n",
                           specs[idx].detector_pid, ap.phase, p);
                    g_failures++;
                }
            }
        }

        /* One SetLEDs StopTransaction packet per rendered frame */
        CHECK(frame_stop_tx_count == 3);
    }

    CHECK(total_stop_tx_diff_verified == (int)(specs.size() * 3));
}

static void TestProbeBusyReplyThenCloseAndRetrySucceeds()
{
    ResetMock();
    bool handle_1_open = true;
    g_on_write = [&handle_1_open](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_STOP_TX && data[4] == 1)
        {
            handle_1_open = false;
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        else if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0 && data[4] == CORSAIR_V2_LIGHT_CTRL2)
        {
            g_reads.push_back({ 1024, MakeReply(handle_1_open ? 3 : 0, 1024) });
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(!handle_1_open);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 1);
    CHECK(HasInfoLog("Lighting endpoint 22 (close-and-retry succeeded after probe reply 3 (Failed), 0 retries)"));

    RGBColor red = ToRGBColor(0xFF, 0x00, 0x00);
    std::vector<RGBColor*> colors = { &red };
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 2);
    CHECK(LastBlockWriteHasDirectHeader());
}

static void TestProbeBothEndpointsRefuseKeepsEndpoint2()
{
    ResetMock();
    g_on_write = [](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0)
        {
            g_reads.push_back({ 1024, MakeReply(3, 1024) });
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 1);
    CHECK(HasInfoLog("Lighting endpoint 22 (both endpoints refused: initial 3 (Failed), close-retry 3 (Failed), fallback 3, keeping default)"));

    RGBColor c = ToRGBColor(0x22, 0x44, 0x66);
    std::vector<RGBColor*> colors = { &c };
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(LastBlockWriteHasDirectHeader());
}

static void TestProbeCloseRetryTimeoutKeepsEndpoint2()
{
    ResetMock();
    int ep2_probes = 0;
    g_on_write = [&ep2_probes](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 0 && data[4] == CORSAIR_V2_LIGHT_CTRL2)
        {
            ep2_probes++;
            if(ep2_probes == 1)
            {
                g_reads.push_back({ 1024, MakeReply(3, 1024) });
            }
            else
            {
                g_reads.push_back({ 0, {} }); /* timeout on close-and-retry */
            }
        }
        else
        {
            g_reads.push_back({ 1024, MakeReply(0, 1024) });
        }
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());
    CHECK(ep2_probes == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 0);
    CHECK(HasInfoLog("Lighting endpoint 22 (close-and-retry got no valid reply after probe reply 3 (Failed), keeping default)"));

    RGBColor c = ToRGBColor(0x01, 0x02, 0x03);
    std::vector<RGBColor*> colors = { &c };
    ctrl.SetLedsDirect(colors);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(LastBlockWriteHasDirectHeader());
}

static void TestSetLedsClosesHandle1NotHandle0()
{
    ResetMock();
    g_on_write = [](const uint8_t*, size_t len) -> int
    {
        g_reads.push_back({ 1024, MakeReply(0, 1024) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());

    g_writes.clear();
    RGBColor c = ToRGBColor(0xAA, 0xBB, 0xCC);
    std::vector<RGBColor*> colors = { &c };
    ctrl.SetLedsDirect(colors);
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 1) == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 0);
}

static void TestK70CoreSeRgbProbesEndpoint()
{
    /* A refused primary endpoint falls back, so the PID is probed rather than pinned */
    for(bool refuse_primary : { false, true })
    {
        ResetMock();
        g_on_write = [refuse_primary](const uint8_t* data, size_t len) -> int
        {
            bool primary = (data[2] == CORSAIR_V2_CMD_START_TX && data[4] == CORSAIR_V2_LIGHT_CTRL2);
            g_reads.push_back({ 64, MakeReply((primary && refuse_primary) ? 3 : 0, 64) });
            return (int)len;
        };

        CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 Core SE RGB",
                                             0x1B1C, CORSAIR_K70_CORE_SE_RGB_PID);
        CHECK(ctrl.IsDeviceSupported());

        g_writes.clear();
        RGBColor c = ToRGBColor(0xAA, 0xBB, 0xCC);
        std::vector<RGBColor*> colors = { &c };
        ctrl.SetLedsDirect(colors);
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, refuse_primary ? CORSAIR_V2_LIGHT_CTRL1 : CORSAIR_V2_LIGHT_CTRL2) == 1);
    }
}

static void TestK70CoreSeRgbLayout()
{
    const corsair_v2_device* dev = nullptr;
    for(unsigned int i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        if(corsair_v2_device_list[i]->pid == CORSAIR_K70_CORE_SE_RGB_PID)
        {
            dev = corsair_v2_device_list[i];
        }
    }
    CHECK(dev != nullptr);
    if(dev == nullptr)
    {
        return;
    }

    for(bool iso : { false, true })
    {
        /* Every key LED: letters through F-row, navigation, numpad, then modifiers */
        std::set<unsigned int> expected;
        for(unsigned int led = 4; led <= 99; led++)
        {
            expected.insert(led);
        }
        expected.insert({ 101, 105, 106, 107, 108, 109, 110, 111, 122 });
        if(iso)
        {
            expected.erase(49);
            expected.insert(100);
        }
        else
        {
            expected.erase(50);
        }

        KeyboardLayoutManager kb(iso ? KEYBOARD_LAYOUT_ISO_QWERTY : KEYBOARD_LAYOUT_ANSI_QWERTY,
                                 dev->layout_new->base_size, dev->layout_new->key_values);
        kb.ChangeKeys(*dev->layout_new);

        const unsigned int      rows = dev->zones[0]->rows;
        const unsigned int      cols = dev->zones[0]->cols;
        matrix_map_type         map  = kb.GetKeyMap(KEYBOARD_MAP_FILL_TYPE_COUNT, rows, cols);
        std::set<unsigned int>  leds;
        std::set<unsigned int>  mapped;

        for(unsigned int i = 0; i < kb.GetKeyCount(); i++)
        {
            CHECK(leds.insert(kb.GetKeyValueAt(i)).second);
        }
        CHECK(leds == expected);

        CHECK(map.map.size() == rows * cols);
        if(map.map.size() != rows * cols)
        {
            continue;
        }
        for(unsigned int cell : map.map)
        {
            if(cell != 0xFFFFFFFF)
            {
                CHECK(mapped.insert(cell).second);
            }
        }
        CHECK(mapped.size() == kb.GetKeyCount());

        auto led_at = [&](unsigned int row, unsigned int col) -> int
        {
            unsigned int cell = map.map[(row * cols) + col];
            return (cell == 0xFFFFFFFF) ? -1 : (int)kb.GetKeyValueAt(cell);
        };
        CHECK(led_at(0,  0) == 41);
        CHECK(led_at(1,  0) == 53);
        CHECK(led_at(3, 12) == (iso ? 50 : -1));
        CHECK(led_at(4,  1) == (iso ? 100 : -1));
        CHECK(led_at(5, 11) == 122);
        CHECK(led_at(1, 20) == 86);
    }
}

static void TestK70CoreSeRgbFullFrame()
{
    ResetMock();
    g_on_write = [](const uint8_t*, size_t len) -> int
    {
        g_reads.push_back({ 64, MakeReply(0, 64) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 Core SE RGB",
                                         0x1B1C, CORSAIR_K70_CORE_SE_RGB_PID);

    /* Highest LED index is the Fn key */
    const size_t            led_count = 123;
    std::vector<RGBColor>   storage(led_count);
    std::vector<RGBColor*>  colors(led_count);
    Bytes                   expected = { CORSAIR_V2_MODE_DIRECT & 0xFF, CORSAIR_V2_MODE_DIRECT >> 8 };
    for(size_t i = 0; i < led_count; i++)
    {
        /* Never zero, so padding cannot pass for LED data */
        uint8_t r = (uint8_t)(i + 1);
        uint8_t g = (uint8_t)(255 - i);
        uint8_t b = (uint8_t)((i % 100) + 101);
        storage[i] = ToRGBColor(r, g, b);
        colors[i]  = &storage[i];
        expected.insert(expected.end(), { r, g, b });
    }

    g_writes.clear();
    ctrl.SetLedsDirect(colors);

    Bytes payload;
    for(const auto& write : g_writes)
    {
        const Bytes& pkt = write.data;
        CHECK(pkt.size() == 65);
        if(pkt[2] == CORSAIR_V2_CMD_BLK_W1)
        {
            CHECK(payload.empty());
            CHECK((size_t)(pkt[4] + (pkt[5] << 8)) == expected.size());
            payload.insert(payload.end(), pkt.begin() + 8, pkt.end());
        }
        else if(pkt[2] == CORSAIR_V2_CMD_BLK_WN)
        {
            payload.insert(payload.end(), pkt.begin() + 4, pkt.end());
        }
    }

    CHECK(payload.size() >= expected.size());
    CHECK(payload.size() >= expected.size() && std::equal(expected.begin(), expected.end(), payload.begin()));
}

static void TestReleaseOnDrainExitIsMiceAndK70CoreSeOnly()
{
    unsigned int held_keyboards = 0;

    for(uint16_t i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        const corsair_v2_device* device = corsair_v2_device_list[i];

        ResetMock();
        CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair", 0x1B1C, device->pid);

        /* A receiver PID resolves its device over the air, which the mock does not answer */
        if(ctrl.GetDeviceData() != device)
        {
            continue;
        }

        bool expected = (device->type == DEVICE_TYPE_MOUSE || device->pid == 0x2B09);
        CHECK(ctrl.ReleaseOnDrainExit() == expected);
        held_keyboards += (ctrl.ReleaseOnDrainExit() && device->type == DEVICE_TYPE_KEYBOARD) ? 1 : 0;
    }

    CHECK(held_keyboards == 1);
}

static const corsair_v2_device* FindDevice(uint16_t pid)
{
    for(unsigned int i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        if(corsair_v2_device_list[i]->pid == pid)
        {
            return corsair_v2_device_list[i];
        }
    }
    return nullptr;
}

static void TestK65ProMiniLayout()
{
    struct LayoutCase
    {
        KEYBOARD_LAYOUT         layout;
        std::set<unsigned int>  absent;
    };

    /* Every LED the board has across all regions */
    const std::set<unsigned int> all_leds =
    {
        0, 1, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
        30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 54, 55, 56, 57,
        75, 76, 78, 79, 80, 81, 82, 100, 105, 106, 107, 108, 110, 111, 122, 129
    };
    const LayoutCase cases[] =
    {
        { KEYBOARD_LAYOUT_ANSI_QWERTY,  { 50, 100 } },
        { KEYBOARD_LAYOUT_ISO_QWERTY,   { 49 }      },
        { KEYBOARD_LAYOUT_JIS,          { }         },
    };
    const corsair_v2_device* dev = FindDevice(CORSAIR_K65_PRO_MINI_PID);
    CHECK(dev != nullptr);
    if(dev == nullptr)
    {
        return;
    }

    for(const LayoutCase& c : cases)
    {
        KeyboardLayoutManager kb(c.layout, dev->layout_new->base_size, dev->layout_new->key_values);
        kb.ChangeKeys(*dev->layout_new);

        const unsigned int      rows    = dev->zones[0]->rows;
        const unsigned int      cols    = dev->zones[0]->cols;
        matrix_map_type         map     = kb.GetKeyMap(KEYBOARD_MAP_FILL_TYPE_COUNT, rows, cols);
        std::set<unsigned int>  expected;
        std::set<unsigned int>  leds;
        std::set<unsigned int>  mapped;

        for(unsigned int led : all_leds)
        {
            if(c.absent.count(led) == 0)
            {
                expected.insert(led);
            }
        }

        for(unsigned int i = 0; i < kb.GetKeyCount(); i++)
        {
            CHECK(leds.insert(kb.GetKeyValueAt(i)).second);
        }
        CHECK(leds == expected);
        CHECK(!leds.empty() && *leds.rbegin() + 1 == K65_PRO_MINI_LED_COUNT);

        CHECK(map.map.size() == rows * cols);
        if(map.map.size() != rows * cols)
        {
            continue;
        }
        for(unsigned int cell : map.map)
        {
            if(cell != 0xFFFFFFFF)
            {
                CHECK(mapped.insert(cell).second);
            }
        }
        CHECK(mapped.size() == kb.GetKeyCount());

        auto led_at = [&](unsigned int row, unsigned int col) -> int
        {
            unsigned int cell = map.map[(row * cols) + col];
            return (cell == 0xFFFFFFFF) ? -1 : (int)kb.GetKeyValueAt(cell);
        };
        CHECK(led_at(0,  0) == 41);
        CHECK(led_at(0, 14) == 129);
        CHECK(led_at(1, 14) == 76);
        CHECK(led_at(2, 14) == 75);
        CHECK(led_at(3, 12) == 110);
        CHECK(led_at(3, 13) == 82);
        CHECK(led_at(3, 14) == 78);
        CHECK(led_at(4,  5) == 0);
        CHECK(led_at(4,  6) == 44);
        CHECK(led_at(4,  7) == 1);
        CHECK(led_at(4, 12) == 80);
        CHECK(led_at(4, 13) == 81);
        CHECK(led_at(4, 14) == 79);
    }
}

static void TestK65ProMiniFullFrame()
{
    ResetMock();
    g_on_write = [](const uint8_t*, size_t len) -> int
    {
        /* Reads omit the report ID that writes carry */
        g_reads.push_back({ 128, MakeReply(0, 128) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K65 PRO MINI",
                                         0x1B1C, CORSAIR_K65_PRO_MINI_PID);
    CHECK(ctrl.IsDeviceSupported());

    std::vector<RGBColor>   storage(K65_PRO_MINI_LED_COUNT);
    std::vector<RGBColor*>  colors(K65_PRO_MINI_LED_COUNT);
    Bytes                   expected = { CORSAIR_V2_MODE_DIRECT & 0xFF, CORSAIR_V2_MODE_DIRECT >> 8 };
    for(size_t i = 0; i < K65_PRO_MINI_LED_COUNT; i++)
    {
        /* Never zero, so padding cannot pass for LED data */
        uint8_t r = (uint8_t)(i + 1);
        uint8_t g = (uint8_t)(255 - i);
        uint8_t b = (uint8_t)((i % 100) + 101);
        storage[i] = ToRGBColor(r, g, b);
        colors[i]  = &storage[i];
        expected.insert(expected.end(), { r, g, b });
    }
    CHECK(expected.size() == 392);

    g_writes.clear();
    ctrl.SetLedsDirect(colors);

    /* Open, first block, three continuations, close */
    CHECK(g_writes.size() == 6);
    if(g_writes.size() != 6)
    {
        return;
    }

    Bytes payload;
    for(size_t i = 0; i < g_writes.size(); i++)
    {
        const Bytes& pkt = g_writes[i].data;
        CHECK(pkt.size() == 129);
        CHECK(pkt[1] == 0x08);

        if(i == 1)
        {
            CHECK(pkt[2] == CORSAIR_V2_CMD_BLK_W1);
            CHECK(pkt[3] == 1);
            CHECK(pkt[4] + (pkt[5] << 8) == 392);
            payload.insert(payload.end(), pkt.begin() + 8, pkt.end());
        }
        else if(i >= 2 && i <= 4)
        {
            CHECK(pkt[2] == CORSAIR_V2_CMD_BLK_WN);
            CHECK(pkt[3] == 1);
            payload.insert(payload.end(), pkt.begin() + 4, pkt.end());
        }
    }
    CHECK(g_writes[0].data[2] == CORSAIR_V2_CMD_START_TX);
    CHECK(g_writes[5].data[2] == CORSAIR_V2_CMD_STOP_TX);

    CHECK(payload.size() >= expected.size());
    CHECK(std::equal(expected.begin(), expected.end(), payload.begin()));
    CHECK(std::all_of(payload.begin() + expected.size(), payload.end(), [](uint8_t v){ return v == 0; }));
}

int main(int argc, char** argv)
{
    if(argc == 3 && strcmp(argv[1], "--generate-golden") == 0)
    {
        if(!WriteGoldenFile(argv[2]))
        {
            return 1;
        }
        printf("wrote golden file %s\n", argv[2]);
        return g_failures ? 1 : 0;
    }

    TestProbeCleanEndpoint2();
    TestProbeCleanEndpoint1Fallback();
    TestProbeStaleInputDrained();
    TestProbeTimeoutThenRecover();
    TestProbeReadErrorThenFallback();
    TestProbeAllTimeoutsKeepsEndpoint2();
    TestPinnedPidsSkipProbe();
    TestSkipReadsK57WiredUnchanged();
    TestInitRetriesSetRenderModeAndLightingControl();
    TestProbeShortReadAndWriteFailureRetry();
    TestDrainCapOnChattyDevice();
    TestInitExhaustedRetriesLogsFailure();
    TestProbeBusyReplyThenCloseAndRetrySucceeds();
    TestProbeBothEndpointsRefuseKeepsEndpoint2();
    TestProbeCloseRetryTimeoutKeepsEndpoint2();
    TestSetLedsClosesHandle1NotHandle0();
    TestK70CoreSeRgbProbesEndpoint();
    TestK70CoreSeRgbLayout();
    TestK70CoreSeRgbFullFrame();
    TestReleaseOnDrainExitIsMiceAndK70CoreSeOnly();
    TestK65ProMiniLayout();
    TestK65ProMiniFullFrame();
    TestGoldenWireByteStreamAllDevices();

    if(g_failures)
    {
        printf("%d failure(s)\n", g_failures);
        return 1;
    }

    printf("all CorsairPeripheralV2 probe tests passed\n");
    return 0;
}
