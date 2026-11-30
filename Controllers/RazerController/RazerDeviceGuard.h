/*---------------------------------------------------------*\
| RazerDeviceGuard.h                                      |
|                                                           |
|   DeviceGuard for Razer devices                           |
|                                                           |
|   Aytac Kayadelen                             18 May 2024 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <atomic>
#include "DeviceGuard.h"

#ifdef _WIN32
#include <Windows.h>
#endif

class RazerDeviceGuard : public DeviceGuard
{
public:
    RazerDeviceGuard();

    void Acquire() override;
    void Release() override;

    bool TryAcquire(bool frame, unsigned long* wait_error);

private:
    std::atomic<bool> last_wait_timed_out;

#ifdef _WIN32
    HANDLE mutex_handle;

    HANDLE CreateWindowsMutex();
#endif
};
