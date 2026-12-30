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
#include <atomic>
#include "i2c_smbus_pawnio.h"
#include "LogManager.h"
#include "SMBusExitGate.h"
#ifndef SPD_MUTEX_STANDALONE_TEST
#include "ResourceManager.h"
#include "SettingsManager.h"
#define SPD_SMBUS_MUTEX_NAME GLOBAL_SMBUS_MUTEX_NAME
#else
#define SPD_SMBUS_MUTEX_NAME "Local\\Nexus.OpenRgbTest.Smbus.SPDPageResetTest"
#endif

/*---------------------------------------------------------*\
| Take ScopedTransferLock first: a PawnIO transfer locks    |
| the bus and then this mutex, the reverse order deadlocks. |
| The wait is bounded: on timeout the caller skips the SPD  |
| access and writes nothing, so a holder that never lets go |
| cannot hang detection. The exit gate refuses it once the  |
| process is exiting and waits for it while it is held      |
\*---------------------------------------------------------*/
#define SPD_SMBUS_MUTEX_TIMEOUT_MS 1500

class ScopedSmbusMutex
{
public:
    explicit ScopedSmbusMutex(DWORD timeout_ms = SPD_SMBUS_MUTEX_TIMEOUT_MS, const char* mutex_name = SPD_SMBUS_MUTEX_NAME)
    {
        if(!shared_smbus_access_enabled())
        {
            acquired = true;
            return;
        }

        handle = CreateMutexA(NULL, FALSE, mutex_name);
        if(handle == NULL)
        {
            static std::atomic<bool> logged_create_failure{false};
            if(!logged_create_failure.exchange(true))
            {
                LOG_WARNING("[SPDMutex] Failed to open global SMBus mutex; proceeding without outer lock");
            }
            acquired = true;
            return;
        }

        owns_mutex = SMBusMutexLock(handle, timeout_ms);
        acquired = owns_mutex;
        if(!acquired)
        {
            LOG_WARNING("[SPDMutex] Global SMBus mutex not taken within %lu ms or process exiting; skipping SPD access", (unsigned long)timeout_ms);
        }
    }

    ~ScopedSmbusMutex()
    {
        if(owns_mutex)
        {
            SMBusMutexUnlock(handle);
        }
        if(handle != NULL)
        {
            CloseHandle(handle);
        }
    }

    ScopedSmbusMutex(const ScopedSmbusMutex&) = delete;
    ScopedSmbusMutex& operator=(const ScopedSmbusMutex&) = delete;

    bool is_acquired() const { return acquired; }

#ifdef SPD_MUTEX_STANDALONE_TEST
    static bool& shared_smbus_access_override()
    {
        static bool enabled = true;
        return enabled;
    }
#endif

private:
    static bool shared_smbus_access_enabled()
    {
#ifdef SPD_MUTEX_STANDALONE_TEST
        return shared_smbus_access_override();
#else
        ResourceManager* rm = ResourceManager::get();
        if(rm != nullptr && rm->GetSettingsManager() != nullptr)
        {
            json drivers_settings = rm->GetSettingsManager()->GetSettings("Drivers");
            if(drivers_settings.contains("shared_smbus_access"))
            {
                return drivers_settings["shared_smbus_access"].get<bool>();
            }
        }
        return true;
#endif
    }

    HANDLE  handle      = NULL;
    bool    owns_mutex  = false;
    bool    acquired    = false;
};
#elif defined(SPD_MUTEX_STANDALONE_TEST)
/*---------------------------------------------------------*\
| Test stand-in for the Windows guard: a nested guard on    |
| the owning thread always succeeds, and grants_left()      |
| outermost guards succeed before the rest are refused      |
\*---------------------------------------------------------*/
class ScopedSmbusMutex
{
public:
    ScopedSmbusMutex()
    {
        if(depth() == 0 && grants_left() == 0)
        {
            return;
        }
        if(depth() == 0 && grants_left() > 0)
        {
            grants_left()--;
        }
        acquired = true;
        depth()++;
    }

    ~ScopedSmbusMutex()
    {
        if(acquired)
        {
            depth()--;
        }
    }

    ScopedSmbusMutex(const ScopedSmbusMutex&) = delete;
    ScopedSmbusMutex& operator=(const ScopedSmbusMutex&) = delete;

    bool is_acquired() const { return acquired; }

    static int& grants_left()
    {
        static int grants = -1;
        return grants;
    }

private:
    static int& depth()
    {
        static thread_local int nesting = 0;
        return nesting;
    }

    bool acquired = false;
};
#else
class ScopedSmbusMutex
{
public:
    bool is_acquired() const { return true; }
};
#endif
