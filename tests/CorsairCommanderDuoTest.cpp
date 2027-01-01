/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <vector>
#include "DetectionManager.h"
#include "RGBController_CorsairCommanderCore.h"

using namespace std::chrono_literals;
using Bytes = std::vector<unsigned char>;

DetectedControllers DetectCorsairCommanderCoreControllers(hid_device_info* info, const std::string& name);

static int failures = 0;
#define CHECK(c) do { if(!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while(0)

struct hid_device_
{
    std::mutex              mutex;
    std::condition_variable changed;
    std::deque<Bytes>       replies;
    std::vector<Bytes>      sent;
    unsigned char           endpoint[2]{};
    bool                    populated = false;
    bool                    reject_mode = false;
    int                     lost_wake_replies = 0;
    bool                    closed = false;
    Bytes                   duty;

    Bytes Read(unsigned char resource) const
    {
        // The probe pair and idle speed payloads are from a standalone USB Duo.
        switch(resource)
        {
        case 0x21: return {0x10, 0, 2, 0, 0x2D, 1, 0, 0x14, 1};
        case 0x17: return populated ? Bytes{6, 0, 2, 0x35, 3, 0, 0} : Bytes{6, 0, 2, 0, 0, 0, 0};
        case 0x1A: return populated ? Bytes{9, 0, 2, 3, 3} : Bytes{};
        case 0x20: return populated ? Bytes{15, 0, 2, 2, 0, 8, 0, 2, 0, 12, 0} : Bytes{15, 0, 2};
        default:   return {};
        }
    }

    bool WaitForDuty(const Bytes& expected)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, 3s, [&]{ return duty == expected; });
    }
};

static hid_device* pending_device = nullptr;

extern "C"
{
    hid_device* HID_API_EXPORT_CALL hid_open_path(const char*) { return pending_device; }

    int HID_API_EXPORT_CALL hid_write(hid_device* dev, const unsigned char* data, size_t length)
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        dev->sent.emplace_back(data, data + length);
        unsigned char cmd = data[2];
        unsigned char handle = data[3];
        Bytes reply(length - 1, 0);
        reply[1] = cmd;
        if(dev->lost_wake_replies > 0 && cmd == 1 && handle == 3 && data[5] == 2)
        {
            dev->lost_wake_replies--;
            return (int)length;
        }
        if(dev->reject_mode && cmd == 1 && handle == 3 && data[5] == 2)
        {
            reply[2] = 1;
        }
        else if(cmd == 0x0D && handle < 2)
        {
            dev->endpoint[handle] = data[4];
        }
        else if(cmd == 0x08 && handle < 2)
        {
            auto payload = dev->Read(dev->endpoint[handle]);
            std::copy(payload.begin(), payload.end(), reply.begin() + 3);
        }
        else if(cmd == 0x06 && handle == 1 && dev->endpoint[handle] == 0x18)
        {
            dev->duty.assign(data + 4, data + 19);
        }
        dev->replies.push_back(reply);
        dev->changed.notify_all();
        return (int)length;
    }

    int HID_API_EXPORT_CALL hid_read_timeout(hid_device* dev, unsigned char* data, size_t length, int)
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        if(dev->replies.empty()) return 0;
        const auto& reply = dev->replies.front();
        size_t n = std::min(length, reply.size());
        std::copy_n(reply.begin(), n, data);
        dev->replies.pop_front();
        return (int)n;
    }

    int HID_API_EXPORT_CALL hid_read(hid_device* dev, unsigned char* data, size_t length)
    {
        return hid_read_timeout(dev, data, length, 0);
    }

    void HID_API_EXPORT_CALL hid_close(hid_device* dev) { dev->closed = true; }
}

static bool Starts(const Bytes& data, const Bytes& prefix)
{
    return data.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), data.begin());
}

static Bytes Status(RGBController_CorsairCommanderCore& rgb, hid_device& dev)
{
    auto deadline = std::chrono::steady_clock::now() + 4s;
    Bytes status;
    while(rgb.NexusCoolingGetStatus(status) && status.size() > 1 && !status[1])
    {
        std::unique_lock<std::mutex> lock(dev.mutex);
        if(dev.changed.wait_until(lock, deadline) == std::cv_status::timeout) break;
    }
    return status;
}

static void TestDuo(bool populated)
{
    hid_device dev;
    dev.populated = populated;
    {
        RGBController_CorsairCommanderCore rgb(new CorsairCommanderCoreController(&dev, "sim", 0x0C56, "Corsair Commander Duo"));
        CHECK(rgb.GetZoneCount() == 2);
        CHECK(rgb.GetZoneName(0) == "ARGB Channel 1" && rgb.GetZoneName(1) == "ARGB Channel 2");
        CHECK(rgb.GetZoneLEDsCount(0) == (populated ? 8u : 0u));
        CHECK(rgb.GetZoneLEDsCount(1) == (populated ? 12u : 0u));
        CHECK(rgb.GetZoneLEDsMax(0) == 50 && rgb.GetZoneLEDsMax(1) == 50);
        CHECK(rgb.GetZoneFlags(0) & ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE);

        Bytes status = Status(rgb, dev);
        CHECK(Starts(status, {1, 1, 0x56, 0x0C}));
        CHECK(status.size() == 22);
        if(status.size() == 22)
        {
            Bytes sensors(status.begin() + 6, status.end());
            CHECK(sensors == (populated
                ? Bytes{2, 1, 0x35, 3, 0xFF, 1, 0, 0, 0xFF, 2, 1, 0x2D, 1, 1, 0x14, 1}
                : Bytes{2, 0, 0, 0, 0xFF, 0, 0, 0, 0xFF, 2, 1, 0x2D, 1, 1, 0x14, 1}));
        }
        {
            std::lock_guard<std::mutex> lock(dev.mutex);
            CHECK(dev.duty.empty());
        }
        if(populated)
        {
            Bytes bad = {1, 1, 2, 100};
            CHECK(!rgb.NexusCoolingSetDuties(bad.data(), (unsigned int)bad.size()));
            Bytes duties = {1, 2, 0, 21, 1, 65};
            CHECK(rgb.NexusCoolingSetDuties(duties.data(), (unsigned int)duties.size()));
            CHECK(dev.WaitForDuty({11, 0, 0, 0, 7, 0, 2, 0, 0, 21, 0, 1, 0, 65, 0}));
            Bytes release = {1, 0};
            CHECK(rgb.NexusCoolingSetDuties(release.data(), (unsigned int)release.size()));
            CHECK(dev.WaitForDuty({11, 0, 0, 0, 7, 0, 2, 0, 0, 50, 0, 1, 0, 50, 0}));

            rgb.ResizeZone(0, 51);
            rgb.ResizeZone(1, 50);
            CHECK(rgb.GetLEDCount() == 100 && rgb.GetZoneStartIndex(1) == 50);
            rgb.SetAllZoneColors(0, ToRGBColor(1, 2, 3));
            rgb.SetAllZoneColors(1, ToRGBColor(4, 5, 6));
            rgb.DeviceUpdateLEDs();

            auto restored = rgb.GetZone(0);
            restored.flags &= ~ZONE_FLAG_MANUALLY_CONFIGURED_SIZE;
            rgb.ConfigureZone(0, restored);
            CHECK(rgb.GetZoneLEDsCount(0) == 8 && rgb.GetZoneLEDsCount(1) == 50);
            CHECK(rgb.GetZoneStartIndex(1) == 8);
        }
    }
    bool temperatures = false, speeds = false, ports = false, lengths = false, color_open = false;
    Bytes frame;
    for(size_t i = 0; i < dev.sent.size(); i++)
    {
        const Bytes& data = dev.sent[i];
        CHECK(data.size() == 65 && Starts(data, {0, 8}));
        CHECK(!Starts(data, {0, 8, 0x0D, 0, 0x1E}));
        if(Starts(data, {0, 8, 0x0D, 1}) && (data[4] == 0x17 || data[4] == 0x21))
        {
            temperatures |= data[4] == 0x21;
            speeds |= data[4] == 0x17;
            CHECK(i + 3 < dev.sent.size() && Starts(dev.sent[i+1], {0, 8, 9, 1})
                && Starts(dev.sent[i+2], {0, 8, 8, 1}) && Starts(dev.sent[i+3], {0, 8, 5, 1, 1}));
        }
        ports |= Starts(data, {0, 8, 6, 1, 7, 0, 0, 0, 13, 0, 2, 1, 1, 1, 1});
        lengths |= Starts(data, {0, 8, 6, 1, 7, 0, 0, 0, 12, 0, 2, 50, 0, 50, 0});
        color_open |= Starts(data, {0, 8, 0x0D, 0, 0x22});
        if(Starts(data, {0, 8, 6, 0}) || Starts(data, {0, 8, 7, 0}))
        {
            CHECK(color_open && data[2] == (frame.empty() ? 6 : 7));
            frame.insert(frame.end(), data.begin() + 4, data.end());
        }
    }
    CHECK(temperatures && speeds);
    CHECK(ports == populated && lengths == populated && color_open == populated);
    if(populated)
    {
        Bytes expected = {0x2E, 1, 0, 0, 0x12, 0};
        for(int i = 0; i < 50; i++) expected.insert(expected.end(), {1, 2, 3});
        for(int i = 0; i < 50; i++) expected.insert(expected.end(), {4, 5, 6});
        expected.resize(6 * 61, 0);
        CHECK(frame == expected);
    }
    CHECK(!dev.sent.empty() && Starts(dev.sent.back(), {0, 8, 1, 3, 0, 1}));
}

static void TestDuoModeRejected()
{
    hid_device dev;
    dev.reject_mode = true;
    pending_device = &dev;
    hid_device_info info{};
    char path[] = "sim";
    info.path = path;
    info.product_id = 0x0C56;
    auto devices = DetectCorsairCommanderCoreControllers(&info, "Corsair Commander Duo");
    pending_device = nullptr;
    CHECK(devices.empty());
    for(auto device : devices) delete device;
    CHECK(dev.closed);
    CHECK(dev.sent.size() == 4 && Starts(dev.sent[3], {0, 8, 1, 3, 0, 2}));
}

static void TestDuoLostWakeReply()
{
    hid_device dev;
    dev.lost_wake_replies = 2;
    pending_device = &dev;
    hid_device_info info{};
    char path[] = "sim";
    info.path = path;
    info.product_id = 0x0C56;
    auto devices = DetectCorsairCommanderCoreControllers(&info, "Corsair Commander Duo");
    pending_device = nullptr;
    CHECK(devices.size() == 1);
    for(auto device : devices) delete device;
}

static void TestDuoLastStripOff()
{
    hid_device dev;
    dev.populated = true;
    {
        RGBController_CorsairCommanderCore rgb(new CorsairCommanderCoreController(&dev, "sim", 0x0C56, "Corsair Commander Duo"));
        rgb.ResizeZone(1, 0);
        rgb.SetAllZoneColors(0, ToRGBColor(1, 2, 3));
        rgb.DeviceUpdateLEDs();
        rgb.ResizeZone(0, 0);
        CHECK(rgb.GetLEDCount() == 0);
    }
    std::vector<Bytes> frames;
    for(const auto& data : dev.sent)
    {
        if(Starts(data, {0, 8, 6, 0})) frames.emplace_back();
        if(!frames.empty() && (Starts(data, {0, 8, 6, 0}) || Starts(data, {0, 8, 7, 0})))
        {
            frames.back().insert(frames.back().end(), data.begin() + 4, data.end());
        }
    }
    Bytes off = {62, 0, 0, 0, 0x12, 0};
    off.resize(2 * 61, 0);
    CHECK(frames.size() == 2 && Starts(frames.front(), {62, 0, 0, 0, 0x12, 0, 1, 2, 3}) && frames.back() == off);
}

static void TestCore(int pid, size_t packet_size, const char* first_zone)
{
    hid_device dev;
    {
        RGBController_CorsairCommanderCore rgb(new CorsairCommanderCoreController(&dev, "sim", pid, "Corsair Commander Core"));
        CHECK(rgb.GetZoneCount() == 7);
        CHECK(rgb.GetZoneName(0) == first_zone);
        CHECK(rgb.GetZoneName(1) == "Corsair Fan Header 1" && rgb.GetZoneLEDsMax(1) == 34);
    }
    CHECK(std::any_of(dev.sent.begin(), dev.sent.end(), [](const Bytes& data){ return Starts(data, {0, 8, 0x0D, 0, 0x1E}); }));
    for(const auto& data : dev.sent) CHECK(data.size() == packet_size);
}

int main()
{
    const unsigned char flags[] = {9, 0, 2, 3, 7};
    std::vector<bool> connected;
    using namespace CorsairCommanderCoreCooling;
    CHECK(ParseConnected(flags, sizeof(flags), connected) && connected == std::vector<bool>({false, true}));
    CHECK(ParseConnected(flags, sizeof(flags), connected, DUO_CONNECTED_FLAG) && connected == std::vector<bool>({true, false}));
    TestDuoModeRejected();
    TestDuoLostWakeReply();
    TestDuoLastStripOff();
    TestDuo(false);
    TestDuo(true);
    TestCore(0x0C32, 65, "Pump");
    TestCore(0x0C2A, 385, "Corsair RGB Header");
    return failures ? 1 : 0;
}
