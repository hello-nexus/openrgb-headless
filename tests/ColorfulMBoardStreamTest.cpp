/*---------------------------------------------------------*\
| ColorfulMBoardStreamTest.cpp                              |
|                                                           |
|   Checks the Colorful ARGB device against a simulated     |
|   board: one detector takes interface 1 of USB 2F4C:1013  |
|   and nothing else, the LampArray side gets no device,    |
|   each header zone lands at its stream offset, resizes    |
|   hold and black out LEDs past the size, only the         |
|   recorded packets are written, sleep pauses and wake     |
|   resumes, and any surprise ends writes.                  |
|                                                           |
|   Build from the repository root after a normal build:    |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/ColorfulMBoardStreamTest.cpp                  |
|       and the .cpp files of ColorfulMBoardController,     |
|       HIDLampArrayController, RGBController,              |
|       RGBControllerKeyNames and StringUtils               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "ColorfulMBoardOwner.h"
#include "ColorfulMBoardStreamController.h"
#include "DetectionManager.h"
#include "RGBController_ColorfulMBoardStream.h"
#include "LogManager.h"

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

#define ARGB_DETECTOR   "Colorful ARGB"
#define LAMP_GENERIC    "HID LampArray Device"

static std::vector<HIDDeviceDetectorBlock>& Detectors()
{
    static std::vector<HIDDeviceDetectorBlock> detectors;
    return(detectors);
}

DetectionManager* DetectionManager::get()
{
    alignas(DetectionManager) static unsigned char storage[sizeof(DetectionManager)];
    return(reinterpret_cast<DetectionManager*>(storage));
}

void DetectionManager::RegisterHIDDeviceDetector(std::string name, HIDDeviceDetectorFunction detector, int vid, int pid, int interface, int usage_page, int usage, bool enabled_by_default, int bus)
{
    HIDDeviceDetectorBlock block;

    block.name                  = name;
    block.function              = detector;
    block.vid                   = vid;
    block.pid                   = pid;
    block.interface             = interface;
    block.usage_page            = usage_page;
    block.usage                 = usage;
    block.enabled_by_default    = enabled_by_default;
    block.bus                   = bus;

    Detectors().push_back(block);
}

static HIDDeviceDetectorBlock* Find(const char* name)
{
    for(HIDDeviceDetectorBlock& block : Detectors())
    {
        if(block.name == name)
        {
            return(&block);
        }
    }

    return(nullptr);
}

/*---------------------------------------------------------*\
| Log capture                                               |
\*---------------------------------------------------------*/
static std::mutex   sim_mutex;
static std::string  log_text;

LogManager::LogManager()    {}
LogManager::~LogManager()   {}

LogManager* LogManager::get()
{
    static LogManager manager;
    return(&manager);
}

void LogManager::LogEntry(const char* /*filename*/, int /*line*/, unsigned int level, const char* fmt, ...)
{
    char    text[4096];
    va_list args;

    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    if(level <= LL_WARNING)
    {
        std::lock_guard<std::mutex> lock(sim_mutex);
        log_text += std::string(text) + "\n";
    }
}

static bool Logged(const char* text)
{
    std::lock_guard<std::mutex> lock(sim_mutex);
    return(log_text.find(text) != std::string::npos);
}

/*---------------------------------------------------------*\
| Simulated board                                           |
\*---------------------------------------------------------*/
struct hid_device_
{
    int interface;
};

struct Event
{
    int                                     interface;
    std::vector<unsigned char>              data;
    std::chrono::steady_clock::time_point   time;
};

static hid_device_          stream_side = { 1 };
static std::vector<Event>   events;
static int                  stream_writes;
static int                  fail_stream_write;
static int                  input_after_write;
static bool                 input_at_start;
static const wchar_t*       product;
static int                  other_calls;

static const unsigned char stream_descriptor[] =
{
    0x06, 0x01, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x95, 0x40, 0x75, 0x08, 0x91, 0x02, 0xC0,
};

extern "C"
{
hid_device* HID_API_CALL hid_open_path(const char* path)                                            { return(strcmp(path, "stream") == 0 ? &stream_side : nullptr); }
void HID_API_CALL hid_close(hid_device* /*dev*/)                                                    {}
const wchar_t* HID_API_CALL hid_error(hid_device* /*dev*/)                                          { return(L"simulated"); }
int HID_API_CALL hid_get_product_string(hid_device* /*dev*/, wchar_t* text, size_t /*len*/)         { wcscpy(text, product); return(0); }
int HID_API_CALL hid_get_manufacturer_string(hid_device* /*dev*/, wchar_t* text, size_t /*len*/)    { wcscpy(text, L"COLORFUL"); return(0); }
int HID_API_CALL hid_get_serial_number_string(hid_device* /*dev*/, wchar_t* text, size_t /*len*/)   { wcscpy(text, L"SER1"); return(0); }

int HID_API_CALL hid_get_report_descriptor(hid_device* /*dev*/, unsigned char* buf, size_t /*len*/)
{
    memcpy(buf, stream_descriptor, sizeof(stream_descriptor));
    return(sizeof(stream_descriptor));
}

int HID_API_CALL hid_read_timeout(hid_device* dev, unsigned char* data, size_t /*length*/, int /*milliseconds*/)
{
    std::lock_guard<std::mutex> lock(sim_mutex);

    CHECK(dev->interface == 1);

    if(input_at_start || (input_after_write > 0 && stream_writes >= input_after_write))
    {
        data[0] = 0x5A;
        return(64);
    }

    return(0);
}

int HID_API_CALL hid_write(hid_device* dev, const unsigned char* data, size_t length)
{
    std::lock_guard<std::mutex> lock(sim_mutex);

    stream_writes++;

    if(fail_stream_write > 0 && stream_writes >= fail_stream_write)
    {
        return(-1);
    }

    events.push_back({ dev->interface, std::vector<unsigned char>(data, data + length), std::chrono::steady_clock::now() });
    return((int)length);
}

int HID_API_CALL hid_get_feature_report(hid_device* /*dev*/, unsigned char* /*data*/, size_t /*length*/)
{
    std::lock_guard<std::mutex> lock(sim_mutex);
    other_calls++;
    return(-1);
}

int HID_API_CALL hid_send_feature_report(hid_device* /*dev*/, const unsigned char* /*data*/, size_t /*length*/)
{
    std::lock_guard<std::mutex> lock(sim_mutex);
    other_calls++;
    return(-1);
}
}

static void Reset()
{
    std::lock_guard<std::mutex> lock(sim_mutex);

    events.clear();
    log_text.clear();
    stream_writes       = 0;
    fail_stream_write   = 0;
    input_after_write   = 0;
    input_at_start      = false;
    ColorfulMBoardOwner::get().UnblockStream();
    product             = L"Colorful MBoard";
}

static std::vector<Event> Events()
{
    std::lock_guard<std::mutex> lock(sim_mutex);
    return(events);
}

static bool WaitFor(bool (*condition)())
{
    for(int tries = 0; tries < 500; tries++)
    {
        if(condition())
        {
            return(true);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return(false);
}

static RGBController* Detect(const char* name, const char* path)
{
    hid_device_info info = {};
    std::string     text = path;

    info.path = &text[0];

    DetectedControllers controllers = Find(name)->function(&info, name);

    return(controllers.empty() ? nullptr : controllers[0]);
}

/*---------------------------------------------------------*\
| Every write to interface 1 is a recorded packet, in the   |
| recorded order, in whole frames, with the frame pause     |
| between a commit and the next frame                       |
\*---------------------------------------------------------*/
static void CheckStream(const std::vector<Event>& list, bool whole_frames)
{
    int                                     position    = 0;
    std::chrono::steady_clock::time_point   commit;

    for(const Event& event : list)
    {
        if(event.interface != 1)
        {
            continue;
        }

        const std::vector<unsigned char>& data = event.data;

        CHECK(data.size() == 65);
        CHECK(data[0] == 0x00 && data[1] == 0x01 && data[2] == 0x00 && data[3] == 0x88);
        CHECK(data[4] == ((position == 16) ? 0xFF : position));

        if(position == 0 && commit.time_since_epoch().count() != 0)
        {
            CHECK(event.time - commit >= std::chrono::milliseconds(COLORFUL_STREAM_FRAME_PAUSE_MS - 1));
        }

        if(position == 16)
        {
            commit = event.time;
        }

        for(int byte = (position == 16) ? 5 : ((position == 15) ? 47 : 65); byte < 65; byte++)
        {
            CHECK(data[byte] == 0);
        }

        position = (position + 1) % 17;
    }

    CHECK(!whole_frames || position == 0);
    CHECK(other_calls == 0);
}

static int StreamWrites()
{
    std::lock_guard<std::mutex> lock(sim_mutex);
    return(stream_writes);
}

static bool WaitForWrites(int writes)
{
    for(int tries = 0; tries < 500; tries++)
    {
        if(StreamWrites() >= writes)
        {
            return(true);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return(false);
}

/*---------------------------------------------------------*\
| The color of one LED in a frame that starts at start      |
\*---------------------------------------------------------*/
static RGBColor LEDColor(const std::vector<Event>& list, std::size_t start, int led)
{
    const unsigned char* color = &list[start + (led / 20)].data[5 + ((led % 20) * 3)];

    return(ToRGBColor(color[0], color[1], color[2]));
}

static RGBController* DetectARGB()
{
    return(Detect(ARGB_DETECTOR, "stream"));
}

/*---------------------------------------------------------*\
| Start of the last whole frame on the wire                 |
\*---------------------------------------------------------*/
static std::size_t LastFrame(const std::vector<Event>& list)
{
    return(((list.size() / 17) - 1) * 17);
}

static void SetSizes(RGBController* argb, unsigned int size_1, unsigned int size_2, unsigned int size_3)
{
    argb->ResizeZone(0, size_1);
    argb->ResizeZone(1, size_2);
    argb->ResizeZone(2, size_3);
}

/*---------------------------------------------------------*\
| One color per header, so each LED on the wire names the   |
| zone it came from                                         |
\*---------------------------------------------------------*/
static const RGBColor zone_colors[] = { ToRGBColor(0x10, 0x00, 0x00), ToRGBColor(0x00, 0x20, 0x00), ToRGBColor(0x00, 0x00, 0x30) };

static void ColorZones(RGBController* argb)
{
    for(unsigned int zone = 0; zone < argb->GetZoneCount(); zone++)
    {
        for(unsigned int led = 0; led < argb->GetZoneLEDsCount(zone); led++)
        {
            argb->SetZoneColor(zone, led, zone_colors[zone]);
        }
    }
}

/*---------------------------------------------------------*\
| Each header's first size LEDs carry its zone's color,     |
| every other stream LED is black                           |
\*---------------------------------------------------------*/
static void CheckLayout(const std::vector<Event>& list, std::size_t start, const unsigned int sizes[3])
{
    for(int led = 0; led < COLORFUL_STREAM_LEDS; led++)
    {
        RGBColor expected = 0;

        for(unsigned int zone = 0; zone < 3; zone++)
        {
            if(led >= (int)colorful_headers[zone].first_led && led < (int)(colorful_headers[zone].first_led + sizes[zone]))
            {
                expected = zone_colors[zone];
            }
        }

        if(LEDColor(list, start, led) != expected)
        {
            printf("  LED %d is %06X, expected %06X\n", led, LEDColor(list, start, led), expected);
        }

        CHECK(LEDColor(list, start, led) == expected);
    }
}

static void TestOneDetector()
{
    int found = 0;

    for(const HIDDeviceDetectorBlock& block : Detectors())
    {
        if(block.vid != 0x2F4C)
        {
            continue;
        }

        found++;
        CHECK(block.name == ARGB_DETECTOR);
        CHECK(block.pid == 0x1013 && block.interface == 1 && block.usage_page == 0xFF01 && block.usage == 0x01);
        CHECK(block.enabled_by_default);
    }

    CHECK(found == 1);
}

/*---------------------------------------------------------*\
| The board's LampArray collection has no detector of its   |
| own, only the generic one, which Nexus always holds off   |
\*---------------------------------------------------------*/
static void TestNoLampArrayDevice()
{
    CHECK(Detectors().size() == 2);
    CHECK(Find("Colorful MBoard LampArray") == nullptr);

    HIDDeviceDetectorBlock* generic = Find(LAMP_GENERIC);

    CHECK(generic != nullptr && generic->vid == HID_VID_ANY && generic->usage_page == 0x59);

    for(const HIDDeviceDetectorBlock& block : Detectors())
    {
        CHECK(!(block.vid == 0x2F4C && block.usage_page == 0x59));
    }
}

static void TestNothingWrittenOnSurpriseAtStart()
{
    Reset();
    product = L"Another board";
    CHECK(DetectARGB() == nullptr);
    CHECK(Events().empty());

    Reset();
    input_at_start = true;

    RGBController* argb = DetectARGB();

    SetSizes(argb, 10, 10, 10);
    argb->UpdateLEDs();
    CHECK(WaitFor([]() { return(Logged("bytes before the first write")); }));
    delete argb;
    CHECK(stream_writes == 0);
}

static void TestHeaderZones()
{
    CHECK(sizeof(colorful_headers) / sizeof(colorful_headers[0]) == 3);
    CHECK(colorful_headers[0].first_led == 0 && colorful_headers[1].first_led == 60 && colorful_headers[2].first_led == 120);

    for(const ColorfulHeader& header : colorful_headers)
    {
        CHECK(header.first_led + COLORFUL_HEADER_MAX_LEDS <= COLORFUL_STREAM_LEDS);
    }

    Reset();

    RGBController* argb = DetectARGB();

    CHECK(argb->GetName() == "Colorful ARGB");
    CHECK(argb->GetDeviceType() == DEVICE_TYPE_MOTHERBOARD);
    CHECK(argb->GetSerial().empty());
    CHECK(argb->GetZoneCount() == 3);
    CHECK(argb->GetLEDCount() == 0);

    const char* names[] = { "ARGB 1", "ARGB 2", "ARGB 3" };

    for(unsigned int zone = 0; zone < 3; zone++)
    {
        CHECK(argb->GetZoneName(zone) == names[zone]);
        CHECK(argb->GetZoneType(zone) == ZONE_TYPE_LINEAR);
        CHECK(argb->GetZoneLEDsMin(zone) == 0);
        CHECK(argb->GetZoneLEDsMax(zone) == 60);
        CHECK(argb->GetZoneLEDsCount(zone) == 0);
        CHECK((argb->GetZoneFlags(zone) & ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE) != 0);
    }

    /*-----------------------------------------------------*\
    | Sizing a zone writes nothing until the first update   |
    \*-----------------------------------------------------*/
    SetSizes(argb, 5, 5, 5);
    CHECK(argb->GetLEDCount() == 15);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(Events().empty());

    delete argb;
    CHECK(Events().empty());
}

/*---------------------------------------------------------*\
| Each zone lands at its header's offset, LEDs past a       |
| zone's size and past the last header are black            |
\*---------------------------------------------------------*/
static void TestZoneOffsetsAndBlackPastSize()
{
    Reset();

    RGBController* argb = DetectARGB();

    SetSizes(argb, 10, 20, 40);
    ColorZones(argb);
    argb->UpdateLEDs();
    CHECK(WaitForWrites(34));
    delete argb;

    std::vector<Event>  list        = Events();
    const unsigned int  sizes[3]    = { 10, 20, 40 };

    CheckStream(list, true);

    for(std::size_t start = 0; start + 17 <= list.size(); start += 17)
    {
        CheckLayout(list, start, sizes);
    }

    CHECK(LEDColor(list, 0, 0) == zone_colors[0] && LEDColor(list, 0, 9) == zone_colors[0] && LEDColor(list, 0, 10) == 0);
    CHECK(LEDColor(list, 0, 60) == zone_colors[1] && LEDColor(list, 0, 79) == zone_colors[1] && LEDColor(list, 0, 80) == 0);
    CHECK(LEDColor(list, 0, 120) == zone_colors[2] && LEDColor(list, 0, 159) == zone_colors[2] && LEDColor(list, 0, 160) == 0);

    /*-----------------------------------------------------*\
    | Packet bytes: LED 60 is packet 3 slot 0, LED 120 is   |
    | packet 6 slot 0, both R, G, B in byte order           |
    \*-----------------------------------------------------*/
    CHECK(list[0].data[4] == 0x00 && list[0].data[5] == 0x10 && list[0].data[6] == 0x00 && list[0].data[7] == 0x00);
    CHECK(list[3].data[4] == 0x03 && list[3].data[5] == 0x00 && list[3].data[6] == 0x20 && list[3].data[7] == 0x00);
    CHECK(list[6].data[4] == 0x06 && list[6].data[5] == 0x00 && list[6].data[6] == 0x00 && list[6].data[7] == 0x30);
    CHECK(list[16].data[4] == 0xFF);
    CHECK(Logged("check ok: silent for 300 ms before the first write"));
}

/*---------------------------------------------------------*\
| A resize holds at 0 to 60 LEDs, a shrink blacks out the   |
| LEDs it drops in the next frame, a grow lights the new    |
| ones once Nexus colors them                               |
\*---------------------------------------------------------*/
static void TestResize()
{
    Reset();

    RGBController* argb = DetectARGB();

    SetSizes(argb, 60, 60, 60);
    ColorZones(argb);
    argb->UpdateLEDs();
    CHECK(WaitForWrites(34));

    const unsigned int full[3] = { 60, 60, 60 };

    CheckLayout(Events(), 0, full);

    /*-----------------------------------------------------*\
    | A shrink with no new colors from Nexus: the kept LEDs |
    | keep their colors, the dropped ones go black          |
    \*-----------------------------------------------------*/
    argb->ResizeZone(0, 3);
    argb->ResizeZone(2, 0);
    CHECK(argb->GetZoneLEDsCount(0) == 3 && argb->GetZoneLEDsCount(2) == 0);
    CHECK(argb->GetZoneColor(0, 2) == zone_colors[0] && argb->GetZoneColor(1, 59) == zone_colors[1]);

    int writes = StreamWrites();

    CHECK(WaitForWrites(writes + 51));

    std::vector<Event>  list        = Events();
    const unsigned int  shrunk[3]   = { 3, 60, 0 };

    CheckStream(list, false);
    CheckLayout(list, LastFrame(list), shrunk);

    /*-----------------------------------------------------*\
    | A grow adds black LEDs until Nexus colors them        |
    \*-----------------------------------------------------*/
    argb->ResizeZone(2, 30);
    writes = StreamWrites();
    CHECK(WaitForWrites(writes + 51));
    list = Events();
    CheckLayout(list, LastFrame(list), shrunk);

    ColorZones(argb);
    argb->UpdateLEDs();
    writes = StreamWrites();
    CHECK(WaitForWrites(writes + 51));
    list = Events();

    const unsigned int grown[3] = { 3, 60, 30 };

    CheckLayout(list, LastFrame(list), grown);

    /*-----------------------------------------------------*\
    | A size past the header is kept as set, so Nexus sees  |
    | its own count, but only the header's LEDs are sent    |
    \*-----------------------------------------------------*/
    argb->ResizeZone(1, 200);
    argb->ResizeZone(0, 5000);
    argb->ResizeZone(2, 0);
    CHECK(argb->GetZoneLEDsCount(1) == 200 && argb->GetZoneLEDsCount(0) == 1024);
    ColorZones(argb);
    argb->UpdateLEDs();
    writes = StreamWrites();
    CHECK(WaitForWrites(writes + 51));
    list = Events();

    const unsigned int capped[3] = { 60, 60, 0 };

    CheckLayout(list, LastFrame(list), capped);

    argb->ResizeZone(2, 100);
    ColorZones(argb);
    argb->UpdateLEDs();
    writes = StreamWrites();
    CHECK(WaitForWrites(writes + 51));
    delete argb;

    list = Events();

    CheckStream(list, true);
    CheckLayout(list, LastFrame(list), full);
}

static void TestSurpriseEndsAllWrites(bool write_error)
{
    Reset();

    if(write_error)
    {
        fail_stream_write = 20;
    }
    else
    {
        input_after_write = 17;
    }

    RGBController* argb = DetectARGB();

    SetSizes(argb, 60, 60, 60);
    argb->UpdateLEDs();
    CHECK(WaitFor([]() { return(Logged("STOPPED, nothing more is written to the board")); }));

    std::size_t count = Events().size();

    argb->UpdateLEDs();
    argb->WaitForDeviceUpdate();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(Events().size() == count);
    CheckStream(Events(), false);

    /*-----------------------------------------------------*\
    | A new detection does not start it again               |
    \*-----------------------------------------------------*/
    delete argb;

    int writes          = stream_writes;
    fail_stream_write   = 0;
    input_after_write   = 0;
    argb                = DetectARGB();
    argb->UpdateLEDs();
    CHECK(WaitFor([]() { return(Logged("not started: it stopped earlier")); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(stream_writes == writes);

    delete argb;
}

/*---------------------------------------------------------*\
| Sleep ends the stream after a whole frame, with no error, |
| and wake starts it again after the same silence check     |
\*---------------------------------------------------------*/
static void TestSleepPausesAndWakeResumes()
{
    Reset();

    RGBController* argb = DetectARGB();

    SetSizes(argb, 60, 60, 60);
    argb->SetAllColors(ToRGBColor(0x40, 0x50, 0x60));
    argb->UpdateLEDs();
    CHECK(WaitForWrites(40));

    /*-----------------------------------------------------*\
    | The blank Nexus pushes right before sleep reaches the |
    | board before the pause                                |
    \*-----------------------------------------------------*/
    argb->SetAllColors(0);
    argb->UpdateLEDs();
    argb->WaitForDeviceUpdate();

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    ColorfulMBoardOwner::get().SystemSleeping(true);

    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(500));
    CHECK(Logged("paused for sleep after"));

    int writes = StreamWrites();

    CHECK(writes % 17 == 0);

    std::vector<Event> list = Events();

    for(int led = 0; led < COLORFUL_STREAM_LEDS; led++)
    {
        CHECK(LEDColor(list, LastFrame(list), led) == 0);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(StreamWrites() == writes);
    CHECK(!Logged("STOPPED"));

    /*-----------------------------------------------------*\
    | Colors set while asleep are sent after wake, not      |
    | before                                                |
    \*-----------------------------------------------------*/
    argb->SetAllColors(ToRGBColor(0x01, 0x02, 0x03));
    argb->UpdateLEDs();
    argb->WaitForDeviceUpdate();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(StreamWrites() == writes);

    ColorfulMBoardOwner::get().SystemSleeping(false);
    CHECK(WaitForWrites(writes + 34));
    CHECK(Logged("awake, starting again"));
    CHECK(Logged("check ok: silent for 300 ms after wake"));
    CHECK(!Logged("STOPPED"));

    list = Events();

    CheckStream(list, false);
    CHECK(list[writes].data[4] == 0x00 && list[writes].data[5] == 0x01 && list[writes].data[6] == 0x02 && list[writes].data[7] == 0x03);

    /*-----------------------------------------------------*\
    | A stream that keeps getting colors still pauses after |
    | one more frame                                        |
    \*-----------------------------------------------------*/
    {
        std::atomic<bool>       pushing(true);
        std::thread             pusher([&]()
        {
            unsigned char value = 0;

            while(pushing)
            {
                argb->SetAllColors(ToRGBColor(value++, 0, 0));
                argb->UpdateLEDs();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        {
            std::lock_guard<std::mutex> lock(sim_mutex);
            log_text.clear();
        }

        int before = StreamWrites();

        ColorfulMBoardOwner::get().SystemSleeping(true);
        CHECK(Logged("paused for sleep after"));
        writes = StreamWrites();
        CHECK(writes - before <= 34);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(StreamWrites() == writes);
        CHECK(writes % 17 == 0);
        pushing = false;
        pusher.join();
        argb->WaitForDeviceUpdate();
        ColorfulMBoardOwner::get().SystemSleeping(false);
        CHECK(WaitForWrites(writes + 17));
    }

    /*-----------------------------------------------------*\
    | Every sleep gets its frame for the newest colors      |
    \*-----------------------------------------------------*/
    argb->SetAllColors(ToRGBColor(0x07, 0x08, 0x09));
    argb->UpdateLEDs();
    argb->WaitForDeviceUpdate();
    ColorfulMBoardOwner::get().SystemSleeping(true);
    list = Events();
    CHECK(list.size() % 17 == 0);
    CHECK(LEDColor(list, LastFrame(list), 0) == ToRGBColor(0x07, 0x08, 0x09) && LEDColor(list, LastFrame(list), 179) == ToRGBColor(0x07, 0x08, 0x09) && LEDColor(list, LastFrame(list), 180) == 0);
    CheckStream(list, true);
    ColorfulMBoardOwner::get().SystemSleeping(false);
    CHECK(WaitForWrites((int)list.size() + 17));

    /*-----------------------------------------------------*\
    | A reply after wake still stops it for good            |
    \*-----------------------------------------------------*/
    ColorfulMBoardOwner::get().SystemSleeping(true);
    {
        std::lock_guard<std::mutex> lock(sim_mutex);
        input_at_start = true;
    }
    ColorfulMBoardOwner::get().SystemSleeping(false);
    CHECK(WaitFor([]() { return(Logged("bytes after wake")); }));
    CHECK(Logged("STOPPED, nothing more is written to the board"));

    delete argb;

    /*-----------------------------------------------------*\
    | A never started stream does not hold sleep            |
    \*-----------------------------------------------------*/
    Reset();
    argb    = DetectARGB();
    SetSizes(argb, 60, 60, 60);
    start   = std::chrono::steady_clock::now();
    ColorfulMBoardOwner::get().SystemSleeping(true);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100));

    /*-----------------------------------------------------*\
    | Turned on while asleep: nothing until wake            |
    \*-----------------------------------------------------*/
    argb->SetAllColors(ToRGBColor(0x0A, 0x0B, 0x0C));
    argb->UpdateLEDs();
    argb->WaitForDeviceUpdate();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(StreamWrites() == 0);
    ColorfulMBoardOwner::get().SystemSleeping(false);
    CHECK(WaitForWrites(17));
    CHECK(Events()[0].data[5] == 0x0A && Events()[0].data[6] == 0x0B && Events()[0].data[7] == 0x0C);

    /*-----------------------------------------------------*\
    | Turned off while asleep                               |
    \*-----------------------------------------------------*/
    ColorfulMBoardOwner::get().SystemSleeping(true);
    delete argb;
    ColorfulMBoardOwner::get().SystemSleeping(false);
    CHECK(StreamWrites() % 17 == 0);
    CheckStream(Events(), true);
}

int main()
{
    TestOneDetector();
    TestNoLampArrayDevice();
    TestNothingWrittenOnSurpriseAtStart();
    TestHeaderZones();
    TestZoneOffsetsAndBlackPastSize();
    TestResize();
    TestSurpriseEndsAllWrites(true);
    TestSurpriseEndsAllWrites(false);
    TestSleepPausesAndWakeResumes();

    printf("%s\n", failures == 0 ? "PASS" : "FAILED");

    return(failures == 0 ? 0 : 1);
}
