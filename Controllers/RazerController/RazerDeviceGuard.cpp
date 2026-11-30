/*---------------------------------------------------------*\
| RazerDeviceGuard.cpp                                      |
|                                                           |
|   DeviceGuard for Razer devices                           |
|                                                           |
|   Aytac Kayadelen                             18 May 2024 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "RazerDeviceGuard.h"

RazerDeviceGuard::RazerDeviceGuard() : DeviceGuard()
{
    last_wait_timed_out = false;

#ifdef _WIN32
    mutex_handle = CreateWindowsMutex();
#endif
}

void RazerDeviceGuard::Acquire()
{
#ifdef _WIN32
    while(true)
    {
        DWORD result = WaitForSingleObject(mutex_handle, INFINITE);

        if(result == WAIT_OBJECT_0)
        {
            break;
        }

        if(result == WAIT_ABANDONED)
        {
            ReleaseMutex(mutex_handle);
        }
    }
#endif
}

void RazerDeviceGuard::Release()
{
#ifdef _WIN32
    ReleaseMutex(mutex_handle);
#endif
}

/*---------------------------------------------------------*\
| Bounded Acquire(). The mutex is shared with Razer's own   |
| software, so a process that holds it and never lets go    |
| (hung, or holding it across a long operation) would block |
| an INFINITE wait forever, with the controller's lock held |
| across it. A false return means the caller must skip that |
| transfer, so the device is still never touched without    |
| the mutex. After one timeout the waits stay short until   |
| an acquire succeeds again, so a mutex that stays held     |
| costs each frame a few short waits instead of a second    |
| per report.                                               |
\*---------------------------------------------------------*/
bool RazerDeviceGuard::TryAcquire()
{
#ifdef _WIN32
    DWORD result = WaitForSingleObject(mutex_handle, last_wait_timed_out ? 50 : 1000);

    /*-----------------------------------------------------*\
    | An abandoned mutex is still owned by this thread      |
    \*-----------------------------------------------------*/
    if(result == WAIT_OBJECT_0 || result == WAIT_ABANDONED)
    {
        last_wait_timed_out = false;
        return(true);
    }

    last_wait_timed_out = (result == WAIT_TIMEOUT);
    return(false);
#else
    return(true);
#endif
}

#ifdef _WIN32

HANDLE RazerDeviceGuard::CreateWindowsMutex()
{
    SECURITY_DESCRIPTOR sd;
    InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&sd, TRUE, NULL, FALSE);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.lpSecurityDescriptor = &sd;
    sa.bInheritHandle = FALSE;

    return CreateMutex(&sa, FALSE, "Global\\RazerLinkReadWriteGuardMutex");
}

#endif
