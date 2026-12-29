/*---------------------------------------------------------*\
| ColorfulMBoardOwner.cpp                                   |
|                                                           |
|   Process-wide state of the Colorful MBoard header stream |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <utility>
#include "ColorfulMBoardOwner.h"
#include "LogManager.h"

#ifdef _WIN32
#include <windows.h>
#endif

ColorfulMBoardOwner& ColorfulMBoardOwner::get()
{
    static ColorfulMBoardOwner* owner = new ColorfulMBoardOwner();
    return(*owner);
}

void ColorfulMBoardOwner::AddSleepHandler(const void* key, std::function<void(bool)> handler)
{
    std::lock_guard<std::mutex> lock(mutex);
    sleep_handlers.push_back({ key, std::move(handler) });
}

void ColorfulMBoardOwner::RemoveSleepHandler(const void* key)
{
    std::lock_guard<std::mutex> lock(mutex);
    sleep_handlers.erase(std::remove_if(sleep_handlers.begin(), sleep_handlers.end(), [key](const SleepHandler& entry) { return(entry.key == key); }), sleep_handlers.end());
}

void ColorfulMBoardOwner::SystemSleeping(bool sleeping)
{
    std::lock_guard<std::mutex> lock(mutex);

    for(SleepHandler& entry : sleep_handlers)
    {
        entry.handler(sleeping);
    }
}

#ifdef _WIN32
/*---------------------------------------------------------*\
| The SDK declares RegisterSuspendResumeNotification and    |
| its parameter struct only for _WIN32_WINNT 0x0602 and up, |
| so both are taken from user32 at run time. The layout is  |
| DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS.                       |
\*---------------------------------------------------------*/
struct ColorfulPowerSubscription
{
    ULONG   (CALLBACK* callback)(PVOID context, ULONG type, PVOID setting);
    PVOID   context;
};

typedef PVOID (WINAPI* RegisterSuspendResumeNotificationFn)(HANDLE recipient, DWORD flags);

static const DWORD COLORFUL_DEVICE_NOTIFY_CALLBACK = 2;

/*---------------------------------------------------------*\
| The system sleeps once this returns from PBT_APMSUSPEND   |
\*---------------------------------------------------------*/
static ULONG CALLBACK ColorfulPowerCallback(PVOID /*context*/, ULONG type, PVOID /*setting*/)
{
    if(type == PBT_APMSUSPEND)
    {
        ColorfulMBoardOwner::get().SystemSleeping(true);
    }
    else if(type == PBT_APMRESUMEAUTOMATIC || type == PBT_APMRESUMESUSPEND)
    {
        ColorfulMBoardOwner::get().SystemSleeping(false);
    }

    return(ERROR_SUCCESS);
}
#endif

void ColorfulMBoardOwner::WatchPower()
{
    std::call_once(power_once, []()
    {
#ifdef _WIN32
        static ColorfulPowerSubscription subscription = { ColorfulPowerCallback, nullptr };

        HMODULE                             user32      = LoadLibraryA("user32.dll");
        RegisterSuspendResumeNotificationFn reg         = user32 ? (RegisterSuspendResumeNotificationFn)GetProcAddress(user32, "RegisterSuspendResumeNotification") : nullptr;
        bool                                registered  = reg && reg((HANDLE)&subscription, COLORFUL_DEVICE_NOTIFY_CALLBACK) != nullptr;

        LOG_WARNING("[Colorful header] sleep and wake notice: %s", registered ? "registered" : "not available, the stream may stop with a write error at sleep");
#endif
    });
}
