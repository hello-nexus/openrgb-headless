/*---------------------------------------------------------*\
| IroncladV3KeyboardController.h                            |
|                                                           |
|   Driver for the Designed By GG Ironclad V3 keyboard,     |
|   live colors only                                        |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <hidapi.h>
#include "RGBController.h"

#define IRONCLAD_V3_REPORT_ID                   4
#define IRONCLAD_V3_PACKET_SIZE                 64
#define IRONCLAD_V3_PAYLOAD_SIZE                (IRONCLAD_V3_PACKET_SIZE - 8)
#define IRONCLAD_V3_MATRIX_HEIGHT               6
#define IRONCLAD_V3_MATRIX_WIDTH                21
#define IRONCLAD_V3_KEY_SLOTS                   (IRONCLAD_V3_MATRIX_HEIGHT * IRONCLAD_V3_MATRIX_WIDTH)
#define IRONCLAD_V3_UNUSED_SLOT                 1
#define IRONCLAD_V3_REPLY_TIMEOUT_MS            250
#define IRONCLAD_V3_FRAME_INTERVAL_MS           67
#define IRONCLAD_V3_KEEPALIVE_MS                200
#define IRONCLAD_V3_MAX_FAILED_UPDATES          3
#define IRONCLAD_V3_MAX_QUEUED_INPUT            64

/*---------------------------------------------------------*\
| The only commands this driver sends. The keyboard's       |
| settings and stored colors are never written.             |
\*---------------------------------------------------------*/
enum
{
    IRONCLAD_V3_CMD_READ_CAPABILITIES           = 0x03,
    IRONCLAD_V3_CMD_LIVE_COLORS                 = 0x12,
    IRONCLAD_V3_CMD_END_LIVE_COLORS             = 0x13,
};

class IroncladV3KeyboardController
{
public:
    IroncladV3KeyboardController(hid_device* dev_handle, const char* path, std::string dev_name);
    ~IroncladV3KeyboardController();

    std::string     GetName();
    std::string     GetLocation();

    /*-----------------------------------------------------*\
    | Reads the capabilities. False stops the driver.       |
    \*-----------------------------------------------------*/
    bool            Initialize();

    /*-----------------------------------------------------*\
    | Queues a frame of IRONCLAD_V3_KEY_SLOTS colors. The   |
    | newest frame wins; the rate is capped.                |
    \*-----------------------------------------------------*/
    void            SetColors(const std::vector<RGBColor>& slot_colors);

    /*-----------------------------------------------------*\
    | Sends one command and waits for its reply. Any other  |
    | command than those above is refused unsent.           |
    \*-----------------------------------------------------*/
    bool            Query(uint8_t cmd, uint16_t offset, const uint8_t* data, uint8_t size, uint8_t* reply);

    /*-----------------------------------------------------*\
    | True while the keyboard at this path stopped replying |
    | to an earlier driver and was not unplugged since.     |
    | Sends nothing.                                        |
    \*-----------------------------------------------------*/
    static bool     IsStopped(const std::string& path);

private:
    void            UpdateThread();
    bool            SendFrame(const std::vector<RGBColor>& slot_colors);
    void            Stop(const char* reason);
    void            LogReply(const char* what, const uint8_t* reply, int size);

    hid_device*                             dev;
    std::string                             location;
    std::string                             name;

    std::thread*                            update_thread;
    std::mutex                              update_mutex;
    std::condition_variable                 update_cv;
    std::vector<RGBColor>                   pending_colors;
    bool                                    pending;
    bool                                    running;

    bool                                    log_replies;
    bool                                    live;
    unsigned int                            frames_sent;
};
