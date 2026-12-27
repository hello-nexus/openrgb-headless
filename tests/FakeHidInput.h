/*---------------------------------------------------------*\
| FakeHidInput.h                                            |
|                                                           |
|   The input side of a fake HID device: replies arrive     |
|   after a delay, a read that times out stays pending, and |
|   the end of its thread cancels it, as on Windows         |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

struct FakeThreadLife
{
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    ~FakeThreadLife()
    {
        *alive = false;
    }
};

static thread_local FakeThreadLife fake_thread_life;

class FakeHidInput
{
public:
    bool    unplugged       = false;
    bool    endless_read    = false;

    void Push(const std::vector<uint8_t>& report, int delay_ms)
    {
        std::lock_guard<std::mutex> lock(mutex);
        reports.push_back({ std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms), report });
    }

    int Read(unsigned char* data, size_t length, int milliseconds)
    {
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);

        while(true)
        {
            {
                std::lock_guard<std::mutex> lock(mutex);

                if(unplugged)
                {
                    return(-1);
                }

                if(pending_thread && !*pending_thread)
                {
                    pending_thread = nullptr;
                    return(-1);
                }

                if(!reports.empty() && reports.front().first <= std::chrono::steady_clock::now())
                {
                    std::vector<uint8_t> report = reports.front().second;
                    reports.pop_front();
                    pending_thread = nullptr;
                    memcpy(data, report.data(), std::min(length, report.size()));
                    return((int)std::min(length, report.size()));
                }

                if(!pending_thread)
                {
                    pending_thread = fake_thread_life.alive;
                }

                if(milliseconds < 0 && reports.empty())
                {
                    endless_read = true;
                    return(0);
                }

                if(milliseconds >= 0 && std::chrono::steady_clock::now() >= deadline)
                {
                    return(0);
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }

private:
    std::mutex                                                                              mutex;
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::vector<uint8_t>>>      reports;
    std::shared_ptr<bool>                                                                   pending_thread;
};
