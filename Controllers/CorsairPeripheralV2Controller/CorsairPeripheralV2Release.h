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
| Write command and read behaviour for a detector PID: the  |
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
| GET or SET of the render mode property (0x03), zero       |
|   padded to buffer_size (at least 6)                      |
\*---------------------------------------------------------*/
static inline void CorsairV2BuildModePacket(uint8_t* buffer, std::size_t buffer_size, uint8_t write_cmd, uint8_t cmd, uint8_t mode)
{
    memset(buffer, 0, buffer_size);

    buffer[1]   = write_cmd;
    buffer[2]   = cmd;
    buffer[3]   = CORSAIR_V2_VALUE_MODE;
    buffer[5]   = mode;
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
| A device with reports longer than 64 bytes takes writes   |
|   of its full report length, as in the constructor        |
\*---------------------------------------------------------*/
static inline uint16_t CorsairV2ReleasePacketSize(int reply_len)
{
    if(reply_len + 1 <= CORSAIR_V2_WRITE_SIZE)
    {
        return(CORSAIR_V2_WRITE_SIZE);
    }

    return((uint16_t)((reply_len + 1 < CORSAIR_V2_PACKET_SIZE) ? (reply_len + 1) : CORSAIR_V2_PACKET_SIZE));
}
