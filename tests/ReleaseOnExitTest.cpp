/*---------------------------------------------------------*\
| ReleaseOnExitTest.cpp                                     |
|                                                           |
|   Checks the pure parts of handing devices back to their  |
|   firmware: the graceful exit request and its budget      |
|   split, the release groups, the held device list a later |
|   daemon reads to release a device an earlier one never   |
|   released, the Corsair V2 hand-back packets, the exit    |
|   code of a release and the released devices setting.    |
|                                                           |
|   Build from the repository root:                         |
|     c++ -std=c++17 (INCPATH of the generated Makefile)    |
|       tests/ReleaseOnExitTest.cpp HeldDevices.cpp         |
|   The other headers are used inline only, so no other     |
|   object needs to be linked.                              |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstdio>
#include <vector>
#include "ExitRelease.h"
#include "HeldDevices.h"
#include "CorsairPeripheralV2Release.h"
#include "CorsairPeripheralV2HardwareController.h"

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

#define DEFAULT_MS  1000
#define MIN_MS      50
#define MAX_MS      10000
#define NOW_S       1700000000

static std::vector<unsigned char> Body(std::vector<uint32_t> fields)
{
    std::vector<unsigned char> body;

    for(uint32_t field : fields)
    {
        for(int byte_idx = 0; byte_idx < 4; byte_idx++)
        {
            body.push_back((unsigned char)(field >> (8 * byte_idx)));
        }
    }

    return(body);
}

static void TestRequest()
{
    /*-----------------------------------------------------*\
    | No body and a budget-only body are the old drain-only |
    | request: no flags, so no budget is held back          |
    \*-----------------------------------------------------*/
    nexus_graceful_exit_request request = NexusParseGracefulExitRequest(nullptr, 0, DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.budget_ms == DEFAULT_MS);
    CHECK(request.flags == 0);
    CHECK(NexusGracefulExitReleaseReserveMs(request) == 0);

    std::vector<unsigned char> budget_only = Body({ 1750 });

    request = NexusParseGracefulExitRequest(budget_only.data(), (unsigned int)budget_only.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.budget_ms == 1750);
    CHECK((request.flags & NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS) == 0);
    CHECK(NexusGracefulExitReleaseReserveMs(request) == 0);

    /*-----------------------------------------------------*\
    | An explicit zero flags field is the same              |
    \*-----------------------------------------------------*/
    std::vector<unsigned char> no_release = Body({ 1750, 0 });

    request = NexusParseGracefulExitRequest(no_release.data(), (unsigned int)no_release.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.flags == 0);
    CHECK(NexusGracefulExitReleaseReserveMs(request) == 0);

    /*-----------------------------------------------------*\
    | The release request the service sends on control off |
    | and uninstall: half the budget is kept for release    |
    \*-----------------------------------------------------*/
    std::vector<unsigned char> with_release = Body({ 1750, NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS });

    request = NexusParseGracefulExitRequest(with_release.data(), (unsigned int)with_release.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.budget_ms == 1750);
    CHECK((request.flags & NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS) != 0);
    CHECK(NexusGracefulExitReleaseReserveMs(request) == 875);

    /*-----------------------------------------------------*\
    | A flags field cut short is ignored, and the budget is |
    | held to its range                                     |
    \*-----------------------------------------------------*/
    std::vector<unsigned char> short_flags = Body({ 20000, NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS });

    short_flags.pop_back();

    request = NexusParseGracefulExitRequest(short_flags.data(), (unsigned int)short_flags.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.budget_ms == MAX_MS);
    CHECK(request.flags == 0);

    std::vector<unsigned char> tiny = Body({ 1, NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS });

    request = NexusParseGracefulExitRequest(tiny.data(), (unsigned int)tiny.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(request.budget_ms == MIN_MS);
    CHECK(NexusGracefulExitReleaseReserveMs(request) == MIN_MS / 2);
}

static void TestGroups()
{
    CHECK(ExitReleaseGroupKey("hid-path", "HID: hid-path", "a") == ExitReleaseGroupKey("hid-path", "", "b"));
    CHECK(ExitReleaseGroupKey("hid-path", "", "a") != ExitReleaseGroupKey("other-path", "", "a"));

    /*-----------------------------------------------------*\
    | Devices on one I2C bus share a group, other buses and |
    | network or serial devices get their own               |
    \*-----------------------------------------------------*/
    CHECK(ExitReleaseGroupKey("", "I2C: PIIX4, address 0x70", "a") == ExitReleaseGroupKey("", "I2C: PIIX4, address 0x71", "b"));
    CHECK(ExitReleaseGroupKey("", "I2C: PIIX4, address 0x70", "a") != ExitReleaseGroupKey("", "I2C: NVIDIA, address 0x70", "a"));
    CHECK(ExitReleaseGroupKey("", "IP: 10.0.0.2", "a") != ExitReleaseGroupKey("", "IP: 10.0.0.3", "a"));
    CHECK(ExitReleaseGroupKey("", "DMX: COM3", "a") == ExitReleaseGroupKey("", "DMX: COM3", "b"));
    CHECK(ExitReleaseGroupKey("", "", "a") != ExitReleaseGroupKey("", "", "b"));
}

static void TestHeldOnly()
{
    /*-----------------------------------------------------*\
    | No list, or a malformed one, releases nothing         |
    \*-----------------------------------------------------*/
    HeldDevices     held;
    nlohmann::json  malformed = nlohmann::json::array();

    held.Load(nullptr, NOW_S);
    CHECK(!held.TakeForRelease("path-a"));

    held.Load(&malformed, NOW_S);
    CHECK(!held.TakeForRelease("path-a"));

    /*-----------------------------------------------------*\
    | A listed device is released once and its entry is     |
    | consumed; an unlisted or malformed entry never is     |
    \*-----------------------------------------------------*/
    nlohmann::json document;

    document["devices"]["path-a"]["detector"]   = "Corsair Dark Core RGB Pro (Wired)";
    document["devices"]["path-a"]["seen"]       = NOW_S;
    document["devices"]["path-b"]               = "old format";

    held.Load(&document, NOW_S);

    CHECK(held.Size() == 1);
    CHECK(!held.TakeForRelease("path-c"));
    CHECK(!held.TakeForRelease("path-b"));
    CHECK(held.TakeForRelease("path-a"));
    CHECK(!held.ToJson()["devices"].contains("path-a"));
    CHECK(!held.TakeForRelease("path-a"));

    /*-----------------------------------------------------*\
    | Taken again and released in the same process: listed  |
    | again, but not released twice                         |
    \*-----------------------------------------------------*/
    held.Mark("path-a", "Corsair Dark Core RGB Pro (Wired)", NOW_S);
    CHECK(held.Size() == 1);
    CHECK(!held.TakeForRelease("path-a"));
}

static void TestUnwritableList()
{
    /*-----------------------------------------------------*\
    | When the consumed entry cannot be saved the device is |
    | not released, so a list that stays on disk unchanged  |
    | never releases in any later process either            |
    \*-----------------------------------------------------*/
    nlohmann::json disk;

    disk["devices"]["path-a"]["detector"]   = "Corsair K70 CORE RGB";
    disk["devices"]["path-a"]["seen"]       = NOW_S;

    for(int process = 0; process < 3; process++)
    {
        HeldDevices held;

        held.SetSaver([](const nlohmann::json&) { return(false); });
        held.Load(&disk, NOW_S);

        CHECK(!held.TakeForRelease("path-a"));
    }

    /*-----------------------------------------------------*\
    | A failed removal stays listed: a later save in the    |
    | same process (another device marked) keeps the entry  |
    \*-----------------------------------------------------*/
    {
        HeldDevices     held;
        bool            writable    = false;
        nlohmann::json  saved       = disk;

        held.SetSaver([&](const nlohmann::json& document) { if(writable) { saved = document; } return(writable); });
        held.Load(&disk, NOW_S);

        CHECK(!held.TakeForRelease("path-a"));
        CHECK(held.Size() == 1);

        writable = true;
        held.Mark("path-b", "Corsair K70 CORE RGB", NOW_S);

        CHECK(saved["devices"].contains("path-a"));
        CHECK(saved["devices"].contains("path-b"));
    }

    /*-----------------------------------------------------*\
    | A writable list releases once, then never again       |
    \*-----------------------------------------------------*/
    int releases = 0;

    for(int process = 0; process < 3; process++)
    {
        HeldDevices held;

        held.SetSaver([&disk](const nlohmann::json& saved) { disk = saved; return(true); });
        held.Load(&disk, NOW_S);

        if(held.TakeForRelease("path-a"))
        {
            releases++;
        }
    }

    CHECK(releases == 1);
}

static void TestPrune()
{
    HeldDevices held;
    int         saves = 0;

    held.SetSaver([&saves](const nlohmann::json&) { saves++; return(true); });

    /*-----------------------------------------------------*\
    | Seen inside the refresh interval: nothing rewritten   |
    \*-----------------------------------------------------*/
    held.Mark("path-a", "Corsair M65 RGB ULTRA", NOW_S);
    held.Mark("path-a", "Corsair M65 RGB ULTRA", NOW_S + 1);
    CHECK(saves == 1);

    held.Mark("path-a", "Corsair M65 RGB ULTRA", NOW_S + HELD_DEVICES_SEEN_REFRESH_S);
    CHECK(saves == 2);

    /*-----------------------------------------------------*\
    | An entry not seen past the maximum age is dropped on  |
    | load, and the list never grows past its cap           |
    \*-----------------------------------------------------*/
    nlohmann::json document;

    document["devices"]["stale"]["detector"]    = "Corsair K55 RGB PRO";
    document["devices"]["stale"]["seen"]        = NOW_S - HELD_DEVICES_MAX_AGE_S - 1;
    document["devices"]["fresh"]["detector"]    = "Corsair K55 RGB PRO";
    document["devices"]["fresh"]["seen"]        = NOW_S - 1;

    held.Load(&document, NOW_S);

    CHECK(held.Size() == 1);
    CHECK(held.ToJson()["devices"].contains("fresh"));

    for(int path_idx = 0; path_idx < HELD_DEVICES_MAX_ENTRIES + 10; path_idx++)
    {
        held.Mark("path-" + std::to_string(path_idx), "Corsair K55 RGB PRO", NOW_S + path_idx);
    }

    CHECK(held.Size() == HELD_DEVICES_MAX_ENTRIES);
    CHECK(!held.ToJson()["devices"].contains("fresh"));
    CHECK(held.ToJson()["devices"].contains("path-" + std::to_string(HELD_DEVICES_MAX_ENTRIES + 9)));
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
    | The hardware controller header redefines the write    |
    | size to the full packet; the release's GET size must  |
    | not follow it                                         |
    \*-----------------------------------------------------*/
    CHECK(CORSAIR_V2_WRITE_SIZE == CORSAIR_V2_RELEASE_MAX_SIZE);
    CHECK(CORSAIR_V2_RELEASE_REPORT_SIZE == 65);

    /*-----------------------------------------------------*\
    | The SET is the one the controller destructor sends    |
    \*-----------------------------------------------------*/
    uint8_t packet[CORSAIR_V2_RELEASE_MAX_SIZE];

    memset(packet, 0xAA, sizeof(packet));
    CorsairV2BuildPropertyPacket(packet, CORSAIR_V2_RELEASE_REPORT_SIZE, CORSAIR_V2_WRITE_WIRED_ID, CORSAIR_V2_CMD_SET, CORSAIR_V2_VALUE_MODE, CORSAIR_V2_MODE_HW);

    CHECK(packet[0] == 0x00);
    CHECK(packet[1] == 0x08);
    CHECK(packet[2] == 0x01);
    CHECK(packet[3] == 0x03);
    CHECK(packet[4] == 0x00);
    CHECK(packet[5] == 0x01);
    CHECK(packet[CORSAIR_V2_RELEASE_REPORT_SIZE - 1] == 0x00);
    CHECK(packet[CORSAIR_V2_RELEASE_REPORT_SIZE] == 0xAA);

    /*-----------------------------------------------------*\
    | Only a clean reply reading hardware mode skips the    |
    | SET; the field reply reads software                   |
    \*-----------------------------------------------------*/
    uint8_t software_reply[8]   = { 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00 };
    uint8_t hardware_reply[8]   = { 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00 };
    uint8_t error_reply[8]      = { 0x00, 0x02, 0x05, 0x01, 0x00, 0x00, 0x00, 0x00 };

    CHECK(CorsairV2ReleaseNeeded(software_reply, 64));
    CHECK(!CorsairV2ReleaseNeeded(hardware_reply, 64));
    CHECK(CorsairV2ReleaseNeeded(error_reply, 64));
    CHECK(CorsairV2ReleaseNeeded(hardware_reply, 0));
    CHECK(CorsairV2ReleaseNeeded(hardware_reply, -1));

    /*-----------------------------------------------------*\
    | The PID behind a receiver comes from a clean reply     |
    \*-----------------------------------------------------*/
    uint8_t     pid_reply[8]    = { 0x00, 0x02, 0x00, 0xB5, 0x1B, 0x00, 0x00, 0x00 };
    unsigned int value          = 0;

    CHECK(CorsairV2ReleaseReadValue(pid_reply, 64, &value));
    CHECK(value == CORSAIR_M65_RGB_ULTRA_WIRELESS_PID);
    CHECK(!CorsairV2ReleaseReadValue(error_reply, 64, &value));

    /*-----------------------------------------------------*\
    | The SET size follows the device list like the         |
    | constructor, raised to the reply's report length      |
    \*-----------------------------------------------------*/
    CHECK(CorsairV2ReleasePacketSize(-1, 0) == CORSAIR_V2_RELEASE_REPORT_SIZE);
    CHECK(CorsairV2ReleasePacketSize(64, CORSAIR_V2_RELEASE_REPORT_SIZE) == CORSAIR_V2_RELEASE_REPORT_SIZE);
    CHECK(CorsairV2ReleasePacketSize(64, CORSAIR_V2_RELEASE_MAX_SIZE) == CORSAIR_V2_RELEASE_MAX_SIZE);
    CHECK(CorsairV2ReleasePacketSize(-1, CORSAIR_V2_RELEASE_MAX_SIZE) == CORSAIR_V2_RELEASE_MAX_SIZE);
    CHECK(CorsairV2ReleasePacketSize(1024, 0) == CORSAIR_V2_RELEASE_MAX_SIZE);
    CHECK(CorsairV2ReleasePacketSize(4096, 0) == CORSAIR_V2_RELEASE_MAX_SIZE);
}

static void TestReleaseExitCode()
{
    CHECK(NexusReleaseExitCode(true, 0, 0, 0) == 0);
    CHECK(NexusReleaseExitCode(true, 0, 0, 3) == 3);
    CHECK(NexusReleaseExitCode(false, 0, 0, 0) == NEXUS_GRACEFUL_EXIT_CODE_RELEASE_SKIPPED);
    CHECK(NexusReleaseExitCode(true, 2, 0, 0) == NEXUS_GRACEFUL_EXIT_CODE_RELEASE_SKIPPED);
    CHECK(NexusReleaseExitCode(true, 2, 0, 3) == NEXUS_GRACEFUL_EXIT_CODE_RELEASE_SKIPPED);
    CHECK(NexusReleaseExitCode(false, 1, 1, 0) == NEXUS_GRACEFUL_EXIT_CODE_RELEASE_CUT);
}

static void TestReleasedDevices()
{
    CHECK(NexusReleasedDevices(nlohmann::json::object()).empty());
    CHECK(NexusReleasedDevices(nlohmann::json()).empty());
    CHECK(NexusReleasedDevices(nlohmann::json::parse("{\"released_devices\":\"HID: a\"}")).empty());

    std::set<std::string> keys = NexusReleasedDevices(nlohmann::json::parse(
        "{\"released_devices\":["
        "{\"location\":\"HID: a\",\"name\":\"Mouse\",\"serial\":\"S1\"},"
        "{\"location\":\"\",\"name\":\"Empty\"},"
        "{\"name\":\"No location\"},"
        "\"HID: b\","
        "{\"location\":\"I2C: c\"},"
        "{\"location\":\"HID: a\",\"name\":\"Mouse\",\"serial\":\"S1\"}"
        "]}"));

    CHECK(keys.size() == 2);
    CHECK(keys.count(NexusReleasedDeviceKey("HID: a", "Mouse", "S1")) == 1);
    CHECK(keys.count(NexusReleasedDeviceKey("I2C: c", "", "")) == 1);
    CHECK(keys.count(NexusReleasedDeviceKey("HID: a", "Keyboard", "S1")) == 0);
    CHECK(keys.count(NexusReleasedDeviceKey("HID: a", "Mouse", "S2")) == 0);
}

static void TestDrainExitSelectiveRelease()
{
    /*-----------------------------------------------------*\
    | Drain-only exit with a Corsair V2 mouse reserves half |
    | the budget for its hand-back, while one without any   |
    | drain-exit controller keeps the full budget for drain |
    \*-----------------------------------------------------*/
    std::vector<unsigned char> budget_only = Body({ 1750 });
    nexus_graceful_exit_request request = NexusParseGracefulExitRequest(budget_only.data(), (unsigned int)budget_only.size(), DEFAULT_MS, MIN_MS, MAX_MS);

    CHECK(NexusGracefulExitReleaseReserveMs(request, false) == 0);
    CHECK(NexusGracefulExitReleaseReserveMs(request, true) == 875);

    /*-----------------------------------------------------*\
    | Exit release entry decision: a PC with no Corsair V2  |
    | mouse on a drain-only exit never enters release       |
    \*-----------------------------------------------------*/
    CHECK(!NexusNeedsExitRelease(false, false));
    CHECK(NexusNeedsExitRelease(false, true));
    CHECK(NexusNeedsExitRelease(true, false));
    CHECK(NexusNeedsExitRelease(true, true));

    /*-----------------------------------------------------*\
    | Selective drain exit releases only controllers whose  |
    | ReleaseOnDrainExit() is true (Corsair V2 mice); full  |
    | release still releases every controller               |
    \*-----------------------------------------------------*/
    CHECK(NexusShouldReleaseControllerOnExit(false, true));
    CHECK(!NexusShouldReleaseControllerOnExit(false, false));
    CHECK(NexusShouldReleaseControllerOnExit(true, false));
    CHECK(NexusShouldReleaseControllerOnExit(true, true));

    /*-----------------------------------------------------*\
    | Late controller registration during exit release:     |
    | selective release drops only late Corsair V2 mice and |
    | leaves late non-mouse devices untouched               |
    \*-----------------------------------------------------*/
    CHECK(!NexusShouldReleaseLateController(false, false, false));
    CHECK(!NexusShouldReleaseLateController(false, false, true));
    CHECK(!NexusShouldReleaseLateController(false, true, false));
    CHECK(!NexusShouldReleaseLateController(true, false, false));
    CHECK(NexusShouldReleaseLateController(true, false, true));
    CHECK(NexusShouldReleaseLateController(true, true, false));
    CHECK(NexusShouldReleaseLateController(true, true, true));

    /*-----------------------------------------------------*\
    | Selective partition splits released mice from kept    |
    | devices and tracks kept_paths for non-empty paths     |
    | still owned by a kept controller (e.g. a shared       |
    | wireless receiver path)                               |
    \*-----------------------------------------------------*/
    struct FakeController
    {
        const char* name;
        bool        release_on_drain_exit;
        std::string detection_path;
    };

    std::vector<FakeController> mixed = {
        { "Dark Core RGB Pro",  true,   "hid-mouse-only" },
        { "K70 Core RGB",       false,  "hid-keyboard" },
        { "Slipstream Mouse",   true,   "hid-shared-receiver" },
        { "Slipstream KB",      false,  "hid-shared-receiver" },
        { "DRAM Stick",         false,  "" },
    };

    std::vector<FakeController> to_release;
    std::vector<FakeController> remaining;
    std::set<std::string>       kept_paths;

    NexusPartitionControllersForExit(
        mixed,
        false,
        [](const FakeController& c) { return(c.release_on_drain_exit); },
        [](const FakeController& c) { return(c.detection_path); },
        to_release,
        remaining,
        kept_paths);

    CHECK(to_release.size() == 2);
    CHECK(std::string(to_release[0].name) == "Dark Core RGB Pro");
    CHECK(std::string(to_release[1].name) == "Slipstream Mouse");
    CHECK(remaining.size() == 3);
    CHECK(std::string(remaining[0].name) == "K70 Core RGB");
    CHECK(std::string(remaining[1].name) == "Slipstream KB");
    CHECK(std::string(remaining[2].name) == "DRAM Stick");
    CHECK(kept_paths.size() == 2);
    CHECK(kept_paths.count("hid-keyboard") == 1);
    CHECK(kept_paths.count("hid-shared-receiver") == 1);
    CHECK(kept_paths.count("hid-mouse-only") == 0);
    CHECK(kept_paths.count("") == 0);

    /*-----------------------------------------------------*\
    | Full release takes every controller and leaves no     |
    | kept paths                                            |
    \*-----------------------------------------------------*/
    NexusPartitionControllersForExit(
        mixed,
        true,
        [](const FakeController& c) { return(c.release_on_drain_exit); },
        [](const FakeController& c) { return(c.detection_path); },
        to_release,
        remaining,
        kept_paths);

    CHECK(to_release.size() == 5);
    CHECK(remaining.empty());
    CHECK(kept_paths.empty());

    /*-----------------------------------------------------*\
    | Drain-only exit with no Corsair V2 mice releases      |
    | nothing and keeps every controller and non-empty path |
    \*-----------------------------------------------------*/
    std::vector<FakeController> no_mice = {
        { "K70 Core RGB",       false,  "hid-keyboard" },
        { "DRAM Stick",         false,  "" },
    };

    NexusPartitionControllersForExit(
        no_mice,
        false,
        [](const FakeController& c) { return(c.release_on_drain_exit); },
        [](const FakeController& c) { return(c.detection_path); },
        to_release,
        remaining,
        kept_paths);

    CHECK(to_release.empty());
    CHECK(remaining.size() == 2);
    CHECK(kept_paths.size() == 1);
    CHECK(kept_paths.count("hid-keyboard") == 1);
}

int main()
{
    TestRequest();
    TestGroups();
    TestHeldOnly();
    TestUnwritableList();
    TestPrune();
    TestCorsairV2Packets();
    TestReleaseExitCode();
    TestReleasedDevices();
    TestDrainExitSelectiveRelease();

    if(failures == 0)
    {
        printf("all passed\n");
    }

    return failures == 0 ? 0 : 1;
}
