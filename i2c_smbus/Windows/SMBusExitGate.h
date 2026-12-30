/*---------------------------------------------------------*\
| SMBusExitGate.h                                           |
|                                                           |
|   Global SMBus mutex access that never outlives the       |
|   process. A kill from outside, a fast fail (heap         |
|   corruption, stack check) and a power loss are out of    |
|   its reach.                                              |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <windows.h>

/*---------------------------------------------------------*\
| Takes the mutex. False means it was not taken, which is   |
| always the case once the process is exiting. A thread     |
| that owns it takes it again at once, even while exiting,  |
| so a multi-transfer sequence such as an SPD page restore  |
| can finish; every caller names the same mutex.            |
\*---------------------------------------------------------*/
bool SMBusMutexLock(HANDLE mutex, DWORD timeout_ms = INFINITE);
void SMBusMutexUnlock(HANDLE mutex);

/*---------------------------------------------------------*\
| Refuses new locks, wakes threads waiting for the mutex    |
| and returns once no thread of this process owns it. A     |
| transfer that never returns blocks here until the process |
| is killed.                                                |
\*---------------------------------------------------------*/
void SMBusCloseForExit();

/*---------------------------------------------------------*\
| Closes the gate on exit(), a return from main, abort(),   |
| an unhandled exception and console close or Ctrl-C. _Exit |
| needs its own call.                                       |
\*---------------------------------------------------------*/
void SMBusInstallExitHooks();
