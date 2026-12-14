/*---------------------------------------------------------*\
| SPDMutex.h                                                |
|                                                           |
|   Scoped Global SMBus mutex guard for direct SPD access   |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class ScopedSmbusMutex
{
public:
    explicit ScopedSmbusMutex(DWORD timeout_ms = 1500, const char* mutex_name = "Global\\Access_SMBUS.HTP.Method")
    {
        handle = CreateMutexA(NULL, FALSE, mutex_name);
        if(handle != NULL)
        {
            DWORD status = WaitForSingleObject(handle, timeout_ms);
            acquired = (status == WAIT_OBJECT_0 || status == WAIT_ABANDONED);
        }
    }

    ~ScopedSmbusMutex()
    {
        if(acquired)
        {
            ReleaseMutex(handle);
        }
        if(handle != NULL)
        {
            CloseHandle(handle);
        }
    }

    ScopedSmbusMutex(const ScopedSmbusMutex&) = delete;
    ScopedSmbusMutex& operator=(const ScopedSmbusMutex&) = delete;

    bool is_acquired() const { return acquired; }

private:
    HANDLE  handle      = NULL;
    bool    acquired    = false;
};
#else
class ScopedSmbusMutex
{
public:
    bool is_acquired() const { return true; }
};
#endif
