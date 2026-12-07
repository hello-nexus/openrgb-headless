/*---------------------------------------------------------*\
| ReleaseOnExitTest.cpp                                     |
|                                                           |
|   Checks the pure parts of handing devices back to their  |
|   firmware: the held device list a later daemon reads to  |
|   release a device an earlier one never released, the     |
|   Corsair V2 render mode packets and reply decision, and  |
|   the share of a graceful exit budget kept for release.   |
|                                                           |
|   Build from the repository root:                         |
|     c++ -std=c++17 $(INCPATH of the generated Makefile)  |
|       tests/ReleaseOnExitTest.cpp HeldDevices.cpp         |
|     The other headers are used inline only, so no other   |
|     object needs to be linked.                            |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include "HeldDevices.h"
#include "NetworkServer.h"
#include "CorsairPeripheralV2Release.h"

static int failures = 0;

#define CHECK(cond)                                                                 \
    do                                                                              \
    {                                                                               \
        if(!(cond))                                                                 \
        {                                                                           \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                          \
            failures++;                                                             \
        }                                                                           \
    } while(0)

static void TestHeldDevicesMigration()
{
    /*-----------------------------------------------------*\
    | No list yet: every excluded device is released once   |
    | in this process, and never twice                      |
    \*-----------------------------------------------------*/
    HeldDevices held;
    bool        changed;

    held.Load(nullptr);

    CHECK(held.IsMigrating());
    CHECK(held.TakeForRelease("path-a", &changed));
    CHECK(!changed);
    CHECK(!held.TakeForRelease("path-a", &changed));
    CHECK(held.TakeForRelease("path-b", &changed));

    /*-----------------------------------------------------*\
    | A malformed document migrates the same way            |
    \*-----------------------------------------------------*/
    nlohmann::json malformed = nlohmann::json::array();

    held.Load(&malformed);

    CHECK(held.IsMigrating());
}

static void TestHeldDevicesFromList()
{
    HeldDevices     held;
    bool            changed;
    nlohmann::json  document;

    document["version"]             = 1;
    document["devices"]["path-a"]   = "Corsair Dark Core RGB Pro (Wired)";
    document["devices"]["path-b"]   = 5;

    held.Load(&document);

    CHECK(!held.IsMigrating());

    /*-----------------------------------------------------*\
    | Only a listed device is released, its entry is        |
    | consumed, and the release happens once                |
    \*-----------------------------------------------------*/
    CHECK(!held.TakeForRelease("path-c", &changed));
    CHECK(!changed);
    CHECK(!held.TakeForRelease("path-b", &changed));
    CHECK(held.TakeForRelease("path-a", &changed));
    CHECK(changed);
    CHECK(!held.ToJson()["devices"].contains("path-a"));
    CHECK(!held.TakeForRelease("path-a", &changed));

    /*-----------------------------------------------------*\
    | Mark and Forget report a change only when the list    |
    | changes, and survive a round trip                     |
    \*-----------------------------------------------------*/
    CHECK(held.Mark("path-d", "Corsair K70 CORE RGB"));
    CHECK(!held.Mark("path-d", "Corsair K70 CORE RGB"));
    CHECK(held.Mark("path-d", "Corsair K70 RGB PRO"));

    nlohmann::json  saved = held.ToJson();
    HeldDevices     reloaded;

    reloaded.Load(&saved);

    CHECK(!reloaded.IsMigrating());
    CHECK(reloaded.ToJson()["devices"]["path-d"] == "Corsair K70 RGB PRO");
    CHECK(reloaded.Forget("path-d"));
    CHECK(!reloaded.Forget("path-d"));

    /*-----------------------------------------------------*\
    | A device released and then taken again in the same    |
    | process is listed again, but not released twice       |
    \*-----------------------------------------------------*/
    CHECK(reloaded.Mark("path-e", "Corsair M65 RGB ULTRA"));
    CHECK(reloaded.TakeForRelease("path-e", &changed));
    CHECK(reloaded.Mark("path-e", "Corsair M65 RGB ULTRA"));
    CHECK(!reloaded.TakeForRelease("path-e", &changed));
}

static void TestCorsairV2Packets()
{
    bool    skip_reads;

    CHECK(CorsairV2ReleaseWriteCmd(CORSAIR_DARK_CORE_RGB_PRO_WIRED_PID, &skip_reads) == CORSAIR_V2_WRITE_WIRED_ID);
    CHECK(!skip_reads);
    CHECK(CorsairV2ReleaseWriteCmd(CORSAIR_SLIPSTREAM_WIRELESS_PID1, &skip_reads) == CORSAIR_V2_WRITE_WIRELESS_ID);
    CHECK(!skip_reads);
    CHECK(CorsairV2ReleaseWriteCmd(CORSAIR_K57_RGB_WIRED_PID, &skip_reads) == 0x80);
    CHECK(skip_reads);

    /*-----------------------------------------------------*\
    | The SET is the one the controller destructor sends    |
    \*-----------------------------------------------------*/
    uint8_t packet[CORSAIR_V2_PACKET_SIZE];

    memset(packet, 0xAA, sizeof(packet));
    CorsairV2BuildModePacket(packet, CORSAIR_V2_WRITE_SIZE, CORSAIR_V2_WRITE_WIRED_ID, CORSAIR_V2_CMD_SET, CORSAIR_V2_MODE_HW);

    CHECK(packet[0] == 0x00);
    CHECK(packet[1] == 0x08);
    CHECK(packet[2] == 0x01);
    CHECK(packet[3] == 0x03);
    CHECK(packet[4] == 0x00);
    CHECK(packet[5] == 0x01);
    CHECK(packet[CORSAIR_V2_WRITE_SIZE - 1] == 0x00);
    CHECK(packet[CORSAIR_V2_WRITE_SIZE] == 0xAA);

    /*-----------------------------------------------------*\
    | Only a clean reply reading hardware mode skips the    |
    | SET; the field reply reads 2 (software)               |
    \*-----------------------------------------------------*/
    uint8_t software_reply[8]   = { 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00 };
    uint8_t hardware_reply[8]   = { 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    uint8_t error_reply[8]      = { 0x00, 0x02, 0x05, 0x01, 0x00, 0x00, 0x00, 0x00 };

    CHECK(CorsairV2ReleaseNeeded(software_reply, 64));
    CHECK(!CorsairV2ReleaseNeeded(hardware_reply, 64));
    CHECK(CorsairV2ReleaseNeeded(error_reply, 64));
    CHECK(CorsairV2ReleaseNeeded(hardware_reply, 0));
    CHECK(CorsairV2ReleaseNeeded(hardware_reply, -1));

    CHECK(CorsairV2ReleasePacketSize(-1) == CORSAIR_V2_WRITE_SIZE);
    CHECK(CorsairV2ReleasePacketSize(64) == CORSAIR_V2_WRITE_SIZE);
    CHECK(CorsairV2ReleasePacketSize(1024) == CORSAIR_V2_PACKET_SIZE);
    CHECK(CorsairV2ReleasePacketSize(4096) == CORSAIR_V2_PACKET_SIZE);
}

static void TestReleaseReserve()
{
    /*-----------------------------------------------------*\
    | The service's 750 ms deadline less its 250 ms margin  |
    | sends about 480 ms                                    |
    \*-----------------------------------------------------*/
    CHECK(NexusGracefulExitReleaseReserveMs(480) == 150);
    CHECK(NexusGracefulExitReleaseReserveMs(1000) == 150);
    CHECK(NexusGracefulExitReleaseReserveMs(300) == 100);
    CHECK(NexusGracefulExitReleaseReserveMs(50) == 16);
    CHECK(NexusGracefulExitReleaseReserveMs(0) == 0);
}

int main()
{
    TestHeldDevicesMigration();
    TestHeldDevicesFromList();
    TestCorsairV2Packets();
    TestReleaseReserve();

    if(failures == 0)
    {
        printf("all passed\n");
    }

    return failures == 0 ? 0 : 1;
}
