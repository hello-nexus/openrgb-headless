/*---------------------------------------------------------*\
| NexusDpiStages.h                                          |
|                                                           |
|   DPI stage access for mice whose stages the host keeps,  |
|   served over the Nexus SDK packets.  The packet bodies   |
|   are documented in                                       |
|   Controllers/CorsairPeripheralV2Controller/              |
|   CorsairPeripheralV2Dpi.h.                               |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <vector>

class NexusDpiDevice
{
public:
    virtual ~NexusDpiDevice() {}

    /*-----------------------------------------------------*\
    | False when this controller handles no host DPI        |
    \*-----------------------------------------------------*/
    virtual bool NexusDpiAvailable() = 0;
    virtual bool NexusDpiGetInfo(std::vector<unsigned char>& payload) = 0;
    virtual bool NexusDpiSetStages(const unsigned char* payload, unsigned int size) = 0;
};
