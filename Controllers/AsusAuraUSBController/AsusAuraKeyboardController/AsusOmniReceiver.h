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
| Reply timeouts. In captures queries answer within 100 ms, |
| lighting writes within 35 ms and a save within 115 ms.    |
\*---------------------------------------------------------*/
#define ASUS_OMNI_QUERY_TIMEOUT_MS      250
#define ASUS_OMNI_WRITE_TIMEOUT_MS      100
#define ASUS_OMNI_SAVE_TIMEOUT_MS       500

/*---------------------------------------------------------*\
| Sends one 64 byte report and waits for its reply.         |
|   Returns the reply length, or 0 on a timeout, a refusal  |
|   (FF AA, sent while the keyboard is off) or a HID error. |
\*---------------------------------------------------------*/
int         AsusOmniTransfer(hid_device* dev, const unsigned char* command, unsigned char* reply, int timeout_ms);

/*---------------------------------------------------------*\
| PID of the Azoth paired as the receiver's keyboard, or 0  |
\*---------------------------------------------------------*/
uint16_t    AsusOmniParseAzothPID(const unsigned char* reply, int length);

/*---------------------------------------------------------*\
| Asks the receiver what is paired. Sends nothing else.     |
\*---------------------------------------------------------*/
uint16_t    AsusOmniIdentifyAzoth(const char* receiver_path);

/*---------------------------------------------------------*\
| HID path of the keyboard channel that belongs to the      |
| receiver node, empty when it is missing or ambiguous      |
\*---------------------------------------------------------*/
std::string AsusOmniKeyboardPath(const hid_device_info* receiver);
