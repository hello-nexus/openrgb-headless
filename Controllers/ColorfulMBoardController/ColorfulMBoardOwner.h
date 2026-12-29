/*---------------------------------------------------------*\
| ColorfulMBoardOwner.h                                     |
|                                                           |
|   Process-wide state of the Colorful MBoard header        |
|   stream: the lasting stop after a surprise, and the      |
|   system's sleep and wake                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

class ColorfulMBoardOwner
{
public:
    static ColorfulMBoardOwner& get();

    /*-----------------------------------------------------*\
    | Set once something unexpected happened on the stream. |
    | Outlives the device, so a new detection does not      |
    | start it again. A new daemon clears it, which Nexus   |
    | also starts after a wake from sleep.                  |
    \*-----------------------------------------------------*/
    void                            BlockStream()           { stream_blocked = true; }
    bool                            StreamBlocked() const   { return(stream_blocked); }

    /*-----------------------------------------------------*\
    | A handler runs with true before the system sleeps and |
    | returns once its stream has stopped writing, and with |
    | false after wake. Removing it waits for a running     |
    | call.                                                 |
    \*-----------------------------------------------------*/
    void                            AddSleepHandler(const void* key, std::function<void(bool)> handler);
    void                            RemoveSleepHandler(const void* key);
    void                            SystemSleeping(bool sleeping);

    /*-----------------------------------------------------*\
    | Registers for the system's suspend and resume once.   |
    | Does nothing outside Windows.                         |
    \*-----------------------------------------------------*/
    void                            WatchPower();

    /*-----------------------------------------------------*\
    | Called only by the test                               |
    \*-----------------------------------------------------*/
    void                            UnblockStream()         { stream_blocked = false; }

private:
    struct SleepHandler
    {
        const void*                 key;
        std::function<void(bool)>   handler;
    };

    std::mutex                      mutex;
    std::vector<SleepHandler>       sleep_handlers;
    std::atomic<bool>               stream_blocked  = { false };
    std::once_flag                  power_once;
};
