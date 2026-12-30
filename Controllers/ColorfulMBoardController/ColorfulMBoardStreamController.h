/*---------------------------------------------------------*\
| ColorfulMBoardStreamController.h                          |
|                                                           |
|   Vendor color stream of the Colorful MBoard, USB         |
|   2F4C:1013 interface 1                                   |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <hidapi.h>
#include "RGBController.h"

/*---------------------------------------------------------*\
| A frame is the color packets, numbered from 0, and a last |
| packet with index FF and no colors. This is all the       |
| board's own program sent in the recording, at this pace,  |
| and nothing else is ever sent.                            |
\*---------------------------------------------------------*/
#define COLORFUL_STREAM_LEDS                314
#define COLORFUL_STREAM_LEDS_PER_PACKET     20
#define COLORFUL_STREAM_COLOR_PACKETS       16
#define COLORFUL_STREAM_WRITE_SIZE          65
#define COLORFUL_STREAM_PACKET_GAP_MS       2
#define COLORFUL_STREAM_FRAME_MS            63
#define COLORFUL_STREAM_FRAME_PAUSE_MS      16

class ColorfulMBoardStreamController
{
public:
    ColorfulMBoardStreamController(hid_device* dev_handle, const hid_device_info* info);
    ~ColorfulMBoardStreamController();

    /*-----------------------------------------------------*\
    | Writes nothing: reads the product name and the        |
    | descriptor. False for another product.                |
    \*-----------------------------------------------------*/
    bool            Check();

    std::string     GetLocation();
    std::string     GetVendor();

    /*-----------------------------------------------------*\
    | The frame holds all COLORFUL_STREAM_LEDS stream LEDs. |
    | With start false the colors are kept for the stream   |
    | but do not start it.                                  |
    \*-----------------------------------------------------*/
    void            SetColors(const std::vector<RGBColor>& frame, bool start = true);

private:
    hid_device*                             dev;
    std::string                             location;

    std::mutex                              mutex;
    std::condition_variable                 stop_cv;
    std::thread                             stream_thread;
    std::vector<RGBColor>                   colors;
    bool                                    stop_requested      = false;
    bool                                    colors_changed      = false;

    /*-----------------------------------------------------*\
    | Sleep: sleeping is set by the power notice, parked by |
    | the stream thread once it stopped writing for it      |
    \*-----------------------------------------------------*/
    bool                                    running             = false;
    bool                                    sleeping            = false;
    bool                                    parked              = false;
    bool                                    sleep_frame_sent    = false;

    /*-----------------------------------------------------*\
    | Stream thread only                                    |
    \*-----------------------------------------------------*/
    unsigned int                            frames              = 0;
    unsigned int                            summary_frames      = 0;
    long long                               summary_write_us    = 0;
    long long                               summary_worst_us    = 0;
    std::chrono::steady_clock::time_point   summary_start;

    void            StreamThread();
    void            Stream();
    void            OnSystemSleep(bool new_sleeping);
    bool            WaitWhileAsleep(bool& woke, bool& sleep_frame);
    bool            BoardIsSilent(int wait_ms, const std::string& when);
    bool            SendFrame(const std::vector<RGBColor>& frame);
    bool            SendPacket(unsigned char index, const RGBColor* packet_colors, unsigned int count);
    bool            WaitUntil(std::chrono::steady_clock::time_point time, bool until_sleep);
    void            StopOnError(const std::string& reason);
    std::string     GetError();
};
