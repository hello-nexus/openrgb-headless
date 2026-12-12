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
#include <sstream>
#include <string>
#include <vector>
#include <hidapi.h>
#include "LogManager.h"
#include "CorsairPeripheralV2HardwareController.h"
#include "CorsairPeripheralV2SoftwareController.h"

static std::vector<std::string> g_warning_logs;

LogManager* LogManager::instance = nullptr;
LogManager::LogManager() : loglevel(LL_WARNING), verbosity(LL_WARNING), log_console_enabled(false), print_source(false) {}
LogManager::~LogManager() {}
LogManager* LogManager::get()
{
    static LogManager mgr;
    return &mgr;
}
void LogManager::LogEntry(const char* /*filename*/, int /*line*/, unsigned int level, const char* fmt, ...)
{
    /* Mirror shipped `--loglevel warning`: drop anything more verbose than LL_WARNING */
    if(level > loglevel)
    {
        return;
    }
    if(level != LL_WARNING)
    {
        return;
    }
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    g_warning_logs.emplace_back(buf);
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
    g_warning_logs.clear();
    g_read_calls = 0;
    g_on_write   = nullptr;
}

static bool HasWarningLog(const char* needle)
{
    for(const std::string& line : g_warning_logs)
    {
        if(line.find(needle) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

static int CountWarningLogs(const char* needle)
{
    int count = 0;
    for(const std::string& line : g_warning_logs)
    {
        if(line.find(needle) != std::string::npos)
        {
            count++;
        }
    }
    return count;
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_ok probe_replies=[0] final_reply=0 retries=0"));
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] SetRenderMode(SW): write=1025 read=1024 reply=0 retries=0"));
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] LightingControl(0x5F): write=1025 read=1024 reply=0 retries=0"));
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB TKL] construct: pid=0x1B73 endpoint=0x01 reason=probe_fallback probe_replies=[5] initial_reply=5(Unsupported) close_retry_reply=5(Unsupported) retries=0 fallback_start_tx=0"));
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_ok probe_replies=[-1,-1,0] final_reply=0 retries=2"));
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_no_reply probe_replies=[-1,-1,-1,-1] attempts=4"));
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
        CHECK(HasWarningLog("SetRenderMode(SW): write="));
        CHECK(HasWarningLog("read=64 reply=0 retries=0"));

        RGBColor c = ToRGBColor(0xAA, 0xBB, 0xCC);
        std::vector<RGBColor*> colors = { &c };
        ctrl.SetLedsDirect(colors);
        CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 1);
        CHECK(LastBlockWriteHasDirectHeader());
        CHECK(HasWarningLog("endpoint=0x22 reason=pinned"));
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
        CHECK(HasWarningLog("SetRenderMode(SW): write=1025 read=1024 reply=0 retries=2"));
        CHECK(HasWarningLog("LightingControl(0x5F): write=1025 read=1024 reply=0 retries=1"));
    }

    CHECK(mode_hw_attempts == 1);
    CHECK(HasWarningLog("SetRenderMode(HW): failed write=1025 read=0 attempts=1"));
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_ok probe_replies=[-1,-1,0] final_reply=0 retries=2"));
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
    CHECK(HasWarningLog("SetRenderMode(SW): failed write=-1 read=-1 attempts=4"));
    CHECK(HasWarningLog("LightingControl(0x5F): failed write=1025 read=0 attempts=4"));
}

static void TestWarningLevelEmitsAllDiagLines()
{
    ResetMock();
    g_on_write = [](const uint8_t*, size_t len) -> int
    {
        g_reads.push_back({ 1024, MakeReply(0, 1024) });
        return (int)len;
    };

    {
        CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                             0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
        CHECK(ctrl.IsDeviceSupported());

        RGBColor c = ToRGBColor(0xFF, 0x80, 0x00);
        std::vector<RGBColor*> colors = { &c };
        ctrl.SetLedsDirect(colors);

        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22"));
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] SetRenderMode(SW): write=1025 read=1024 reply=0 retries=0"));
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] LightingControl(0x5F): write=1025 read=1024 reply=0 retries=0"));
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] StartTransaction(1) ep=0x22: write=1025 read=1024 reply=0"));
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] SetLEDs: size=5 pkt=1025 w1=1025 read=1024 reply=0 cont_pkts=0 cont_err=0"));
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] StopTransaction(1): write=1025 read=1024 reply=0"));
    }

    /* Destructor SetRenderMode(HW) result must be emitted at LL_WARNING */
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] SetRenderMode(HW): write=1025 read=1024 reply=0 retries=0"));
}

static void TestRateLimitHoldsOverManyFrames()
{
    ResetMock();
    bool inject_error = false;
    g_on_write = [&inject_error](const uint8_t* data, size_t len) -> int
    {
        uint8_t cmd = data[2];
        if(inject_error)
        {
            if(cmd == CORSAIR_V2_CMD_START_TX && data[3] == 1)
            {
                g_reads.push_back({ 1024, MakeReply(3, 1024) });
                return (int)len;
            }
            if(cmd == CORSAIR_V2_CMD_BLK_W1)
            {
                g_reads.push_back({ 1024, MakeReply(3, 1024) });
                return (int)len;
            }
            if(cmd == CORSAIR_V2_CMD_STOP_TX)
            {
                g_reads.push_back({ 0, {} });
                return (int)len;
            }
        }
        g_reads.push_back({ 1024, MakeReply(0, 1024) });
        return (int)len;
    };

    CorsairPeripheralV2HWController ctrl((hid_device*)1, "mock", "Corsair K70 RGB PRO V2",
                                         0x1B1C, CORSAIR_K70_RGB_PRO_V2_PID);
    CHECK(ctrl.IsDeviceSupported());

    /* Drop constructor logs so we count only steady-state frame logs */
    g_warning_logs.clear();

    RGBColor c = ToRGBColor(0x10, 0x20, 0x30);
    std::vector<RGBColor*> colors = { &c };

    /* Many identical healthy frames: only the initial burst should log */
    for(int i = 0; i < 100; i++)
    {
        ctrl.SetLedsDirect(colors);
    }

    CHECK(CountWarningLogs("StartTransaction(1)") == CORSAIR_V2_DIAG_INITIAL_FRAMES);
    CHECK(CountWarningLogs("SetLEDs:") == CORSAIR_V2_DIAG_INITIAL_FRAMES);
    CHECK(CountWarningLogs("StopTransaction(1)") == CORSAIR_V2_DIAG_INITIAL_FRAMES);
    CHECK((int)g_warning_logs.size() == CORSAIR_V2_DIAG_INITIAL_FRAMES * 3);

    /* Inject a persistent failure: first failing frame logs immediately, rest do not flood */
    g_warning_logs.clear();
    inject_error = true;
    for(int i = 0; i < 50; i++)
    {
        ctrl.SetLedsDirect(colors);
    }

    CHECK(CountWarningLogs("StartTransaction(1) ep=0x22: write=1025 read=1024 reply=3") == 1);
    CHECK(CountWarningLogs("SetLEDs: size=5 pkt=1025 w1=1025 read=1024 reply=3") == 1);
    CHECK(CountWarningLogs("StopTransaction(1): write=1025 read=0 reply=none") == 1);
    CHECK((int)g_warning_logs.size() == 3);

    /* Recover back to healthy: code change logs immediately once, then stays quiet */
    g_warning_logs.clear();
    inject_error = false;
    for(int i = 0; i < 50; i++)
    {
        ctrl.SetLedsDirect(colors);
    }

    CHECK(CountWarningLogs("StartTransaction(1) ep=0x22: write=1025 read=1024 reply=0") == 1);
    CHECK(CountWarningLogs("SetLEDs: size=5 pkt=1025 w1=1025 read=1024 reply=0") == 1);
    CHECK(CountWarningLogs("StopTransaction(1): write=1025 read=1024 reply=0") == 1);
    CHECK((int)g_warning_logs.size() == 3);

    /* Flapping state every frame must still respect the per-period change cap */
    g_warning_logs.clear();
    for(int i = 0; i < 40; i++)
    {
        inject_error = (i % 2 == 0);
        ctrl.SetLedsDirect(colors);
    }

    CHECK((int)g_warning_logs.size() <= CORSAIR_V2_DIAG_MAX_CHANGES);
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
        g_reads.push_back({ (int)reply_len, MakeReply(0, reply_len) });
        return (int)len;
    };

    /* Use enough LEDs that shorter-report devices also exercise multi-packet BLK_WN writes */
    constexpr size_t led_count = 24;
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
            ctrl.reset(new CorsairPeripheralV2HWController((hid_device*)1, "mock", "Golden Device",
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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_close_retry_ok probe_replies=[3] initial_reply=3(Failed) close_retry_reply=0 retries=0"));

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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_both_refused probe_replies=[3] initial_reply=3(Failed) close_retry_reply=3(Failed) retries=0 fallback_start_tx=3"));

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
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] construct: pid=0x1BB3 endpoint=0x22 reason=probe_close_retry_no_reply probe_replies=[3] initial_reply=3(Failed) close_retry_reply=-1 retries=0"));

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
    TestWarningLevelEmitsAllDiagLines();
    TestRateLimitHoldsOverManyFrames();
    TestProbeBusyReplyThenCloseAndRetrySucceeds();
    TestProbeBothEndpointsRefuseKeepsEndpoint2();
    TestProbeCloseRetryTimeoutKeepsEndpoint2();
    TestSetLedsClosesHandle1NotHandle0();
    TestGoldenWireByteStreamAllDevices();

    if(g_failures)
    {
        printf("%d failure(s)\n", g_failures);
        return 1;
    }

    printf("all CorsairPeripheralV2 probe tests passed\n");
    return 0;
}
