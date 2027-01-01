/*---------------------------------------------------------*\
| RoyuanK86DetectTest.cpp                                   |
|                                                           |
|   Runs the registered ROYUAN HID detectors against a      |
|   recording HID stub: on the USB ID the Attack Shark K86  |
|   shares with other keyboards, an Akko is left alone and  |
|   every other product string is still claimed. The other  |
|   IDs on the same legacy driver ignore the product        |
|   string.                                                 |
|                                                           |
|   Built by tests/run-tests.sh, no OpenRGB build needed.   |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
#include <hidapi.h>
#include "DetectionManager.h"
#include "LogManager.h"
#include "RGBController.h"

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
| Recording HID stub: any call that reaches the device is   |
| counted                                                   |
\*---------------------------------------------------------*/
struct hid_device_
{
    int unused;
};

static hid_device_  device;
static int          opens;
static int          closes;
static int          string_reads;
static int          reports;

extern "C"
{
    hid_device* HID_API_EXPORT_CALL hid_open_path(const char*)
    {
        opens++;
        return(&device);
    }

    void HID_API_EXPORT_CALL hid_close(hid_device*)
    {
        closes++;
    }

    int HID_API_EXPORT_CALL hid_send_feature_report(hid_device*, const unsigned char*, size_t length)
    {
        reports++;
        return((int)length);
    }

    int HID_API_EXPORT_CALL hid_get_feature_report(hid_device*, unsigned char*, size_t)
    {
        reports++;
        return(-1);
    }

    static int EmptyString(wchar_t* string)
    {
        string_reads++;
        string[0] = L'\0';
        return(0);
    }

    int HID_API_EXPORT_CALL hid_get_manufacturer_string(hid_device*, wchar_t* string, size_t)
    {
        return(EmptyString(string));
    }

    int HID_API_EXPORT_CALL hid_get_product_string(hid_device*, wchar_t* string, size_t)
    {
        return(EmptyString(string));
    }

    int HID_API_EXPORT_CALL hid_get_serial_number_string(hid_device*, wchar_t* string, size_t)
    {
        return(EmptyString(string));
    }

    const wchar_t* HID_API_EXPORT_CALL hid_error(hid_device*)
    {
        return(L"");
    }
}

/*---------------------------------------------------------*\
| Log stub: keeps the lines that pass the default console   |
| verbosity                                                 |
\*---------------------------------------------------------*/
static std::vector<std::string> console_lines;

LogManager* LogManager::get()
{
    alignas(LogManager) static unsigned char storage[sizeof(LogManager)];
    return(reinterpret_cast<LogManager*>(storage));
}

void LogManager::LogEntry(const char*, int, unsigned int level, const char* fmt, ...)
{
    if(level > LL_WARNING)
    {
        return;
    }

    char    text[512];
    va_list va;

    va_start(va, fmt);
    vsnprintf(text, sizeof(text), fmt, va);
    va_end(va);

    console_lines.push_back(text);
}

/*---------------------------------------------------------*\
| Detector table filled by the REGISTER_HID_DETECTOR lines  |
| of the detector file                                      |
\*---------------------------------------------------------*/
struct Registration
{
    std::string                 name;
    HIDDeviceDetectorFunction   function;
    int                         vid;
    int                         pid;
    int                         interface_number;
};

static std::vector<Registration>& Registrations()
{
    static std::vector<Registration> registrations;
    return(registrations);
}

DetectionManager* DetectionManager::get()
{
    alignas(DetectionManager) static unsigned char storage[sizeof(DetectionManager)];
    return(reinterpret_cast<DetectionManager*>(storage));
}

void DetectionManager::RegisterHIDDeviceDetector(std::string name, HIDDeviceDetectorFunction detector, int vid, int pid, int interface_number, int, int, bool, int)
{
    Registrations().push_back({ name, detector, vid, pid, interface_number });
}

/*---------------------------------------------------------*\
| Runs every detector registered for the ID on interface 2  |
| and returns how many controllers they built               |
\*---------------------------------------------------------*/
static std::size_t Detect(int pid, const wchar_t* product)
{
    char            path[]      = "test-path";
    std::wstring    name        = (product != nullptr) ? product : L"";
    hid_device_info info        = {};
    std::size_t     controllers = 0;

    info.path                   = path;
    info.vendor_id              = 0x3151;
    info.product_id             = (unsigned short)pid;
    info.product_string         = (product != nullptr) ? &name[0] : nullptr;
    info.interface_number       = 2;

    opens                       = 0;
    closes                      = 0;
    string_reads                = 0;
    reports                     = 0;
    console_lines.clear();

    for(const Registration& registration : Registrations())
    {
        if((registration.vid == 0x3151) && (registration.pid == pid) && (registration.interface_number == 2))
        {
            for(RGBController* controller : registration.function(&info, registration.name))
            {
                controllers++;
                delete controller;
            }
        }
    }

    return(controllers);
}

static void CheckClaimed(int pid, const wchar_t* product)
{
    CHECK(Detect(pid, product) == 1);
    CHECK(opens == 1);
    CHECK(closes == 1);
    CHECK(console_lines.empty());
}

int main()
{
    /*-----------------------------------------------------*\
    | An Akko on the K86's ID is never opened, so nothing   |
    | can reach it, and the log names it                    |
    \*-----------------------------------------------------*/
    CHECK(Detect(0x4015, L"Akko Multi-modes Keyboard-B") == 0);
    CHECK(opens == 0);
    CHECK(string_reads == 0);
    CHECK(reports == 0);
    CHECK(console_lines.size() == 1);
    CHECK(!console_lines.empty() && (console_lines[0].find("Akko Multi-modes Keyboard-B") != std::string::npos));

    /*-----------------------------------------------------*\
    | The name a K86 reports, a blank and a missing one     |
    \*-----------------------------------------------------*/
    CheckClaimed(0x4015, L"Gaming Keyboard");
    CheckClaimed(0x4015, L"");
    CheckClaimed(0x4015, nullptr);

    /*-----------------------------------------------------*\
    | The TH80 Pro IDs do not look at the product string    |
    \*-----------------------------------------------------*/
    for(int pid : { 0x4010, 0x4011 })
    {
        CheckClaimed(pid, L"Akko Multi-modes Keyboard-B");
        CheckClaimed(pid, L"Gaming Keyboard");
        CheckClaimed(pid, nullptr);
    }

    if(failures == 0)
    {
        printf("RoyuanK86DetectTest passed\n");
    }

    return((failures == 0) ? 0 : 1);
}
