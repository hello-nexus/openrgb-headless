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
| would block an INFINITE wait forever, with the            |
| controller's locks held across it. On a false return the  |
| caller skips its write, so no report is sent without the  |
| mutex (reads outside a send never took it). After a       |
| timeout, frame writes wait only briefly until an acquire  |
| succeeds again, so a mutex that stays held costs a frame  |
| a few short waits instead of a full wait per report. Any  |
| other write always gets the full wait.                    |
| wait_error receives the Windows error of a failed wait,   |
| e.g. ERROR_INVALID_HANDLE when the mutex never opened.    |
\*---------------------------------------------------------*/
#ifdef _WIN32
static const DWORD RAZER_GUARD_WAIT_MS          = 1000;
static const DWORD RAZER_GUARD_FRAME_RETRY_MS   = 50;
#endif

bool RazerDeviceGuard::TryAcquire(bool frame, unsigned long* wait_error)
{
    *wait_error = 0;

#ifdef _WIN32
    DWORD result = WaitForSingleObject(mutex_handle, (frame && last_wait_timed_out) ? RAZER_GUARD_FRAME_RETRY_MS : RAZER_GUARD_WAIT_MS);

    /*-----------------------------------------------------*\
    | An abandoned mutex is still owned by this thread      |
    \*-----------------------------------------------------*/
    if(result == WAIT_OBJECT_0 || result == WAIT_ABANDONED)
    {
        last_wait_timed_out = false;
        return(true);
    }

    if(result == WAIT_FAILED)
    {
        *wait_error = GetLastError();
    }

    last_wait_timed_out = (result == WAIT_TIMEOUT);
    return(false);
#else
    (void)frame;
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
