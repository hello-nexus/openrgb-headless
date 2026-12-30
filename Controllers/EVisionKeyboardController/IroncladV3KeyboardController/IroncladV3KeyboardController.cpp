/*---------------------------------------------------------*\
| IroncladV3KeyboardController.cpp                          |
|                                                           |
|   Driver for the Designed By GG Ironclad V3 keyboard,     |
|   live colors only                                        |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include "IroncladV3KeyboardController.h"
#include "LogManager.h"

typedef std::chrono::steady_clock steady;

/*---------------------------------------------------------*\
| Keyboards that gave no valid reply, by HID path. The      |
| handle stays open: reading it fails once the keyboard is  |
| unplugged, which is what lifts the stop.                  |
\*---------------------------------------------------------*/
static std::mutex                           stopped_mutex;
static std::map<std::string, hid_device*>   stopped_devices;

/*---------------------------------------------------------*\
| Drops queued input without waiting. False when the read   |
| fails.                                                    |
\*---------------------------------------------------------*/
static bool DrainInput(hid_device* dev)
{
    uint8_t buffer[IRONCLAD_V3_PACKET_SIZE];

    for(int reads = 0; reads < IRONCLAD_V3_MAX_QUEUED_INPUT; reads++)
    {
        int bytes_read = hid_read_timeout(dev, buffer, sizeof(buffer), 0);

        if(bytes_read <= 0)
        {
            return(bytes_read == 0);
        }
    }
    return(true);
}

IroncladV3KeyboardController::IroncladV3KeyboardController(hid_device* dev_handle, const char* path, std::string dev_name)
{
    dev             = dev_handle;
    location        = path;
    name            = dev_name;
    update_thread   = nullptr;
    pending         = false;
    running         = false;
    log_replies     = true;
    live            = false;
    frames_sent     = 0;
}

IroncladV3KeyboardController::~IroncladV3KeyboardController()
{
    if(update_thread)
    {
        {
            std::lock_guard<std::mutex> lock(update_mutex);
            running = false;
        }
        update_cv.notify_all();
        update_thread->join();
        delete update_thread;
    }

    if(dev)
    {
        if(live)
        {
            Query(IRONCLAD_V3_CMD_END_LIVE_COLORS, 0, nullptr, 0, nullptr);
        }
        hid_close(dev);
    }
}

std::string IroncladV3KeyboardController::GetName()
{
    return(name);
}

std::string IroncladV3KeyboardController::GetLocation()
{
    return("HID: " + location);
}

bool IroncladV3KeyboardController::IsStopped(const std::string& path)
{
    std::lock_guard<std::mutex> lock(stopped_mutex);

    std::map<std::string, hid_device*>::iterator it = stopped_devices.find(path);

    if(it == stopped_devices.end())
    {
        return(false);
    }

    /*-----------------------------------------------------*\
    | One failed read proves nothing: Windows cancels a     |
    | read left pending by a thread that has since ended.   |
    | The second one is this thread's own.                  |
    \*-----------------------------------------------------*/
    if(DrainInput(it->second) || DrainInput(it->second))
    {
        return(true);
    }

    hid_close(it->second);
    stopped_devices.erase(it);
    return(false);
}

void IroncladV3KeyboardController::Stop(const char* reason)
{
    LOG_WARNING("[%s] Stopped: %s. Nothing more is sent until the keyboard is unplugged and plugged back in. Frames sent: %u", name.c_str(), reason, frames_sent);

    std::lock_guard<std::mutex> lock(stopped_mutex);

    std::map<std::string, hid_device*>::iterator it = stopped_devices.find(location);

    if(it != stopped_devices.end())
    {
        hid_close(it->second);
    }

    stopped_devices[location]   = dev;
    dev                         = nullptr;
}

void IroncladV3KeyboardController::LogReply(const char* what, const uint8_t* reply, int size)
{
    std::string hex;
    char        byte_text[4];

    for(int i = 0; i < size; i++)
    {
        snprintf(byte_text, sizeof(byte_text), "%02X ", reply[i]);
        hex += byte_text;
    }

    LOG_WARNING("[%s] %s: %s", name.c_str(), what, hex.c_str());
}

bool IroncladV3KeyboardController::Query(uint8_t cmd, uint16_t offset, const uint8_t* data, uint8_t size, uint8_t* reply)
{
    switch(cmd)
    {
        case IRONCLAD_V3_CMD_READ_CAPABILITIES:
        case IRONCLAD_V3_CMD_LIVE_COLORS:
        case IRONCLAD_V3_CMD_END_LIVE_COLORS:
            break;

        default:
            return(false);
    }

    if(!dev || size > IRONCLAD_V3_PAYLOAD_SIZE)
    {
        return(false);
    }

    uint8_t request[IRONCLAD_V3_PACKET_SIZE];
    memset(request, 0, sizeof(request));

    request[0] = IRONCLAD_V3_REPORT_ID;
    request[3] = cmd;
    request[4] = size;
    request[5] = offset & 0xFF;
    request[6] = (offset >> 8) & 0xFF;

    if(data)
    {
        memcpy(&request[8], data, size);
    }

    uint16_t checksum = 0;
    for(int i = 3; i < IRONCLAD_V3_PACKET_SIZE; i++)
    {
        checksum += request[i];
    }
    request[1] = checksum & 0xFF;
    request[2] = (checksum >> 8) & 0xFF;

    /*-----------------------------------------------------*\
    | A reply that came after its timeout must not be taken |
    | for the reply to this command                         |
    \*-----------------------------------------------------*/
    DrainInput(dev);

    if(hid_write(dev, request, sizeof(request)) < 0)
    {
        LOG_WARNING("[%s] Command %02X offset %04X could not be sent", name.c_str(), cmd, offset);
        return(false);
    }

    steady::time_point deadline = steady::now() + std::chrono::milliseconds(IRONCLAD_V3_REPLY_TIMEOUT_MS);

    /*-----------------------------------------------------*\
    | Past the deadline, what already arrived is still read:|
    | a stalled PC is not a keyboard that did not reply     |
    \*-----------------------------------------------------*/
    for(int late_reads = 0; late_reads < IRONCLAD_V3_MAX_QUEUED_INPUT;)
    {
        int remaining = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady::now()).count();

        if(remaining <= 0)
        {
            remaining = 0;
            late_reads++;
        }

        uint8_t buffer[IRONCLAD_V3_PACKET_SIZE];
        int     bytes_read = hid_read_timeout(dev, buffer, sizeof(buffer), remaining);

        if(bytes_read <= 0)
        {
            break;
        }

        /*-------------------------------------------------*\
        | Where the platform opens the whole interface, key |
        | reports arrive here too: skipped, never logged    |
        \*-------------------------------------------------*/
        if(bytes_read != IRONCLAD_V3_PACKET_SIZE || buffer[0] != IRONCLAD_V3_REPORT_ID)
        {
            continue;
        }

        bool ours   = memcmp(&buffer[1], &request[1], 3) == 0
                   && buffer[5] == request[5]
                   && buffer[6] == request[6];
        bool valid  = ours
                   && buffer[4] <= IRONCLAD_V3_PAYLOAD_SIZE
                   && buffer[7] == 0;

        if(log_replies || !valid)
        {
            LogReply(valid ? "Reply" : "Unexpected reply", buffer, 24);
        }

        if(valid)
        {
            if(reply)
            {
                memcpy(reply, buffer, sizeof(buffer));
            }
            return(true);
        }

        /*-------------------------------------------------*\
        | An answer to this very packet that is not valid   |
        | is a refusal; anything else may be a late reply   |
        \*-------------------------------------------------*/
        if(ours)
        {
            return(false);
        }
    }

    LOG_WARNING("[%s] Command %02X offset %04X got no reply", name.c_str(), cmd, offset);
    return(false);
}

bool IroncladV3KeyboardController::Initialize()
{
    uint8_t reply[IRONCLAD_V3_PACKET_SIZE];

    if(!Query(IRONCLAD_V3_CMD_READ_CAPABILITIES, 0, nullptr, 7, reply))
    {
        Stop("no valid reply to the first read");
        return(false);
    }

    if(reply[4] < 7 || reply[8] != 0xAA || reply[9] != 0x55 || reply[13] < IRONCLAD_V3_KEY_SLOTS)
    {
        Stop("the capabilities are not the expected ones");
        return(false);
    }

    running         = true;
    update_thread   = new std::thread(&IroncladV3KeyboardController::UpdateThread, this);
    return(true);
}

void IroncladV3KeyboardController::SetColors(const std::vector<RGBColor>& slot_colors)
{
    {
        std::lock_guard<std::mutex> lock(update_mutex);
        pending_colors  = slot_colors;
        pending         = true;
    }
    update_cv.notify_all();
}

bool IroncladV3KeyboardController::SendFrame(const std::vector<RGBColor>& slot_colors)
{
    uint8_t buffer[IRONCLAD_V3_KEY_SLOTS * 3];
    memset(buffer, 0, sizeof(buffer));

    for(size_t slot = 0; slot < std::min<size_t>(slot_colors.size(), IRONCLAD_V3_KEY_SLOTS); slot++)
    {
        buffer[(slot * 3) + 0] = RGBGetRValue(slot_colors[slot]);
        buffer[(slot * 3) + 1] = RGBGetGValue(slot_colors[slot]);
        buffer[(slot * 3) + 2] = RGBGetBValue(slot_colors[slot]);
    }

    for(size_t offset = 0; offset < sizeof(buffer); offset += IRONCLAD_V3_PAYLOAD_SIZE)
    {
        uint8_t size = (uint8_t)std::min<size_t>(sizeof(buffer) - offset, IRONCLAD_V3_PAYLOAD_SIZE);

        if(!Query(IRONCLAD_V3_CMD_LIVE_COLORS, (uint16_t)offset, &buffer[offset], size, nullptr))
        {
            return(false);
        }
    }
    return(true);
}

void IroncladV3KeyboardController::UpdateThread()
{
    steady::time_point              next_update     = steady::now();
    unsigned int                    failed_updates  = 0;
    bool                            keepalive_seen  = false;
    std::unique_lock<std::mutex>    lock(update_mutex);

    while(running)
    {
        if(live)
        {
            update_cv.wait_for(lock, std::chrono::milliseconds(IRONCLAD_V3_KEEPALIVE_MS), [this]{ return(pending || !running); });
        }
        else
        {
            update_cv.wait(lock, [this]{ return(pending || !running); });
        }

        update_cv.wait_until(lock, next_update, [this]{ return(!running); });

        if(!running)
        {
            break;
        }

        bool                    is_frame = pending;
        std::vector<RGBColor>   colors;

        colors.swap(pending_colors);
        pending     = false;
        next_update = steady::now() + std::chrono::milliseconds(IRONCLAD_V3_FRAME_INTERVAL_MS);
        lock.unlock();

        bool sent;

        if(is_frame)
        {
            log_replies = (frames_sent == 0);
            sent        = SendFrame(colors);
        }
        else
        {
            uint8_t black[3] = { 0, 0, 0 };

            log_replies     = !keepalive_seen;
            keepalive_seen  = true;
            sent            = Query(IRONCLAD_V3_CMD_LIVE_COLORS, IRONCLAD_V3_UNUSED_SLOT * 3, black, sizeof(black), nullptr);
        }

        if(sent)
        {
            failed_updates = 0;

            if(is_frame)
            {
                live = true;

                if(++frames_sent == 1)
                {
                    LOG_WARNING("[%s] First live color frame accepted", name.c_str());
                }
            }
        }
        else if(!live || ++failed_updates >= IRONCLAD_V3_MAX_FAILED_UPDATES)
        {
            Stop(live ? "live color updates keep failing" : "no valid reply to the first live color command");
            return;
        }

        lock.lock();

        if(is_frame && !sent && !pending)
        {
            pending_colors.swap(colors);
            pending = true;
        }
    }
}
