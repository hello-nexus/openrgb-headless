/*---------------------------------------------------------*\
| AsusOmniReceiver.h                                        |
|                                                           |
|   Transport and identity query for the ASUS ROG Omni      |
|   Receiver (0B05:1ACE)                                    |
|                                                           |
|   Protocol notes: OpenRGB issue 3558 (Mola19, Arcitec     |
|   and other contributors)                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstdint>
#include <string>
#include <hidapi.h>

#define ASUS_OMNI_REPORT_SIZE           64
#define ASUS_OMNI_REPORT_ID_RECEIVER    0x01
#define ASUS_OMNI_REPORT_ID_KEYBOARD    0x02
#define ASUS_OMNI_USAGE_PAGE_RECEIVER   0xFF02
#define ASUS_OMNI_USAGE_PAGE_KEYBOARD   0xFF00

/*---------------------------------------------------------*\
| Reply timeouts, above the slowest replies in captures     |
\*---------------------------------------------------------*/
#define ASUS_OMNI_QUERY_TIMEOUT_MS      250
#define ASUS_OMNI_WRITE_TIMEOUT_MS      100
#define ASUS_OMNI_SAVE_TIMEOUT_MS       500

/*---------------------------------------------------------*\
| Direct packets left unanswered in a row before they are   |
| paced by time, and the time per packet from then on       |
\*---------------------------------------------------------*/
#define ASUS_OMNI_MAX_TIMEOUTS          3
#define ASUS_OMNI_FIXED_PACE_MS         16

enum
{
    ASUS_OMNI_RESULT_OK,
    ASUS_OMNI_RESULT_TIMEOUT,
    ASUS_OMNI_RESULT_REFUSED,       /* FF AA, sent while the keyboard is off */
    ASUS_OMNI_RESULT_WRITE_ERROR,
    ASUS_OMNI_RESULT_READ_ERROR,
    ASUS_OMNI_RESULT_COUNT
};

/*---------------------------------------------------------*\
| Waits for the reply to a command. A timeout of 0 looks at |
| the reports already received. reply holds the last report |
| received, whatever the result, or zeros without one.      |
\*---------------------------------------------------------*/
int         AsusOmniAwaitReply(hid_device* dev, const unsigned char* command, unsigned char* reply, int timeout_ms);

/*---------------------------------------------------------*\
| Drops old replies, sends one report, waits for its reply  |
\*---------------------------------------------------------*/
int         AsusOmniTransfer(hid_device* dev, const unsigned char* command, unsigned char* reply, int timeout_ms);

/*---------------------------------------------------------*\
| PID of the Azoth paired as the receiver's keyboard, or 0  |
\*---------------------------------------------------------*/
uint16_t    AsusOmniParseAzothPID(const unsigned char* reply);

/*---------------------------------------------------------*\
| Asks the receiver what is paired. Sends nothing else.     |
\*---------------------------------------------------------*/
uint16_t    AsusOmniIdentifyAzoth(const char* receiver_path);

/*---------------------------------------------------------*\
| HID path of the keyboard channel that belongs to the      |
| receiver node, empty when it is missing or ambiguous      |
\*---------------------------------------------------------*/
std::string AsusOmniKeyboardPath(const hid_device_info* receiver);
