/*---------------------------------------------------------*\
| AsusOmniReceiver.cpp                                      |
|                                                           |
|   Transport and identity query for the ASUS ROG Omni      |
|   Receiver (0B05:1ACE)                                    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include "AsusAuraKeyboardController.h"
#include "AsusOmniReceiver.h"
#include "LogManager.h"

using namespace std::chrono;

static int AwaitReply(hid_device* dev, const unsigned char* command, unsigned char* reply, steady_clock::time_point deadline)
{
    int late_reads = 0;

    /*-----------------------------------------------------*\
    | Past the deadline only reports already waiting are    |
    | read, capped so that a stream of them cannot hold it  |
    \*-----------------------------------------------------*/
    while(late_reads < 64)
    {
        int             remaining   = std::max(0, (int)duration_cast<milliseconds>(deadline - steady_clock::now()).count());
        unsigned char   report[ASUS_OMNI_REPORT_SIZE];

        if(remaining == 0)
        {
            late_reads++;
        }

        memset(report, 0x00, sizeof(report));

        int length = hid_read_timeout(dev, report, sizeof(report), remaining);

        if(length < 0)
        {
            return(ASUS_OMNI_RESULT_READ_ERROR);
        }

        if(length == 0)
        {
            return(ASUS_OMNI_RESULT_TIMEOUT);
        }

        memcpy(reply, report, sizeof(report));

        if(reply[0] != command[0])
        {
            continue;
        }

        if(reply[1] == 0xFF && reply[2] == 0xAA)
        {
            return(ASUS_OMNI_RESULT_REFUSED);
        }

        /*-------------------------------------------------*\
        | Replies echo both command bytes, except Direct    |
        | (C0 81), which is acknowledged with C0 82         |
        \*-------------------------------------------------*/
        if(reply[1] == command[1] && (reply[2] == command[2] || command[1] == 0xC0))
        {
            return(ASUS_OMNI_RESULT_OK);
        }
    }

    return(ASUS_OMNI_RESULT_TIMEOUT);
}

int AsusOmniTransfer(hid_device* dev, const unsigned char* command, unsigned char* reply, int timeout_ms)
{
    /*-----------------------------------------------------*\
    | Capped so that a stream of reports cannot hold it     |
    \*-----------------------------------------------------*/
    for(int i = 0; i < 64 && hid_read_timeout(dev, reply, ASUS_OMNI_REPORT_SIZE, 0) > 0; i++);

    memset(reply, 0x00, ASUS_OMNI_REPORT_SIZE);

    if(hid_write(dev, command, ASUS_OMNI_REPORT_SIZE) < 0)
    {
        return(ASUS_OMNI_RESULT_WRITE_ERROR);
    }

    steady_clock::time_point    deadline    = steady_clock::now() + milliseconds(timeout_ms);
    int                         result      = AwaitReply(dev, command, reply, deadline);

    if(result == ASUS_OMNI_RESULT_TIMEOUT)
    {
        std::this_thread::sleep_until(deadline);
    }

    return(result);
}

uint16_t AsusOmniParseAzothPID(const unsigned char* reply)
{
    /*-----------------------------------------------------*\
    | 01 A0 00 <count> 00, then per device PID low, PID     |
    | high, control report ID, event report ID              |
    \*-----------------------------------------------------*/
    if(reply[0] != ASUS_OMNI_REPORT_ID_RECEIVER || reply[1] != 0xA0)
    {
        return(0);
    }

    int count = reply[3];

    /*-----------------------------------------------------*\
    | No capture shows two devices, so the record spacing   |
    | is unknown                                            |
    \*-----------------------------------------------------*/
    for(int spacing = 4; spacing <= 5; spacing++)
    {
        if(5 + count * spacing > ASUS_OMNI_REPORT_SIZE)
        {
            break;
        }

        for(int i = 0; i < count; i++)
        {
            const unsigned char*    record  = &reply[5 + i * spacing];
            uint16_t                pid     = (uint16_t)(record[0] | (record[1] << 8));

            if((pid == AURA_ROG_AZOTH_USB_PID || pid == AURA_ROG_AZOTH_2_4_PID) && record[2] == ASUS_OMNI_REPORT_ID_KEYBOARD)
            {
                return(pid);
            }
        }
    }

    return(0);
}

uint16_t AsusOmniIdentifyAzoth(const char* receiver_path)
{
    hid_device* dev = hid_open_path(receiver_path);

    if(!dev)
    {
        LOG_WARNING("[ASUS Omni Receiver] Could not open the receiver channel");
        return(0);
    }

    unsigned char command[ASUS_OMNI_REPORT_SIZE] = { ASUS_OMNI_REPORT_ID_RECEIVER, 0xA0 };
    unsigned char reply[ASUS_OMNI_REPORT_SIZE];

    int result = AsusOmniTransfer(dev, command, reply, ASUS_OMNI_QUERY_TIMEOUT_MS);

    hid_close(dev);

    if(result != ASUS_OMNI_RESULT_OK)
    {
        /*-------------------------------------------------*\
        | Only the header: another program's serial number  |
        | reply can be the last report read                 |
        \*-------------------------------------------------*/
        LOG_WARNING("[ASUS Omni Receiver] No identity reply (last report %02X %02X %02X), not registering", reply[0], reply[1], reply[2]);
        return(0);
    }

    uint16_t    azoth_pid = AsusOmniParseAzothPID(reply);
    char        raw[16 * 3 + 1];

    for(int i = 0; i < 16; i++)
    {
        snprintf(raw + i * 3, 4, "%02X ", reply[i]);
    }

    LOG_WARNING("[ASUS Omni Receiver] Identity reply %s- first PID %02X%02X, %s", raw, reply[6], reply[5], azoth_pid ? "Azoth found" : "no known Azoth, not registering");

    return(azoth_pid);
}

std::string AsusOmniKeyboardPath(const hid_device_info* receiver)
{
    /*-----------------------------------------------------*\
    | On a hotplug the keyboard collection can show up      |
    | after the receiver collection                         |
    \*-----------------------------------------------------*/
    for(int attempt = 0; attempt < 10; attempt++)
    {
        if(attempt > 0)
        {
            std::this_thread::sleep_for(50ms);
        }

        hid_device_info*    list        = hid_enumerate(receiver->vendor_id, receiver->product_id);
        std::string         path;
        int                 receivers   = 0;
        int                 keyboards   = 0;
        bool                same_node   = false;

        for(hid_device_info* info = list; info != nullptr; info = info->next)
        {
            if(info->interface_number != receiver->interface_number)
            {
                continue;
            }

            if(info->usage_page == ASUS_OMNI_USAGE_PAGE_RECEIVER)
            {
                receivers++;
            }
            else if(info->usage_page == ASUS_OMNI_USAGE_PAGE_KEYBOARD)
            {
                keyboards++;
                path        = info->path;
                same_node  |= (path == receiver->path);
            }
        }

        hid_free_enumeration(list);

        /*-------------------------------------------------*\
        | Linux and macOS have one node for all collections |
        \*-------------------------------------------------*/
        if(same_node)
        {
            return(receiver->path);
        }

        if(receivers > 1 || keyboards > 1)
        {
            LOG_WARNING("[ASUS Omni Receiver] %d receivers connected, cannot tell their keyboard channels apart, not registering", receivers);
            return("");
        }

        if(keyboards == 1)
        {
            return(path);
        }
    }

    LOG_WARNING("[ASUS Omni Receiver] Keyboard channel not found, not registering");

    return("");
}
