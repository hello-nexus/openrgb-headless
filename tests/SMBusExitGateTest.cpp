/*---------------------------------------------------------*\
| SMBusExitGateTest.cpp                                     |
|                                                           |
|   Windows only. Ends a child process on each exit path    |
|   while one of its threads owns a mutex, and checks       |
|   whether the mutex was left abandoned.                   |
|                                                           |
|   cl /EHsc /std:c++17 /I i2c_smbus\Windows                |
|      tests\SMBusExitGateTest.cpp                          |
|      i2c_smbus\Windows\SMBusExitGate.cpp                  |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "SMBusExitGate.h"

#define HOLD_MS     300
#define STUCK_MS    1500

static void Crash()
{
    RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, NULL);
}

static int Child(const std::string& path, const std::string& name, bool gated)
{
    HANDLE  mutex   = CreateMutexA(NULL, FALSE, name.c_str());
    HANDLE  owned   = CreateEventA(NULL, TRUE, FALSE, NULL);
    bool    stuck   = (path == "stuck");

    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    if(gated)
    {
        SMBusInstallExitHooks();
    }

    auto lock = [=]
    {
        return(gated ? SMBusMutexLock(mutex) : (WaitForSingleObject(mutex, INFINITE) == WAIT_OBJECT_0));
    };

    auto unlock = [=]
    {
        if(gated)
        {
            SMBusMutexUnlock(mutex);
        }
        else
        {
            ReleaseMutex(mutex);
        }
    };

    std::thread([=]
    {
        while(lock())
        {
            SetEvent(owned);

            if(path == "ownnest")
            {
                lock();
                Crash();
            }

            if(path == "own")
            {
                Crash();
            }

            Sleep(stuck ? INFINITE : HOLD_MS);

            /*---------------------------------------------*\
            | Taken again after the exit started, as an SPD |
            | page restore does inside its outer lock       |
            \*---------------------------------------------*/
            if(path == "nested")
            {
                if(!lock())
                {
                    Sleep(INFINITE);
                }
                unlock();
            }

            unlock();
        }
    }).detach();

    if(path == "wait")
    {
        Sleep(HOLD_MS);
    }
    else
    {
        WaitForSingleObject(owned, INFINITE);
    }

    if(path == "crash")
    {
        std::thread(Crash).join();
    }
    if(path == "own" || path == "ownnest")
    {
        Sleep(INFINITE);
    }
    if(path == "return")
    {
        return(0);
    }
    if(path == "exit")
    {
        std::exit(0);
    }
    if(path == "abort")
    {
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        abort();
    }
    if(path == "throw")
    {
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        std::thread([] { throw 1; }).join();
    }
    if(path == "break")
    {
        GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, GetCurrentProcessId());
        Sleep(INFINITE);
    }
    if(gated)
    {
        SMBusCloseForExit();
    }
    std::_Exit(0);
}

/*---------------------------------------------------------*\
| Runs one child. True when it ended as expected: mutex     |
| free after a gated exit, abandoned otherwise, and a stuck |
| transfer keeps a gated child alive until it is killed.    |
| "own" crashes the owning thread itself, "ownnest" while   |
| it holds the mutex twice, and "nested" takes it again     |
| after the exit started; in "wait" the child's thread is   |
| still waiting for this process.                           |
\*---------------------------------------------------------*/
static bool Run(const char* self, const char* path, bool gated)
{
    std::string         name    = "Local\\SMBusExitGateTest." + std::to_string(GetCurrentProcessId()) + "." + path + (gated ? ".gate" : ".plain");
    HANDLE              mutex   = CreateMutexA(NULL, FALSE, name.c_str());
    std::string         command = std::string("\"") + self + "\" " + path + " " + name + (gated ? " gate" : " plain");
    STARTUPINFOA        startup = {};
    PROCESS_INFORMATION process = {};

    bool                stuck   = !strcmp(path, "stuck");
    bool                waiting = !strcmp(path, "wait");

    startup.cb = sizeof(startup);

    if(waiting)
    {
        WaitForSingleObject(mutex, INFINITE);
    }

    if(!CreateProcessA(NULL, &command[0], NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, NULL, &startup, &process))
    {
        printf("FAIL %s: CreateProcess error %lu\n", path, GetLastError());
        return(false);
    }

    bool ended  = WaitForSingleObject(process.hProcess, stuck ? STUCK_MS : 10000) == WAIT_OBJECT_0;

    if(!ended)
    {
        TerminateProcess(process.hProcess, 99);
        WaitForSingleObject(process.hProcess, INFINITE);
    }

    DWORD   wait_status = WaitForSingleObject(mutex, 0);
    bool    abandoned   = wait_status == WAIT_ABANDONED;
    bool    pass        = (ended == !(stuck && gated)) && (abandoned == (!waiting && (stuck || !gated))) && (abandoned || wait_status == WAIT_OBJECT_0);

    printf("%s %-6s %-5s ended=%d abandoned=%d\n", pass ? "PASS" : "FAIL", path, gated ? "gate" : "plain", ended, abandoned);

    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(mutex);
    return(pass);
}

int main(int argc, char* argv[])
{
    if(argc == 4)
    {
        return(Child(argv[1], argv[2], !strcmp(argv[3], "gate")));
    }

    char self[MAX_PATH];
    GetModuleFileNameA(NULL, self, MAX_PATH);

    int failures = 0;

    for(const char* path : { "_Exit", "return", "exit", "abort", "throw", "crash", "own", "ownnest", "nested", "break", "wait", "stuck" })
    {
        failures += !Run(self, path, false);
        failures += !Run(self, path, true);
    }

    printf("%d failed\n", failures);
    return(failures != 0);
}
