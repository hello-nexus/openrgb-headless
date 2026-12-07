/*---------------------------------------------------------*\
| CorsairPeripheralV2Release.h                              |
|                                                           |
|   Packet logic for handing a Corsair V2 peripheral back   |
|   to hardware mode without building a controller, for a   |
|   device whose detector is disabled                       |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "CorsairPeripheralV2Controller.h"

/*---------------------------------------------------------*\
| Sizes of their own: a header included after this one      |
|   (CorsairPeripheralV2HardwareController.h) redefines     |
|   CORSAIR_V2_WRITE_SIZE to the full packet size           |
\*---------------------------------------------------------*/
#define CORSAIR_V2_RELEASE_REPORT_SIZE  65
#define CORSAIR_V2_RELEASE_MAX_SIZE     1025

/*---------------------------------------------------------*\
| Property holding the device's own PID behind a receiver   |
\*---------------------------------------------------------*/
#define CORSAIR_V2_RELEASE_PID_PROPERTY 0x12

/*---------------------------------------------------------*\
| Write command and read behavior for a detector PID: the   |
|   same choice the controller constructor makes            |
\*---------------------------------------------------------*/
static inline uint8_t CorsairV2ReleaseWriteCmd(uint16_t pid, bool* skip_reads)
{
    *skip_reads = false;

    switch(pid)
    {
        case CORSAIR_SLIPSTREAM_WIRELESS_PID1:
        case CORSAIR_SLIPSTREAM_WIRELESS_V2_PID1:
        case CORSAIR_SLIPSTREAM_WIRELESS_PID2:
        case CORSAIR_SLIPSTREAM_M75_PID:
        case CORSAIR_SLIPSTREAM_IRONCLAW_SE_PID:
            return(CORSAIR_V2_WRITE_WIRELESS_ID);

        case CORSAIR_K57_RGB_WIRED_PID:
            *skip_reads = true;
            return(0x80);

        default:
            return(CORSAIR_V2_WRITE_WIRED_ID);
    }
}

/*---------------------------------------------------------*\
| GET or SET of one property, zero padded to buffer_size    |
\*---------------------------------------------------------*/
static inline void CorsairV2BuildPropertyPacket(uint8_t* buffer, std::size_t buffer_size, uint8_t write_cmd, uint8_t cmd, uint8_t property, uint8_t value)
{
    memset(buffer, 0, buffer_size);

    buffer[1]   = write_cmd;
    buffer[2]   = cmd;
    buffer[3]   = property;
    buffer[5]   = value;
}

/*---------------------------------------------------------*\
| Only a reply that answers without error and reads         |
|   hardware mode makes the SET unnecessary: the device is  |
|   one a daemon held, so anything else gets the hand-back  |
|   its destructor would have sent                          |
\*---------------------------------------------------------*/
static inline bool CorsairV2ReleaseNeeded(const uint8_t* reply, int reply_len)
{
    if(reply_len < 4 || reply[2] != 0)
    {
        return(true);
    }

    return(reply[3] != CORSAIR_V2_MODE_HW);
}

/*---------------------------------------------------------*\
| Write size of the SET, as the constructor picks it: the   |
|   device list's packet size (zero if the PID is not in    |
|   the list), raised to the reply's report length          |
\*---------------------------------------------------------*/
static inline uint16_t CorsairV2ReleasePacketSize(int reply_len, uint16_t list_pkt_size)
{
    int size = (list_pkt_size > CORSAIR_V2_RELEASE_REPORT_SIZE) ? list_pkt_size : CORSAIR_V2_RELEASE_REPORT_SIZE;

    if(reply_len + 1 > size)
    {
        size = reply_len + 1;
    }

    return((uint16_t)((size < CORSAIR_V2_RELEASE_MAX_SIZE) ? size : CORSAIR_V2_RELEASE_MAX_SIZE));
}

/*---------------------------------------------------------*\
| Value of a GET reply, valid only without an error code    |
\*---------------------------------------------------------*/
static inline bool CorsairV2ReleaseReadValue(const uint8_t* reply, int reply_len, unsigned int* value)
{
    if(reply_len < 7 || reply[2] != 0)
    {
        return(false);
    }

    *value = (unsigned int)(reply[6] << 24 | reply[5] << 16 | reply[4] << 8 | reply[3]);

    return(true);
}
