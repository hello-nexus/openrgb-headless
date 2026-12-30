/*---------------------------------------------------------*\
| SMBusExitGate.cpp                                         |
|                                                           |
|   Global SMBus mutex access that never outlives the       |
|   process                                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <csignal>
#include <cstdlib>

#include "SMBusExitGate.h"

/*---------------------------------------------------------*\
| Held shared from before the mutex wait until after the    |
| release, so taking it exclusively waits for every owner   |
\*---------------------------------------------------------*/
static SRWLOCK  transfer_lock   = SRWLOCK_INIT;
static HANDLE   exit_event      = CreateEventA(NULL, TRUE, FALSE, NULL);

static thread_local HANDLE          owned_mutex     = NULL;
static thread_local unsigned int    owned_depth     = 0;
static LPTOP_LEVEL_EXCEPTION_FILTER previous_filter = NULL;

bool SMBusMutexLock(HANDLE mutex, DWORD timeout_ms)
{
    /*-----------------------------------------------------*\
    | A shared SRW lock taken twice by one thread deadlocks |
    | once the exit waits for it exclusively                |
    \*-----------------------------------------------------*/
    if(owned_depth > 0)
    {
        if(WaitForSingleObject(mutex, 0) != WAIT_OBJECT_0)
        {
            return(false);
        }

        owned_depth++;
        return(true);
    }

    AcquireSRWLockShared(&transfer_lock);

    /*-----------------------------------------------------*\
    | With both signaled the lowest index wins, so the      |
    | mutex is never taken once the exit event is set       |
    \*-----------------------------------------------------*/
    HANDLE  handles[2]  = { exit_event, mutex };
    DWORD   wait_status = WaitForMultipleObjects(2, handles, FALSE, timeout_ms);

    if(wait_status == (WAIT_OBJECT_0 + 1) || wait_status == (WAIT_ABANDONED_0 + 1))
    {
        owned_mutex = mutex;
        owned_depth = 1;
        return(true);
    }

    ReleaseSRWLockShared(&transfer_lock);
    return(false);
}

void SMBusMutexUnlock(HANDLE mutex)
{
    bool outermost = (--owned_depth == 0);

    if(outermost)
    {
        owned_mutex = NULL;
    }

    ReleaseMutex(mutex);

    if(outermost)
    {
        ReleaseSRWLockShared(&transfer_lock);
    }
}

void SMBusCloseForExit()
{
    SetEvent(exit_event);

    AcquireSRWLockExclusive(&transfer_lock);
    ReleaseSRWLockExclusive(&transfer_lock);
}

static void AbortHandler(int /*signal*/)
{
    /*-----------------------------------------------------*\
    | The CRT clears the handler before calling it, and a   |
    | second thread may abort during the wait               |
    \*-----------------------------------------------------*/
    std::signal(SIGABRT, AbortHandler);
    SMBusCloseForExit();
}

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS* exception)
{
    /*-----------------------------------------------------*\
    | A crash inside a transfer is on the owning thread,    |
    | which would otherwise wait for itself                 |
    \*-----------------------------------------------------*/
    HANDLE mutex = owned_mutex;

    while(owned_depth > 0)
    {
        SMBusMutexUnlock(mutex);
    }

    SMBusCloseForExit();

    return(previous_filter ? previous_filter(exception) : EXCEPTION_CONTINUE_SEARCH);
}

static BOOL WINAPI ConsoleHandler(DWORD event)
{
    /*-----------------------------------------------------*\
    | Logoff and shutdown events do not end this process    |
    \*-----------------------------------------------------*/
    if(event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT)
    {
        SMBusCloseForExit();
    }

    return(FALSE);
}

void SMBusInstallExitHooks()
{
    std::atexit(SMBusCloseForExit);
    std::signal(SIGABRT, AbortHandler);
    previous_filter = SetUnhandledExceptionFilter(CrashHandler);
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);
}
