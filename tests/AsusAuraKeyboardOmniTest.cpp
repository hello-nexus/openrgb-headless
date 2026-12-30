/*---------------------------------------------------------*\
| AsusAuraKeyboardOmniTest.cpp                              |
|                                                           |
|   Wired keyboards: every HID call of every model that     |
|   uses the shared ASUS Aura keyboard controller has to    |
|   match AsusAuraKeyboardGoldenBefore.txt, recorded from   |
|   the controller as it was before the Omni Receiver.      |
|   ROG Omni Receiver: identity, transport, pacing, save.   |
|                                                           |
|   Linked with the objects of the headless build, minus    |
|   the one holding main(); the hid_* functions below take  |
|   the place of the shared hidapi library's.               |
|                                                           |
|   "--record" prints the golden file. Build with           |
|   -DWIRED_ONLY against a tree without the receiver.       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <hidapi.h>
#include "AsusAuraKeyboardController.h"
#include "DetectionManager.h"
#include "LogManager.h"
#include "NetworkProtocol.h"
#include "NetworkServer.h"
#include "RGBController_AsusAuraKeyboard.h"

using namespace std::chrono;

typedef std::vector<unsigned char> Packet;

DetectedControllers DetectAsusAuraUSBKeyboard(hid_device_info* info, const std::string& name);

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
| HID stub. Any path other than the receiver's is a wired   |
| keyboard that answers at once.                            |
\*---------------------------------------------------------*/
struct Reply
{
    steady_clock::time_point    ready;
    Packet                      data;
};

struct hid_device_
{
    std::string         path;
    std::deque<Reply>   replies;
};

struct Write
{
    std::string                 path;
    Packet                      data;
    steady_clock::time_point    time;
    bool                        answered;
};

struct Node
{
    const char*         path;
    int                 interface_number;
    unsigned short      usage_page;
    int                 from_enumeration;
};

static std::recursive_mutex stub_mutex;
static std::string          trace;              /* wired HID calls                  */
static unsigned char        wired_layout[2];
static std::vector<Write>   writes;             /* receiver writes                  */
static std::vector<std::string> opened;
static std::vector<Node>    nodes;
static int                  enumerations;
static Packet               identity_reply;     /* empty: no reply                  */
static Packet               stray_reply;        /* sent endlessly when not empty    */
static bool                 keyboard_on;
static bool                 keyboard_silent;
static bool                 write_fails;
static int                  ack_every;          /* 1 in N Direct acks, -N: all but */
static int                  direct_count;
static int                  refuse_next;        /* lighting writes to refuse        */
static Packet               odd_ack;            /* replaces every lighting ack      */
static int                  ack_ms;
static int                  max_outstanding;
static const char*          forbidden;          /* first write the receiver path must never see */

static bool IsReceiverPath(const std::string& path)
{
    return(path == "rx" || path == "kb" || path == "node");
}

static void Queue(hid_device* dev, Packet data, int delay_ms)
{
    data.resize(64);
    dev->replies.push_back({ steady_clock::now() + milliseconds(delay_ms), data });
}

static void ReceiverWrite(hid_device* dev, const Packet& d)
{
    writes.push_back({ dev->path, d, steady_clock::now(), false });

    if(d.size() != 64)                              forbidden = "length is not 64";
    if(d[0] != 0x01 && d[0] != 0x02)                forbidden = "report ID other than 1 and 2";
    if(d[0] == 0x01 && d[1] != 0xA0)                forbidden = "receiver command other than A0";
    if(d[0] == 0x01 && dev->path == "kb")           forbidden = "report 1 on the keyboard channel";
    if(d[0] == 0x02 && dev->path == "rx")           forbidden = "report 2 on the receiver channel";
    if(d[0] == 0x02 && d[1] == 0x67)                forbidden = "02 67";

    if(d[0] == 0x01)
    {
        if(!identity_reply.empty())
        {
            Queue(dev, identity_reply, 2);
        }
        return;
    }

    max_outstanding = std::max(max_outstanding, (int)dev->replies.size() + 1);

    if(keyboard_silent || write_fails)
    {
        return;
    }

    if(d[1] == 0xC0 && ack_every != 1)
    {
        bool nth = (++direct_count % abs(ack_every) == 0);
        if(nth != (ack_every > 0))
        {
            return;
        }
    }

    writes.back().answered = true;

    if(d[1] == 0x12 && d[2] == 0x00)
    {
        Queue(dev, { 0x02, 0x12, 0x00, 0x00, 0x00, 0x07, 0x00, 0x03, 0x00, 0x06, 0x00, 0x06, 0x07, 0x00, 0x04 }, 2);
    }
    else if(!keyboard_on)
    {
        Queue(dev, { 0x02, 0xFF, 0xAA }, 2);
    }
    else if(d[1] == 0x12 && d[2] == 0x12)
    {
        Queue(dev, { 0x02, 0x12, 0x12, 0x00, 0x00, wired_layout[0], wired_layout[1] }, 2);
    }
    else if(refuse_next > 0)
    {
        refuse_next--;
        Queue(dev, { 0x02, 0xFF, 0xAA }, 2);
    }
    else if(!odd_ack.empty())
    {
        Queue(dev, odd_ack, ack_ms);
    }
    else
    {
        Packet ack = d;
        ack[2] = (d[1] == 0xC0) ? 0x82 : d[2];
        Queue(dev, ack, ack_ms);
    }
}

static void Trace(const char* format, int value)
{
    char text[32];
    snprintf(text, sizeof(text), format, value);
    trace += text;
}

extern "C"
{
    hid_device* HID_API_EXPORT HID_API_CALL hid_open_path(const char* path)
    {
        std::lock_guard<std::recursive_mutex> lock(stub_mutex);
        opened.push_back(path);
        hid_device* dev = new hid_device_;
        dev->path = path;
        return(dev);
    }

    void HID_API_EXPORT HID_API_CALL hid_close(hid_device* dev)
    {
        delete dev;
    }

    int HID_API_EXPORT HID_API_CALL hid_write(hid_device* dev, const unsigned char* data, size_t length)
    {
        std::lock_guard<std::recursive_mutex> lock(stub_mutex);
        if(IsReceiverPath(dev->path))
        {
            ReceiverWrite(dev, Packet(data, data + length));
            return(write_fails ? -1 : (int)length);
        }

        Trace("W%d:", (int)length);
        for(size_t i = 0; i < length; i++)
        {
            Trace("%02x", data[i]);
        }

        Packet reply(64);
        reply[0] = data[1];
        reply[1] = data[2];
        reply[4] = (data[1] == 0x12 && data[2] == 0x12) ? wired_layout[0] : 0x02;
        reply[5] = (data[1] == 0x12 && data[2] == 0x12) ? wired_layout[1] : 0x00;
        dev->replies.clear();
        dev->replies.push_back({ steady_clock::now(), reply });
        return((int)length);
    }

    int HID_API_EXPORT HID_API_CALL hid_read(hid_device* dev, unsigned char* data, size_t length)
    {
        std::lock_guard<std::recursive_mutex> lock(stub_mutex);
        if(IsReceiverPath(dev->path))
        {
            forbidden = "read without a timeout";
            return(-1);
        }
        Trace("R%d ", (int)length);
        memset(data, 0, length);
        if(!dev->replies.empty())
        {
            memcpy(data, dev->replies.front().data.data(), 64);
            dev->replies.pop_front();
        }
        return(64);
    }

    int HID_API_EXPORT HID_API_CALL hid_read_timeout(hid_device* dev, unsigned char* data, size_t length, int ms)
    {
        if(!IsReceiverPath(dev->path))
        {
            Trace("T%d ", ms);
            dev->replies.clear();
            return(0);
        }

        if(ms < 0 || length != 64)
        {
            forbidden = "unbounded read";
        }

        steady_clock::time_point until = steady_clock::now() + milliseconds(ms);

        while(true)
        {
            {
                std::lock_guard<std::recursive_mutex> lock(stub_mutex);
                if(!dev->replies.empty() && dev->replies.front().ready <= steady_clock::now())
                {
                    memcpy(data, dev->replies.front().data.data(), 64);
                    dev->replies.pop_front();
                    return(64);
                }
                if(!stray_reply.empty())
                {
                    Packet stray = stray_reply;
                    stray.resize(64);
                    memcpy(data, stray.data(), 64);
                    return(64);
                }
            }
            if(steady_clock::now() >= until)
            {
                return(0);
            }
            std::this_thread::sleep_for(microseconds(200));
        }
    }

    int HID_API_EXPORT_CALL hid_get_serial_number_string(hid_device* dev, wchar_t* string, size_t)
    {
        wcscpy(string, IsReceiverPath(dev->path) ? L"ABCDEF012345xy" : L"SERIAL");
        return(0);
    }

    struct hid_device_info HID_API_EXPORT* HID_API_CALL hid_enumerate(unsigned short vendor_id, unsigned short product_id)
    {
        hid_device_info* list = nullptr;
        enumerations++;
        for(const Node& node : nodes)
        {
            if(enumerations < node.from_enumeration)
            {
                continue;
            }
            hid_device_info* info   = (hid_device_info*)calloc(1, sizeof(hid_device_info));
            info->path              = strdup(node.path);
            info->vendor_id         = vendor_id;
            info->product_id        = product_id;
            info->interface_number  = node.interface_number;
            info->usage_page        = node.usage_page;
            info->next              = list;
            list                    = info;
        }
        return(list);
    }

    void HID_API_EXPORT HID_API_CALL hid_free_enumeration(struct hid_device_info* list)
    {
        while(list != nullptr)
        {
            hid_device_info* next = list->next;
            free(list->path);
            free(list);
            list = next;
        }
    }
}

/*---------------------------------------------------------*\
| Runs device calls on the test thread                      |
\*---------------------------------------------------------*/
struct TestDevice : public RGBController_AuraKeyboard
{
    using RGBController_AuraKeyboard::RGBController_AuraKeyboard;
    using RGBController_AuraKeyboard::active_mode;
    using RGBController_AuraKeyboard::colors;
    using RGBController_AuraKeyboard::leds;
    using RGBController_AuraKeyboard::modes;
    using RGBController_AuraKeyboard::serial;
    using RGBController_AuraKeyboard::version;
};

static TestDevice* Access(RGBController* controller)
{
    return((TestDevice*)controller);
}

typedef std::function<void(const std::string&)> StepFunction;

/*---------------------------------------------------------*\
| Every mode with every direction and color mode, saves,    |
| and the LED updates                                       |
\*---------------------------------------------------------*/
static void RunHardwareModes(TestDevice* device, const StepFunction& step)
{
    for(size_t m = 0; m < device->modes.size(); m++)
    {
        mode& current = device->modes[m];

        for(size_t c = 0; c < current.colors.size(); c++)
        {
            current.colors[c] = ToRGBColor((0x11 + c), (0x81 + c), (0xE1 + c));
        }

        device->active_mode = (int)m;

        for(int variant = 0; variant < 5; variant++)
        {
            if(variant == 4 && !(current.flags & MODE_FLAG_HAS_RANDOM_COLOR))
            {
                continue;
            }
            if(variant < 4)
            {
                current.direction = variant;
            }
            else
            {
                current.color_mode = MODE_COLORS_RANDOM;
            }
            device->DeviceUpdateMode();
            step(current.name + " " + std::to_string(variant));
        }

        device->DeviceSaveMode();
        step(current.name + " save");
    }
}

static void SetColors(TestDevice* device, int seed)
{
    for(size_t i = 0; i < device->colors.size(); i++)
    {
        device->colors[i] = ToRGBColor(((i + seed) & 0xFF), ((2 * i + seed) & 0xFF), ((255 - i) & 0xFF));
    }
}

static std::vector<std::string> RecordWired()
{
    static const uint16_t pids[] =
    {
        AURA_ROG_AZOTH_USB_PID, AURA_ROG_AZOTH_2_4_PID, AURA_ROG_CLAYMORE_PID, AURA_ROG_FALCHION_WIRED_PID,
        AURA_ROG_FALCHION_WIRELESS_PID, AURA_ROG_STRIX_FLARE_PID, AURA_ROG_STRIX_FLARE_PNK_LTD_PID,
        AURA_ROG_STRIX_FLARE_COD_BO4_PID, AURA_ROG_STRIX_FLARE_II_PID, AURA_ROG_STRIX_FLARE_II_ANIMATE_PID,
        AURA_ROG_STRIX_SCOPE_PID, AURA_ROG_STRIX_SCOPE_TKL_PID, AURA_ROG_STRIX_SCOPE_TKL_PNK_LTD_PID,
        AURA_ROG_STRIX_SCOPE_RX_PID, AURA_ROG_STRIX_SCOPE_RX_TKL_DELUXE_PID, AURA_ROG_STRIX_SCOPE_RX_EVA_02_PID,
        AURA_ROG_STRIX_SCOPE_NX_TKL_MOONLIGHT_WHITE_PID, AURA_ROG_STRIX_SCOPE_NX_WIRELESS_DELUXE_USB_PID,
        AURA_ROG_STRIX_SCOPE_NX_WIRELESS_DELUXE_2_4_PID, AURA_ROG_STRIX_SCOPE_II_PID, AURA_ROG_STRIX_SCOPE_II_RX_PID,
        AURA_ROG_STRIX_SCOPE_II_96_WIRELESS_USB_PID, AURA_ROG_STRIX_SCOPE_II_96_RX_WIRELESS_USB_PID,
        AURA_TUF_K1_GAMING_PID, AURA_TUF_K3_GAMING_PID, AURA_TUF_K3_GAMING_GEN_II_PID, AURA_TUF_K5_GAMING_PID,
        AURA_TUF_K7_GAMING_PID, AURA_TUF_K3_GENII_MIKU_EDITION_PID,
    };

    std::vector<std::string> lines;

    for(uint16_t pid : pids)
    {
        for(int layout = 1; layout <= 2; layout++)
        {
            wired_layout[0] = (unsigned char)layout;
            wired_layout[1] = 1;
            trace.clear();

            hid_device_info info    = {};
            info.path               = (char*)"wired";
            info.product_id         = pid;
            info.release_number     = 0x1000;

            RGBController* controller = DetectAsusAuraUSBKeyboard(&info, "Wired")[0];
            TestDevice*     device    = Access(controller);

            StepFunction step = [&](const std::string& name)
            {
                /*-----------------------------------------*\
                | FNV-1a of the bytes, lengths and timeouts |
                \*-----------------------------------------*/
                uint64_t hash = 0xcbf29ce484222325ull;
                for(char c : trace)
                {
                    hash = (hash ^ (unsigned char)c) * 0x100000001b3ull;
                }
                char line[160];
                snprintf(line, sizeof(line), "%04X layout %d %s: %u %016llx", pid, layout, name.c_str(), (unsigned)trace.size(), (unsigned long long)hash);
                lines.push_back(line);
                trace.clear();
            };

            step("detect " + device->version + " " + device->serial + " " + std::to_string(device->leds.size()));
            SetColors(device, 7);
            device->DeviceUpdateLEDs();
            step("LEDs");
            device->DeviceUpdateZoneLEDs(0);
            step("zone");
            if(device->leds.size() > 3)
            {
                device->DeviceUpdateSingleLED(3);
            }
            step("single");
            RunHardwareModes(device, step);
            delete controller;
            step("close");
        }
    }

    return(lines);
}

static void TestWiredUnchanged()
{
    std::vector<std::string>    now = RecordWired();
    std::ifstream               file("tests/AsusAuraKeyboardGoldenBefore.txt");
    std::vector<std::string>    before;
    std::string                 line;

    while(std::getline(file, line))
    {
        before.push_back(line);
    }

    CHECK(before.size() > 1000);
    CHECK(before.size() == now.size());

    for(size_t i = 0; i < before.size() && i < now.size(); i++)
    {
        if(before[i] != now[i])
        {
            printf("FAIL wired output changed\n  before %s\n  now    %s\n", before[i].c_str(), now[i].c_str());
            failures++;
            break;
        }
    }
}

#ifndef WIRED_ONLY

DetectedControllers DetectAsusOmniReceiverAzoth(hid_device_info* info, const std::string& name);

static const Packet AZOTH = { 0x01, 0xA0, 0x00, 0x01, 0x00, 0x85, 0x1A, 0x02, 0x04 };

static std::vector<PLogMessage> log_messages;

static void Reset(const Packet& identity)
{
    writes.clear();
    opened.clear();
    enumerations        = 0;
    identity_reply      = identity;
    stray_reply.clear();
    keyboard_on         = true;
    keyboard_silent     = false;
    write_fails         = false;
    refuse_next         = 0;
    ack_every           = 1;
    direct_count        = 0;
    odd_ack.clear();
    ack_ms              = 2;
    max_outstanding     = 0;
    wired_layout[0]     = 1;
    wired_layout[1]     = 1;
    nodes               = { { "kb", 2, 0xFF00, 0 }, { "mouse", 2, 0xFF01, 0 }, { "rx", 2, 0xFF02, 0 } };
    log_messages.clear();
}

static DetectedControllers Detect(const char* path = "rx")
{
    hid_device_info info    = {};
    info.path               = (char*)path;
    info.vendor_id          = 0x0B05;
    info.product_id         = 0x1ACE;
    info.interface_number   = 2;
    info.usage_page         = 0xFF02;
    return(DetectAsusOmniReceiverAzoth(&info, "ASUS ROG Azoth (Omni Receiver)"));
}

static long long Elapsed(const std::function<void()>& run)
{
    steady_clock::time_point start = steady_clock::now();
    run();
    return(duration_cast<milliseconds>(steady_clock::now() - start).count());
}

static int Count(unsigned char command, unsigned char sub)
{
    std::lock_guard<std::recursive_mutex> lock(stub_mutex);
    int count = 0;
    for(const Write& write : writes)
    {
        count += (write.data[1] == command && write.data[2] == sub);
    }
    return(count);
}

static void LogCallback(void*, unsigned int, PLogMessage message)
{
    log_messages.push_back(message);
}

static std::string Log(unsigned int level)
{
    std::string text;
    for(const PLogMessage& message : log_messages)
    {
        if(message->level == level)
        {
            text += message->text + "\n";
        }
    }
    return(text);
}

static uint16_t Parse(Packet reply)
{
    reply.resize(64);
    return(AsusOmniParseAzothPID(reply.data()));
}

static void TestIdentityParsing()
{
    CHECK(Parse(AZOTH) == 0x1A85);
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0x83, 0x1A, 2, 4 }) == 0x1A83);
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0xB0, 0x1A, 2, 4 }) == 0);

    /* Azoth PID on the mouse report */
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0x85, 0x1A, 3, 5 }) == 0);

    /* Mouse and keyboard, in either order and record spacing */
    CHECK(Parse({ 1, 0xA0, 0, 2, 0, 0x85, 0x1A, 2, 4, 0x72, 0x1A, 3, 5 }) == 0x1A85);
    CHECK(Parse({ 1, 0xA0, 0, 2, 0, 0x72, 0x1A, 3, 5, 0x85, 0x1A, 2, 4 }) == 0x1A85);
    CHECK(Parse({ 1, 0xA0, 0, 2, 0, 0x72, 0x1A, 3, 5, 1, 0x85, 0x1A, 2, 4 }) == 0x1A85);
    CHECK(Parse({ 1, 0xA0, 0, 2, 0, 0x72, 0x1A, 3, 5, 0xB0, 0x1A, 2, 4 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0x72, 0x1A, 3, 5 }) == 0);

    /* Malformed */
    CHECK(Parse({ 1, 0xA0 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 0, 0, 0x85, 0x1A, 2, 4 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 0xFF, 0, 0x85, 0x1A, 2, 4 }) == 0);
    CHECK(Parse({ 1, 0xA1, 0, 1, 0, 0x85, 0x1A, 2, 4 }) == 0);
    CHECK(Parse({ 2, 0xA0, 0, 1, 0, 0x85, 0x1A, 2, 4 }) == 0);

    /* Bytes left over after the listed records */
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0xB0, 0x1A, 2, 4, 0x85, 0x1A, 2 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0xB0, 0x1A, 2, 4, 0, 0x85, 0x1A, 2 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 1, 0, 0xB0, 0x85, 0x1A, 2 }) == 0);
    CHECK(Parse({ 1, 0xA0, 0, 2, 0, 0xB0, 0x1A, 2, 4, 0x72, 0x1A, 3, 5, 0, 0, 0x85, 0x1A, 2 }) == 0);
}

static void TestNothingSentBeforeIdentity()
{
    const Packet rejected[] =
    {
        { 1, 0xA0, 0, 1, 0, 0xB0, 0x1A, 2, 4 },     /* Scope II 96      */
        { 1, 0xA0, 0, 1, 0, 0x72, 0x1A, 3, 5 },     /* mouse only       */
        { 1, 0xA0, 0, 1, 0, 0x85, 0x1A, 3, 5 },     /* wrong report ID  */
        { 1, 0xA0 },                                /* nothing paired   */
        { 1, 0xA0, 0, 0xFF, 0xFF, 0xFF },           /* malformed        */
        { 1, 0xFF, 0xAA },                          /* refused          */
        {},                                         /* no reply         */
    };

    for(const Packet& identity : rejected)
    {
        Reset(identity);
        long long ms = Elapsed([]{ CHECK(Detect().empty()); });

        CHECK(ms < 600);
        CHECK(writes.size() == 1);
        CHECK(writes[0].path == "rx" && writes[0].data[0] == 0x01 && writes[0].data[1] == 0xA0);
        CHECK(opened == std::vector<std::string>{ "rx" });
        CHECK(!Log(LL_WARNING).empty());
    }

    Reset({ 1, 0xA0, 0, 1, 0, 0xB0, 0x1A, 2, 4 });
    Detect();
    CHECK(Log(LL_WARNING).find("01 A0 00 01 00 B0 1A 02 04") != std::string::npos);
    CHECK(Log(LL_WARNING).find("first PID 1AB0") != std::string::npos);

    /* Another program's serial number replies never end: bounded, and not logged */
    Reset({});
    stray_reply = { 1, 0xA1, 0, 0, 0, 'Z', 'Z', 'Z', 'Z' };
    CHECK(Elapsed([]{ CHECK(Detect().empty()); }) < 600);
    CHECK(writes.size() == 1);
    CHECK(Log(LL_WARNING).find("5A") == std::string::npos);

    Reset(AZOTH);
    DetectedControllers found = Detect();
    CHECK(found.size() == 1);
    CHECK(writes[0].path == "rx" && writes[0].data[1] == 0xA0);
    CHECK((opened == std::vector<std::string>{ "rx", "kb" }));
    CHECK(Count(0xA0, 0x00) == 1);
    CHECK(Access(found[0])->serial == "ABCDEF012345");
    CHECK(Access(found[0])->version == "04.00.07");
    CHECK(Log(LL_WARNING).find("ABCDEF") == std::string::npos);
    delete found[0];
}

static void TestKeyboardChannelLookup()
{
    /* Linux and macOS: one node for every collection */
    Reset(AZOTH);
    nodes = { { "node", 2, 0xFF00, 0 }, { "node", 2, 0xFF01, 0 }, { "node", 2, 0xFF02, 0 } };
    DetectedControllers found = Detect("node");
    CHECK(found.size() == 1);
    for(RGBController* controller : found) delete controller;

    /* Hotplug: the keyboard collection arrives late */
    Reset(AZOTH);
    nodes[0].from_enumeration = 3;
    found = Detect();
    CHECK(found.size() == 1);
    for(RGBController* controller : found) delete controller;

    /* Never arrives */
    Reset(AZOTH);
    nodes[0].from_enumeration = 1000;
    CHECK(Elapsed([]{ CHECK(Detect().empty()); }) < 1500);
    CHECK(writes.size() == 1);

    /* Two receivers: the channels cannot be matched, so neither is written */
    Reset(AZOTH);
    nodes.push_back({ "rx2", 2, 0xFF02, 0 });
    nodes.push_back({ "kb2", 2, 0xFF00, 0 });
    CHECK(Detect().empty());
    CHECK(writes.size() == 1);
}

static void TestDirectPackets()
{
    for(int layout = 1; layout <= 2; layout++)
    {
        Reset(AZOTH);
        wired_layout[0] = (unsigned char)layout;

        DetectedControllers found   = Detect();
        TestDevice*         device  = Access(found[0]);
        size_t              leds    = (layout == 1) ? 81 : 82;

        CHECK(device->leds.size() == leds);

        SetColors(device, 9);
        writes.clear();
        device->DeviceUpdateLEDs();

        CHECK(writes.size() == 6);

        size_t led = 0;
        for(size_t i = 0; i < writes.size(); i++)
        {
            const Packet&   data    = writes[i].data;
            size_t          count   = std::min((size_t)14, leds - led);

            CHECK(writes[i].path == "kb");
            CHECK(data[0] == 0x02 && data[1] == 0xC0 && data[2] == 0x81 && data[3] == count && data[4] == 0x00);

            for(size_t j = 0; j < 14; j++)
            {
                const unsigned char* entry = &data[5 + j * 4];
                if(j < count)
                {
                    RGBColor color = device->colors[led];
                    CHECK(entry[0] == device->leds[led].value && entry[1] == RGBGetRValue(color) && entry[2] == RGBGetGValue(color) && entry[3] == RGBGetBValue(color));
                    led++;
                }
                else
                {
                    CHECK(entry[0] == 0 && entry[1] == 0 && entry[2] == 0 && entry[3] == 0);
                }
            }
            CHECK(data[61] == 0 && data[62] == 0 && data[63] == 0);
        }
        CHECK(led == leds);
        CHECK(max_outstanding == 1);
        delete found[0];
    }
}

/*---------------------------------------------------------*\
| Hardware modes carry the dongle's bytes behind report 2   |
\*---------------------------------------------------------*/
static void TestHardwareModesMatchWired()
{
    std::vector<Packet> wired;
    trace.clear();
    wired_layout[0] = 1;

    hid_device_info info    = {};
    info.path               = (char*)"wired";
    info.product_id         = AURA_ROG_AZOTH_2_4_PID;
    RGBController* dongle   = DetectAsusAuraUSBKeyboard(&info, "Wired")[0];
    trace.clear();
    RunHardwareModes(Access(dongle), [](const std::string&){});
    delete dongle;

    for(size_t at = trace.find("W65:"); at != std::string::npos; at = trace.find("W65:", at + 1))
    {
        Packet data;
        for(int i = 0; i < 65; i++)
        {
            data.push_back((unsigned char)strtol(trace.substr(at + 4 + i * 2, 2).c_str(), nullptr, 16));
        }
        CHECK(data[64] == 0);
        data.resize(64);
        data[0] = 0x02;
        wired.push_back(data);
    }

    Reset(AZOTH);
    DetectedControllers found = Detect();
    writes.clear();
    RunHardwareModes(Access(found[0]), [](const std::string&){});
    delete found[0];

    /* The dongle also saves in Direct, the first mode */
    CHECK(wired.size() > 50 && wired[0][1] == 0x50);
    wired.erase(wired.begin());

    CHECK(writes.size() == wired.size());
    for(size_t i = 0; i < writes.size() && i < wired.size(); i++)
    {
        CHECK(writes[i].data == wired[i]);
    }
}

static void TestDirectNeverSaves()
{
    Reset(AZOTH);
    DetectedControllers found   = Detect();
    TestDevice*         device  = Access(found[0]);

    CHECK(device->modes[device->active_mode].name == "Direct");
    device->SetCustomMode();
    device->UpdateMode();
    device->UpdateLEDs();
    device->UpdateZoneLEDs(0);
    device->UpdateSingleLED(2);
    device->SaveMode();
    device->WaitForDeviceUpdate(5000);
    CHECK(Count(0x50, 0x55) == 0);

    /* Selecting a hardware mode, and leaving it, does not save either */
    device->active_mode = 1;
    device->UpdateMode();
    device->WaitForDeviceUpdate(5000);
    CHECK(Count(0x51, 0x2C) == 1);
    device->active_mode = 0;
    device->UpdateMode();
    device->UpdateLEDs();
    device->WaitForDeviceUpdate(5000);
    CHECK(Count(0x50, 0x55) == 0);

    /* An explicit save of a hardware mode is the one path left */
    device->active_mode = 1;
    device->SaveMode();
    CHECK(Count(0x50, 0x55) == 1);

    delete found[0];
    CHECK(Count(0x50, 0x55) == 1);
}

/*---------------------------------------------------------*\
| Frames sent by an SDK client through the daemon's server  |
\*---------------------------------------------------------*/
static bool SendPacket(int s, unsigned int id, const void* body, unsigned int size)
{
    NetPacketHeader header = {};
    memcpy(header.pkt_magic, "ORGB", 4);
    header.pkt_id   = id;
    header.pkt_size = size;
    return(send(s, &header, sizeof(header), 0) == (ssize_t)sizeof(header) && send(s, body, size, 0) == (ssize_t)size);
}

static void TestPacing()
{
    Reset(AZOTH);
    std::vector<RGBController*> found   = Detect();
    const int                   frames  = 60;
    const unsigned int          version = 5;
    const unsigned int          size    = 4 + 2 + 81 * 4;

    unsetenv("NEXUS_OPENRGB_AUTH_TOKEN");
    NetworkServer server;
    server.SetHost("127.0.0.1");

    /*-----------------------------------------------------*\
    | A free port: bound, read back and closed              |
    \*-----------------------------------------------------*/
    sockaddr_in address     = {};
    socklen_t   length      = sizeof(address);
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(bind(s, (sockaddr*)&address, sizeof(address)) == 0);
    CHECK(getsockname(s, (sockaddr*)&address, &length) == 0);
    close(s);

    server.SetPort(ntohs(address.sin_port));
    server.StartServer();
    server.SetControllers(found);
    for(int i = 0; i < 200 && !server.GetListening(); i++)
    {
        std::this_thread::sleep_for(milliseconds(10));
    }

    s = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(s, (sockaddr*)&address, sizeof(address)) == 0);
    CHECK(SendPacket(s, NET_PACKET_ID_REQUEST_PROTOCOL_VERSION, &version, sizeof(version)));
    std::this_thread::sleep_for(milliseconds(100));

    ack_ms          = 15;
    max_outstanding = 0;
    writes.clear();

    long long slowest = 0;
    for(int frame = 1; frame <= frames; frame++)
    {
        std::vector<unsigned char> body(size);
        body[0] = (unsigned char)(size & 0xFF);
        body[1] = (unsigned char)(size >> 8);
        body[4] = 81;
        for(int led = 0; led < 81; led++)
        {
            body[6 + led * 4] = (unsigned char)frame;
        }
        slowest = std::max(slowest, Elapsed([&]{ CHECK(SendPacket(s, NET_PACKET_ID_RGBCONTROLLER_UPDATELEDS, body.data(), size)); }));
        std::this_thread::sleep_for(milliseconds(10));
    }

    /* Sent for 0.6 s; without dropping, 60 frames take over 5 s */
    std::this_thread::sleep_for(milliseconds(800));

    {
        std::lock_guard<std::recursive_mutex> lock(stub_mutex);

        CHECK(max_outstanding == 1);
        CHECK(slowest < 50);
        CHECK(writes.size() % 6 == 0);
        CHECK(writes.size() >= 2 * 6 && writes.size() <= 20 * 6);
        for(size_t i = 0; i < writes.size(); i++)
        {
            /* No frame is mixed with another, and the last one is the newest */
            CHECK(writes[i].data[6] == writes[i - i % 6].data[6]);
        }
        CHECK(!writes.empty() && writes.back().data[6] == frames);
    }

    close(s);
    server.StopServer();
    server.SetControllers({});
    for(RGBController* controller : found) delete controller;
}

static void TestKeyboardOff()
{
    /* Off: the receiver still lists the keyboard and refuses its commands */
    Reset(AZOTH);
    keyboard_on = false;
    wired_layout[0] = 2;
    DetectedControllers found;
    CHECK(Elapsed([&]{ found = Detect(); }) < 200);
    CHECK(found.size() == 1);
    CHECK(Log(LL_WARNING).find("No layout reply") != std::string::npos);

    TestDevice* device = Access(found[0]);
    CHECK(device->leds.size() == 81);

    writes.clear();
    CHECK(Elapsed([&]{ device->DeviceUpdateLEDs(); }) < 50);
    CHECK(writes.size() == 1);

    /* Switched on: the next frame goes through without a rescan */
    keyboard_on = true;
    writes.clear();
    device->DeviceUpdateLEDs();
    CHECK(writes.size() == 6);
    delete found[0];

    /* No answer at all */
    Reset(AZOTH);
    keyboard_silent = true;
    CHECK(Elapsed([&]{ found = Detect(); }) < 1000);
    CHECK(found.size() == 1);
    device = Access(found[0]);
    writes.clear();
    device->active_mode = 1;
    CHECK(Elapsed([&]{ device->DeviceSaveMode(); }) < 1000);
    CHECK(Count(0x50, 0x55) == 0);
    CHECK(Elapsed([&]{ delete found[0]; }) < 300);
}

static int Lines(const std::string& text)
{
    return((int)std::count(text.begin(), text.end(), '\n'));
}

static bool Logged(const char* text)
{
    return(Log(LL_WARNING).find(text) != std::string::npos);
}

static size_t LEDsWritten()
{
    std::set<unsigned char> values;
    for(const Write& write : writes)
    {
        for(int i = 0; i < write.data[3]; i++)
        {
            values.insert(write.data[5 + i * 4]);
        }
    }
    return(values.size());
}

/*---------------------------------------------------------*\
| Direct packets the keyboard never acknowledges: silent,   |
| or answering in a form that is not an acknowledgement     |
\*---------------------------------------------------------*/
static void TestDirectWithoutAcks()
{
    for(int odd = 0; odd <= 1; odd++)
    {
        for(int layout = 1; layout <= 2; layout++)
        {
            Reset(AZOTH);
            wired_layout[0] = (unsigned char)layout;
            DetectedControllers found   = Detect();
            TestDevice*         device  = Access(found[0]);
            size_t              leds    = (layout == 1) ? 81 : 82;

            log_messages.clear();
            keyboard_silent = !odd;
            if(odd)
            {
                odd_ack = { 0x02, 0xC1, 0x82, 0x03, 0x04 };
            }

            /* The first frame already reaches every LED */
            writes.clear();
            CHECK(Elapsed([&]{ device->DeviceUpdateLEDs(); }) < 500);
            CHECK(writes.size() == 6);
            CHECK(LEDsWritten() == leds);

            /* Later frames are paced, also from one frame to the next */
            writes.clear();
            for(int frame = 0; frame < 5; frame++)
            {
                CHECK(Elapsed([&]{ device->DeviceUpdateLEDs(); }) < 250);
            }
            CHECK(writes.size() == 30);
            CHECK(LEDsWritten() == leds);
            for(size_t i = 1; i < writes.size(); i++)
            {
                CHECK(writes[i].time - writes[i - 1].time >= milliseconds(16));
            }

            /* The first timeout and the switch */
            CHECK(Lines(Log(LL_WARNING)) == 2);
            CHECK(Logged("C0 81 not acknowledged: timeout, last"));
            CHECK(Logged("C0 81 not acknowledged: timeout, now sending at a fixed pace"));
            CHECK(Logged(odd ? "last report 02 C1 82 03 04" : "last report 00 00 00 00 00"));

            /* Refused in this mode: the frame is dropped */
            keyboard_silent = false;
            odd_ack.clear();
            keyboard_on     = false;
            writes.clear();
            device->DeviceUpdateLEDs();
            CHECK(writes.size() == 1);

            /* Acknowledged, but later than the fixed pace: the pace stays */
            keyboard_on     = true;
            ack_ms          = 40;
            for(int frame = 0; frame < 5; frame++)
            {
                writes.clear();
                CHECK(Elapsed([&]{ device->DeviceUpdateLEDs(); }) < 200);
                CHECK(LEDsWritten() == leds);
            }

            /* In time again: back to one packet per acknowledgement, not at the first one */
            std::this_thread::sleep_for(milliseconds(50));
            ack_ms          = 2;
            device->DeviceUpdateLEDs();
            CHECK(!Logged("C0 81 acknowledged again"));
            for(int frame = 0; frame < 15; frame++)
            {
                device->DeviceUpdateLEDs();
            }
            ack_ms          = 40;
            writes.clear();
            max_outstanding = 0;
            device->DeviceUpdateLEDs();
            CHECK(writes.size() == 6);
            CHECK(max_outstanding == 1);
            CHECK(Lines(Log(LL_WARNING)) == 4);
            CHECK(Logged("C0 81 not acknowledged: refused (FF AA), last report 02 FF AA 00 00"));
            CHECK(Logged("C0 81 acknowledged again"));

            delete found[0];
        }
    }
}

/*---------------------------------------------------------*\
| Direct packets of which only some are acknowledged        |
\*---------------------------------------------------------*/
static void TestIntermittentAcks()
{
    static const int ratios[] = { 2, 3, 6, 12, -3, -6, -12 };

    for(int ratio : ratios)
    {
        Reset(AZOTH);
        DetectedControllers found   = Detect();
        TestDevice*         device  = Access(found[0]);
        const int           frames  = 20;
        long long           total   = 0;
        long long           slowest = 0;

        log_messages.clear();
        ack_every = ratio;
        for(int frame = 0; frame < 10; frame++)
        {
            device->DeviceUpdateLEDs();
        }

        for(int frame = 0; frame < frames; frame++)
        {
            writes.clear();
            long long ms = Elapsed([&]{ device->DeviceUpdateLEDs(); });
            total   += ms;
            slowest  = std::max(slowest, ms);
            CHECK(LEDsWritten() == 81);
            for(size_t i = 1; i < writes.size(); i++)
            {
                CHECK(writes[i - 1].answered || writes[i].time - writes[i - 1].time >= milliseconds(16));
            }
        }

        int warnings = Lines(Log(LL_WARNING));
        printf("%s 1 in %d: %.1f ms per frame, slowest %lld, %d warnings\n", ratio > 0 ? "acks" : "losses", abs(ratio), (double)total / frames, slowest, warnings);
        CHECK(total <= 120 * frames);
        CHECK(warnings == 2);
        delete found[0];
    }

    /* A rare single timeout: still one packet per acknowledgement */
    Reset(AZOTH);
    DetectedControllers found   = Detect();
    TestDevice*         device  = Access(found[0]);

    log_messages.clear();
    for(int i = 0; i < 6; i++)
    {
        ack_every = 1000;
        device->DeviceUpdateSingleLED(0);
        ack_every = 1;
        for(int frame = 0; frame < 5; frame++)
        {
            device->DeviceUpdateLEDs();
        }
    }
    ack_ms          = 40;
    max_outstanding = 0;
    device->DeviceUpdateLEDs();
    CHECK(max_outstanding == 1);
    CHECK(Lines(Log(LL_WARNING)) == 2);
    CHECK(!Logged("fixed pace"));
    CHECK(Logged("C0 81 not acknowledged: timeout, last"));
    CHECK(Logged("C0 81 acknowledged again"));
    delete found[0];
}

/*---------------------------------------------------------*\
| Mode failures: a new reason, and during the fixed pace    |
\*---------------------------------------------------------*/
static void TestModeFailuresLogged()
{
    Reset(AZOTH);
    DetectedControllers found   = Detect();
    TestDevice*         device  = Access(found[0]);

    device->active_mode = 1;
    log_messages.clear();
    keyboard_silent = true;
    device->DeviceUpdateMode();
    device->DeviceUpdateMode();
    keyboard_silent = false;
    keyboard_on     = false;
    device->DeviceUpdateMode();
    device->DeviceUpdateMode();
    CHECK(Lines(Log(LL_WARNING)) == 2);
    CHECK(Logged("51 2C not acknowledged: timeout, last report 00 00 00 00 00"));
    CHECK(Logged("51 2C not acknowledged: refused (FF AA), last report 02 FF AA 00 00"));
    delete found[0];

    Reset(AZOTH);
    found   = Detect();
    device  = Access(found[0]);

    log_messages.clear();
    keyboard_silent = true;
    device->DeviceUpdateLEDs();
    CHECK(Logged("fixed pace"));
    device->active_mode = 1;
    device->DeviceUpdateMode();
    CHECK(Logged("51 2C not acknowledged: timeout, last report 00 00 00 00 00"));
    CHECK(Lines(Log(LL_WARNING)) == 3);
    delete found[0];
}

/*---------------------------------------------------------*\
| Refused and failed writes drop the frame, one line each   |
| way however many frames follow                            |
\*---------------------------------------------------------*/
static void TestDirectFailuresAndRecovery()
{
    for(int refused = 0; refused <= 1; refused++)
    {
        Reset(AZOTH);
        DetectedControllers found   = Detect();
        TestDevice*         device  = Access(found[0]);

        log_messages.clear();
        write_fails = !refused;
        keyboard_on = !refused;
        writes.clear();
        for(int frame = 0; frame < 20; frame++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(writes.size() == 20);
        CHECK(Lines(Log(LL_WARNING)) == 1);
        CHECK(Logged(refused ? "C0 81 not acknowledged: refused (FF AA), last report 02 FF AA 00 00" : "C0 81 not acknowledged: write error"));

        write_fails = false;
        keyboard_on = true;
        writes.clear();
        for(int frame = 0; frame < 5; frame++)
        {
            device->DeviceUpdateLEDs();
        }
        CHECK(writes.size() == 30);
        CHECK(Lines(Log(LL_WARNING)) == 2);
        CHECK(Logged("C0 81 acknowledged again"));

        /* A link that keeps coming and going does not fill the log */
        for(int frame = 0; frame < 20; frame++)
        {
            keyboard_on = (frame & 1);
            device->DeviceUpdateLEDs();
        }
        CHECK(Lines(Log(LL_WARNING)) <= 4);
        delete found[0];
    }
}

/*---------------------------------------------------------*\
| A mode that was not acknowledged is not saved             |
\*---------------------------------------------------------*/
static void TestFailedModeNotSaved()
{
    for(int failure = 0; failure < 3; failure++)
    {
        Reset(AZOTH);
        DetectedControllers found   = Detect();
        TestDevice*         device  = Access(found[0]);

        keyboard_on     = (failure != 0);
        keyboard_silent = (failure == 1);
        write_fails     = (failure == 2);

        for(size_t m = 1; m < device->modes.size(); m++)
        {
            device->active_mode = (int)m;
            device->DeviceSaveMode();
        }
        CHECK(Count(0x51, 0x2C) > 0);
        CHECK(Count(0x50, 0x55) == 0);

        keyboard_on     = true;
        keyboard_silent = false;
        write_fails     = false;
        device->DeviceSaveMode();
        CHECK(Count(0x50, 0x55) == 1);
        delete found[0];
    }

    /* Only the first packet of each mode is refused, some have several */
    Reset(AZOTH);
    DetectedControllers found   = Detect();
    TestDevice*         device  = Access(found[0]);
    size_t              longest = 0;

    for(size_t m = 1; m < device->modes.size(); m++)
    {
        writes.clear();
        refuse_next         = 1;
        device->active_mode = (int)m;
        device->DeviceSaveMode();
        longest             = std::max(longest, writes.size());
        CHECK(Count(0x50, 0x55) == 0);
    }
    CHECK(longest > 1);
    delete found[0];
}

#endif

int main(int argc, char** argv)
{
    if(argc > 1 && strcmp(argv[1], "--record") == 0)
    {
        for(const std::string& line : RecordWired())
        {
            printf("%s\n", line.c_str());
        }
        return(0);
    }

    TestWiredUnchanged();

#ifndef WIRED_ONLY
    LogManager::get()->RegisterLogManagerCallback(&LogCallback, nullptr);

    TestIdentityParsing();
    TestNothingSentBeforeIdentity();
    TestKeyboardChannelLookup();
    TestDirectPackets();
    TestHardwareModesMatchWired();
    TestDirectNeverSaves();
    TestPacing();
    TestKeyboardOff();
    TestDirectWithoutAcks();
    TestIntermittentAcks();
    TestDirectFailuresAndRecovery();
    TestModeFailuresLogged();
    TestFailedModeNotSaved();

    if(forbidden != nullptr)
    {
        printf("FAIL receiver traffic: %s\n", forbidden);
        failures++;
    }
#endif

    printf(failures == 0 ? "All tests passed\n" : "%d failure(s)\n", failures);

    return(failures == 0 ? 0 : 1);
}
