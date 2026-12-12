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
#include <functional>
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
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_STOP_TX, 1, 0) == 1);

    RGBColor green = ToRGBColor(0x00, 0xFF, 0x00);
    std::vector<RGBColor*> colors = { &green };
    ctrl.SetLedsDirect(colors);

    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL1) == 1);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 1, CORSAIR_V2_LIGHT_CTRL2) == 0);
    CHECK(!LastBlockWriteHasDirectHeader());
    CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB TKL] construct: pid=0x1B73 endpoint=0x01 reason=probe_fallback probe_replies=[5] final_reply=5(Unsupported) retries=0"));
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
    CHECK(probe_attempts == 2);
    CHECK(CountWrites(CORSAIR_V2_CMD_START_TX, 0, CORSAIR_V2_LIGHT_CTRL2) == 2);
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
        CHECK(HasWarningLog("[CorsairV2 diag][Corsair K70 RGB PRO V2] StopTransaction(0): write=1025 read=1024 reply=0"));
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
    CHECK(CountWarningLogs("StopTransaction(0)") == CORSAIR_V2_DIAG_INITIAL_FRAMES);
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
    CHECK(CountWarningLogs("StopTransaction(0): write=1025 read=0 reply=none") == 1);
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
    CHECK(CountWarningLogs("StopTransaction(0): write=1025 read=1024 reply=0") == 1);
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

int main()
{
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

    if(g_failures)
    {
        printf("%d failure(s)\n", g_failures);
        return 1;
    }

    printf("all CorsairPeripheralV2 probe tests passed\n");
    return 0;
}
