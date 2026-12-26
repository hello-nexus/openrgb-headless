/*---------------------------------------------------------*\
| ColorfulLampArrayTest.cpp                                 |
|                                                           |
|   Checks that the enabled HID LampArray detector takes    |
|   USB 2F4C:1013 usage 0059:0001 and nothing else, and     |
|   the driver against a simulated board: what it reads,    |
|   what it writes, and the hand-back to autonomous mode.   |
|   hidapi and the detector registration are faked here.    |
|                                                           |
|   Build from the repository root after a normal build:    |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/ColorfulLampArrayTest.cpp                     |
|       HIDLampArrayController.o                            |
|       HIDLampArrayControllerDetect.o                      |
|       RGBController_HIDLampArray.o RGBController.o        |
|       RGBControllerKeyNames.o StringUtils.o               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "DetectionManager.h"
#include "HIDLampArrayController.h"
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

#define COLORFUL_VID        0x2F4C
#define COLORFUL_PID        0x1013
#define GENERIC_DETECTOR    "HID LampArray Device"
#define FEATURE_LENGTH      51
#define LAMP_COUNT          314

/*---------------------------------------------------------*\
| Registration capture                                      |
\*---------------------------------------------------------*/
static std::vector<HIDDeviceDetectorBlock>& Detectors()
{
    static std::vector<HIDDeviceDetectorBlock> detectors;
    return(detectors);
}

static HIDDeviceReleaseFunction& Releaser()
{
    static HIDDeviceReleaseFunction releaser;
    return(releaser);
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

void DetectionManager::RegisterHIDDeviceReleaser(HIDDeviceDetectorPointer /*detector*/, HIDDeviceReleaseFunction releaser)
{
    Releaser() = releaser;
}

/*---------------------------------------------------------*\
| The match DetectionManager.cpp runs                       |
\*---------------------------------------------------------*/
static bool Takes(const HIDDeviceDetectorBlock& block, int vid, int pid, int interface, int usage_page, int usage)
{
    return((block.vid        == HID_VID_ANY         || block.vid        == vid)
        && (block.pid        == HID_PID_ANY         || block.pid        == pid)
        && (block.interface  == HID_INTERFACE_ANY   || block.interface  == interface)
        && (block.usage_page == HID_USAGE_PAGE_ANY  || block.usage_page == usage_page)
        && (block.usage      == HID_USAGE_ANY       || block.usage      == usage));
}

/*---------------------------------------------------------*\
| Log capture                                               |
\*---------------------------------------------------------*/
static std::string log_text;

LogManager::LogManager()    {}
LogManager::~LogManager()   {}

LogManager* LogManager::get()
{
    static LogManager manager;
    return(&manager);
}

void LogManager::LogEntry(const char* /*filename*/, int /*line*/, unsigned int level, const char* fmt, ...)
{
    char    text[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    /*-----------------------------------------------------*\
    | What --loglevel warning keeps                         |
    \*-----------------------------------------------------*/
    if(level <= LL_WARNING)
    {
        log_text += std::string(text) + "\n";
    }
}

static bool Logged(const char* text)
{
    return(log_text.find(text) != std::string::npos);
}

/*---------------------------------------------------------*\
| Simulated board                                           |
\*---------------------------------------------------------*/
struct hid_device_
{
    int unused;
};

static hid_device_                              board;
static std::vector<std::vector<unsigned char>>  writes;
static unsigned short                           next_lamp;
static bool                                     fail_writes;
static bool                                     scattered;
static bool                                     closed;

/*---------------------------------------------------------*\
| Usage page 0x59, LampArray collection, then one logical   |
| collection per report: usage, collection, report ID       |
\*---------------------------------------------------------*/
static const unsigned char descriptor[] =
{
    0x05, 0x59, 0x09, 0x01, 0xA1, 0x01,
    0x09, 0x02, 0xA1, 0x02, 0x85, 0x01, 0xC0,
    0x09, 0x20, 0xA1, 0x02, 0x85, 0x02, 0xC0,
    0x09, 0x22, 0xA1, 0x02, 0x85, 0x03, 0xC0,
    0x09, 0x50, 0xA1, 0x02, 0x85, 0x04, 0xC0,
    0x09, 0x60, 0xA1, 0x02, 0x85, 0x05, 0xC0,
    0x09, 0x70, 0xA1, 0x02, 0x85, 0x06, 0xC0,
    0xC0,
};

extern "C"
{
hid_device* HID_API_CALL hid_open_path(const char* /*path*/)                                        { return(&board); }
void HID_API_CALL hid_close(hid_device* /*dev*/)                                                    { closed = true; }
const wchar_t* HID_API_CALL hid_error(hid_device* /*dev*/)                                          { return(L"simulated \x8BBE"); }
int HID_API_CALL hid_get_product_string(hid_device* /*dev*/, wchar_t* text, size_t /*len*/)         { wcscpy(text, L"Colorful MBoard"); return(0); }
int HID_API_CALL hid_get_manufacturer_string(hid_device* /*dev*/, wchar_t* text, size_t /*len*/)    { wcscpy(text, L"COLORFUL"); return(0); }
int HID_API_CALL hid_get_serial_number_string(hid_device* /*dev*/, wchar_t* /*text*/, size_t /*len*/) { return(-1); }

int HID_API_CALL hid_get_report_descriptor(hid_device* /*dev*/, unsigned char* buf, size_t /*len*/)
{
    memcpy(buf, descriptor, sizeof(descriptor));
    return(sizeof(descriptor));
}

int HID_API_CALL hid_get_feature_report(hid_device* /*dev*/, unsigned char* data, size_t length)
{
    if(length < FEATURE_LENGTH)
    {
        return(-1);
    }

    if(data[0] == 1)
    {
        LampArrayAttributes attributes = { LAMP_COUNT, 300000, 200000, 1000, HID_LAMPARRAY_KIND_CHASSIS, 33000 };
        memcpy(&data[1], &attributes, sizeof(attributes));
        return(FEATURE_LENGTH);
    }

    if(data[0] == 3)
    {
        LampAttributes lamp = {};

        lamp.LampId                 = next_lamp;
        lamp.PositionXInMicrometers = scattered ? next_lamp * 100 : (next_lamp % 60) * 1000;
        lamp.PositionYInMicrometers = scattered ? next_lamp * 100 : (next_lamp / 60) * 1000;
        lamp.LampPurposes           = 2;
        lamp.IsProgrammable         = 1;
        memcpy(&data[1], &lamp, sizeof(lamp));
        return(FEATURE_LENGTH);
    }

    return(-1);
}

int HID_API_CALL hid_send_feature_report(hid_device* /*dev*/, const unsigned char* data, size_t length)
{
    if(fail_writes)
    {
        return(-1);
    }

    writes.push_back(std::vector<unsigned char>(data, data + length));

    if(data[0] == 2)
    {
        next_lamp = (unsigned short)(data[1] | (data[2] << 8));
    }

    return((int)length);
}
}

static void Reset()
{
    writes.clear();
    log_text.clear();
    fail_writes = false;
    closed      = false;
}

static bool IsControl(const std::vector<unsigned char>& write, unsigned char autonomous)
{
    return(write.size() == 2 && write[0] == 6 && write[1] == autonomous);
}

static void TestOnlyThisBoard()
{
    int enabled = 0;

    for(const HIDDeviceDetectorBlock& block : Detectors())
    {
        /*-------------------------------------------------*\
        | Nexus holds this one off by this exact name       |
        \*-------------------------------------------------*/
        if(block.name == GENERIC_DETECTOR)
        {
            continue;
        }

        enabled++;

        CHECK(Takes(block, COLORFUL_VID, COLORFUL_PID, 2, 0x59, 0x01));
        CHECK(!Takes(block, COLORFUL_VID, COLORFUL_PID, 0, 0xFF00, 0x01));
        CHECK(!Takes(block, COLORFUL_VID, COLORFUL_PID, 1, 0xFF01, 0x01));

        for(int id = 0; id <= 0xFFFF; id++)
        {
            CHECK(id == COLORFUL_PID || !Takes(block, COLORFUL_VID, id, 2, 0x59, 0x01));
            CHECK(id == COLORFUL_VID || !Takes(block, id, COLORFUL_PID, 2, 0x59, 0x01));
        }

        /*-------------------------------------------------*\
        | The ASUS LampArray on the same PC                 |
        \*-------------------------------------------------*/
        CHECK(!Takes(block, 0x0B05, 0x1ACE, 4, 0x59, 0x01));
    }

    CHECK(enabled == 1);
    CHECK(Detectors().size() == 2);
}

static RGBController* Detect()
{
    hid_device_info info    = {};
    char            path[]  = "simulated";

    info.path = path;

    for(HIDDeviceDetectorBlock& block : Detectors())
    {
        if(block.name != GENERIC_DETECTOR)
        {
            DetectedControllers controllers = block.function(&info, block.name);
            return(controllers.empty() ? nullptr : controllers[0]);
        }
    }

    return(nullptr);
}

static void TestDriver()
{
    Reset();

    RGBController* controller = Detect();

    CHECK(controller != nullptr);

    if(controller == nullptr)
    {
        return;
    }

    CHECK(controller->GetLEDCount() == LAMP_COUNT);
    CHECK(controller->GetZoneMatrixMapWidth(0) == 60);
    CHECK(Logged("lamps=314 box=300000x200000x1000 um kind=7 min_update_interval=33000 us"));
    CHECK(Logged("314 lamps read, 0 failed"));
    CHECK(Logged(" 313:(13000,5000,0) p2 "));

    /*-----------------------------------------------------*\
    | Detection reads lamps, it takes nothing over          |
    \*-----------------------------------------------------*/
    for(const std::vector<unsigned char>& write : writes)
    {
        CHECK(write[0] == 2);
    }

    writes.clear();
    controller->UpdateMode();
    controller->WaitForDeviceUpdate();
    CHECK(writes.size() == 1 && IsControl(writes[0], 0));

    writes.clear();
    controller->SetAllColors(ToRGBColor(255, 0, 0));
    controller->UpdateLEDs();
    controller->WaitForDeviceUpdate();
    CHECK(writes.size() == 40);

    for(std::size_t write_idx = 0; write_idx < writes.size(); write_idx++)
    {
        CHECK(writes[write_idx][0] == 4);
        CHECK(writes[write_idx][2] == ((write_idx + 1) == writes.size() ? 1 : 0));
    }
    CHECK(Logged("color write 1: 40 of 40 reports ok"));

    fail_writes = true;
    controller->UpdateLEDs();
    controller->WaitForDeviceUpdate();
    CHECK(Logged("write failed #1: color update, first lamp 0: simulated \xE8\xAE\xBE"));
    CHECK(Logged("write failed #40: color update, first lamp 312: simulated \xE8\xAE\xBE"));
    fail_writes = false;

    /*-----------------------------------------------------*\
    | A plain Nexus stop, then a release                    |
    \*-----------------------------------------------------*/
    writes.clear();
    controller->DeviceHandBack();
    CHECK(writes.size() == 1 && IsControl(writes[0], 1));

    writes.clear();
    delete controller;
    CHECK(writes.size() == 1 && IsControl(writes[0], 1));
    CHECK(closed);
}

static void TestScatteredLampsStayLinear()
{
    Reset();
    scattered = true;

    RGBController* controller = Detect();

    CHECK(controller != nullptr);
    CHECK(controller->GetLEDCount() == LAMP_COUNT);
    CHECK(controller->GetZoneType(0) == ZONE_TYPE_LINEAR);
    CHECK(controller->GetZoneMatrixMapWidth(0) == 0);

    delete controller;
    scattered = false;
}

static void TestReleaserAfterKill()
{
    Reset();

    hid_device_info info    = {};
    char            path[]  = "simulated";

    info.path = path;
    Releaser()(&info, "test");

    CHECK(!writes.empty() && IsControl(writes.back(), 1));
    CHECK(closed);
}

int main()
{
    TestOnlyThisBoard();
    TestDriver();
    TestScatteredLampsStayLinear();
    TestReleaserAfterKill();

    printf("%s\n", failures == 0 ? "PASS" : "FAILED");

    return(failures == 0 ? 0 : 1);
}
