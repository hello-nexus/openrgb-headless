/*---------------------------------------------------------*\
| IroncladV3KeyboardTest.cpp                                |
|                                                           |
|   The Ironclad V3 driver against a fake keyboard: which   |
|   commands can leave it, the key order, the update cap,   |
|   and leaving a keyboard alone that does not reply        |
|                                                           |
|   Build, from the repository root, with D the folder of   |
|   the driver and the include paths of OpenRGB.pro:        |
|     c++ -std=c++17 -pthread -I tests -I $D                |
|       tests/IroncladV3KeyboardTest.cpp $D/<all .cpp>      |
|       RGBController/RGBController.cpp StringUtils.cpp     |
|       RGBController/RGBControllerKeyNames.cpp             |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "FakeHidInput.h"
#include "FakeLogManager.h"
#include "DetectionManager.h"
#include "IroncladV3KeyboardController.h"
#include "RGBController_IroncladV3Keyboard.h"

typedef std::vector<uint8_t> packet;

struct hid_device_
{
    std::mutex              mutex;
    std::vector<packet>     sent;
    FakeHidInput            input;
    std::function<int()>    delay           = []{ return(0); };
    bool                    closed          = false;
    std::atomic<int>        stall_ms        { 0 };
    std::function<packet(const packet&)> answer;
};

static int          failures    = 0;
static int          opened      = 0;
static hid_device*  next_open   = nullptr;

DetectedControllers DetectIroncladV3Keyboard(hid_device_info* info, const std::string& name);

/*---------------------------------------------------------*\
| The detector registers itself at start                    |
\*---------------------------------------------------------*/
DetectionManager* DetectionManager::get()
{
    alignas(DetectionManager) static char unused[sizeof(DetectionManager)];
    return(reinterpret_cast<DetectionManager*>(unused));
}

void DetectionManager::RegisterHIDDeviceDetector(std::string, HIDDeviceDetectorFunction, int, int, int, int, int, bool, int)
{
}

static void Check(bool ok, const char* what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    failures += ok ? 0 : 1;
}

static packet GoodAnswer(const packet& request)
{
    packet reply = request;

    if(request[3] == 0x03)
    {
        const uint8_t capabilities[7] = { 0xAA, 0x55, 0x01, 0x02, 0x03, 126, 0x10 };
        memcpy(&reply[8], capabilities, sizeof(capabilities));
    }
    return(reply);
}

extern "C"
{

int HID_API_EXPORT hid_write(hid_device* dev, const unsigned char* data, size_t length)
{
    std::lock_guard<std::mutex> lock(dev->mutex);

    if(dev->input.unplugged)
    {
        return(-1);
    }

    packet request(data, data + length);
    dev->sent.push_back(request);

    /*-----------------------------------------------------*\
    | A key report before every reply, as on platforms that |
    | open the whole interface                              |
    \*-----------------------------------------------------*/
    dev->input.Push(packet(16, 0x01), 0);

    packet reply = dev->answer(request);
    if(!reply.empty())
    {
        dev->input.Push(reply, dev->delay());
    }
    return((int)length);
}

int HID_API_EXPORT hid_read_timeout(hid_device* dev, unsigned char* data, size_t length, int milliseconds)
{
    int bytes_read = dev->input.Read(data, length, milliseconds);

    /*-----------------------------------------------------*\
    | Once, between a key report and the reply behind it    |
    \*-----------------------------------------------------*/
    if(bytes_read > 0 && milliseconds > 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(dev->stall_ms.exchange(0)));
    }
    return(bytes_read);
}

hid_device* HID_API_EXPORT hid_open_path(const char*)
{
    opened++;
    return(next_open);
}

void HID_API_EXPORT hid_close(hid_device* dev)
{
    dev->closed = true;
}

}

static void Sleep(int milliseconds)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

static std::vector<packet> Sent(hid_device_& dev)
{
    std::lock_guard<std::mutex> lock(dev.mutex);
    return(dev.sent);
}

/*---------------------------------------------------------*\
| Generous, so a stalled machine is slow and not a failure  |
\*---------------------------------------------------------*/
static bool WaitForSent(hid_device_& dev, size_t count)
{
    for(int waited = 0; waited < 10000 && Sent(dev).size() < count; waited += 5)
    {
        Sleep(5);
    }
    return(Sent(dev).size() >= count);
}

static size_t Frames(const std::vector<packet>& sent)
{
    size_t frames = 0;
    for(const packet& p : sent)
    {
        frames += (p[3] == 0x12 && p[5] == 0 && p[6] == 0) ? 1 : 0;
    }
    return(frames);
}

static bool OnlyAllowed(const std::vector<packet>& sent)
{
    for(const packet& p : sent)
    {
        if(p.size() != 64 || p[0] != 4 || (p[3] != 0x03 && p[3] != 0x12 && p[3] != 0x13))
        {
            return(false);
        }
    }
    return(true);
}

static void TestCommands()
{
    hid_device_ dev;
    dev.answer = GoodAnswer;
    IroncladV3KeyboardController controller(&dev, "commands", "test");
    uint8_t data[56] = { 0 };

    std::set<int> left;
    for(int cmd = 0; cmd < 256; cmd++)
    {
        size_t before = Sent(dev).size();
        controller.Query((uint8_t)cmd, 0, data, sizeof(data), nullptr);
        if(Sent(dev).size() != before)
        {
            left.insert(cmd);
        }
    }
    Check(left == std::set<int>({ 0x03, 0x12, 0x13 }), "of all 256 commands only 03, 12 and 13 can be sent, never 06 or 0B");
}

static void TestKeyboard()
{
    hid_device_ dev;
    dev.answer = GoodAnswer;

    {
        IroncladV3KeyboardController* controller = new IroncladV3KeyboardController(&dev, "keyboard", "test");
        Check(controller->Initialize(), "a keyboard with the expected capabilities is accepted");
        Check(Sent(dev).size() == 1 && Sent(dev)[0][3] == 0x03, "detection sends one read and nothing else");

        RGBController_IroncladV3Keyboard keyboard(controller);

        Check(keyboard.GetModeCount() == 1 && keyboard.GetModeName(0) == "Direct", "Direct is the only mode");
        Check((keyboard.GetModeFlags(0) & (MODE_FLAG_MANUAL_SAVE | MODE_FLAG_AUTOMATIC_SAVE)) == 0, "no mode saves");
        Check(keyboard.GetZoneCount() == 1 && keyboard.GetLEDCount() == 109, "one zone with the 109 keys the maker's app colors");

        keyboard.SetActiveMode(0);
        keyboard.SetCustomMode();
        keyboard.UpdateMode();
        keyboard.WaitForDeviceUpdate();
        keyboard.SaveMode();
        Sleep(100);
        Check(Sent(dev).size() == 1, "setting and saving the mode send nothing");

        for(unsigned int led = 0; led < keyboard.GetLEDCount(); led++)
        {
            keyboard.SetColor(led, (keyboard.GetLEDName(led) == "Key: G") ? ToRGBColor(0x31, 0x53, 0xFF) : ToRGBColor(0xFF, 0, 0));
        }
        keyboard.DeviceUpdateLEDs();
        WaitForSent(dev, 8);

        std::vector<packet> sent = Sent(dev);
        packet              frame;
        for(size_t i = 1; i < sent.size() && i <= 7; i++)
        {
            size_t offset = sent[i][5] | (sent[i][6] << 8);
            Check(sent[i][3] == 0x12 && offset == (i - 1) * 56, "frame packet command and offset");
            frame.insert(frame.end(), &sent[i][8], &sent[i][8] + sent[i][4]);
        }
        Check(frame.size() == 378, "a frame covers the 126 key slots");

        /*-------------------------------------------------*\
        | The recording of the maker's app: every lit slot  |
        | red and slot 68 at 3153FF                         |
        \*-------------------------------------------------*/
        const std::set<size_t>  dark    = { 1, 55, 77, 78, 79, 83, 96, 98, 100, 108, 109, 110, 112, 113, 114, 122, 125 };
        bool                    same    = frame.size() == 378;
        for(size_t slot = 0; same && slot < 126; slot++)
        {
            const uint8_t red[3] = { 0xFF, 0, 0 }, blue[3] = { 0x31, 0x53, 0xFF }, off[3] = { 0, 0, 0 };
            same = memcmp(&frame[slot * 3], dark.count(slot) ? off : ((slot == 68) ? blue : red), 3) == 0;
        }
        Check(same, "a frame has the same slots and byte order as the maker's app recording");

        size_t frames_before = Frames(Sent(dev));
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        while(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(2000))
        {
            keyboard.DeviceUpdateLEDs();
            Sleep(2);
        }
        size_t frames   = Frames(Sent(dev)) - frames_before;
        size_t elapsed  = (size_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        Check(frames >= 2 && frames <= (elapsed / IRONCLAD_V3_FRAME_INTERVAL_MS) + 1, "a flood of frames is held to 15 per second");
        printf("     %zu frames in %zu ms\n", frames, elapsed);

        for(int waited = 0; waited < 10000 && Sent(dev).back()[4] != 3; waited += 5)
        {
            Sleep(5);
        }
        Check(Sent(dev).back()[4] == 3, "the flood ends in a keepalive");

        size_t before = Sent(dev).size();
        start         = std::chrono::steady_clock::now();
        Check(WaitForSent(dev, before + 4), "an idle keyboard gets a keepalive");
        sent          = Sent(dev);
        elapsed       = (size_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        bool idle     = sent.size() - before <= (elapsed / IRONCLAD_V3_KEEPALIVE_MS) + 1;
        for(size_t i = before; i < sent.size(); i++)
        {
            idle = idle && sent[i][3] == 0x12 && sent[i][4] == 3 && sent[i][5] == 3 && sent[i][8] == 0;
        }
        Check(idle, "an idle keyboard only gets a keepalive to an unused slot");
    }

    Check(Sent(dev).back()[3] == 0x13 && dev.closed, "closing ends live colors and closes the device");
    Check(OnlyAllowed(Sent(dev)), "nothing but 03, 12 and 13 was sent in the whole session");

    std::lock_guard<std::mutex> lock(fake_log_mutex);
    Check(fake_log.find("Warning [test] Reply: 04") != std::string::npos, "replies are logged at the level the daemon keeps");
    Check(fake_log.find("01 01 01 01") == std::string::npos, "key reports are not logged");
}

static void TestStops(const char* path, const char* what, uint8_t bad_cmd, bool refuse, bool wrong_capabilities, size_t expected_sent)
{
    hid_device_ dev;
    dev.answer = [=](const packet& request) -> packet
    {
        packet reply = GoodAnswer(request);
        if(request[3] == bad_cmd)
        {
            if(wrong_capabilities)
            {
                reply[8] = 0;
                return(reply);
            }
            if(refuse)
            {
                reply[7] = 1;
                return(reply);
            }
            return(packet());
        }
        return(reply);
    };

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    {
        IroncladV3KeyboardController controller(&dev, path, "test");
        bool                         accepted = false;
        std::thread([&]{ accepted = controller.Initialize(); }).join();
        if(accepted)
        {
            for(int i = 0; i < 20; i++)
            {
                controller.SetColors(std::vector<RGBColor>(126, 0xFF));
                Sleep(40);
            }
        }
    }
    bool quick = std::chrono::steady_clock::now() - start < std::chrono::seconds(3);

    Check(quick && Sent(dev).size() == expected_sent, what);

    hid_device_info info    = {};
    std::string     info_path = path;
    info.path               = &info_path[0];
    next_open               = &dev;
    opened                  = 0;

    size_t found = 0;
    for(int scan = 0; scan < 3; scan++)
    {
        std::thread([&]{ found += DetectIroncladV3Keyboard(&info, "test").size(); }).join();
    }
    Check(found == 0 && opened == 0 && Sent(dev).size() == expected_sent && !dev.closed, "  later detections leave it alone");
    Check(!dev.input.endless_read, "  no read waits without a limit");
    dev.input.unplugged = true;
    Check(!IroncladV3KeyboardController::IsStopped(path) && dev.closed, "  replugging lifts the stop");
}

static void TestLateFailure()
{
    hid_device_ dev;
    size_t      requests = 0;
    dev.answer = [&requests](const packet& request) -> packet
    {
        return((++requests <= 8) ? GoodAnswer(request) : packet());
    };
    {
        IroncladV3KeyboardController controller(&dev, "late", "test");
        controller.Initialize();
        for(int i = 0; i < 40; i++)
        {
            controller.SetColors(std::vector<RGBColor>(126, 0xFF));
            Sleep(40);
        }
        WaitForSent(dev, 8 + IRONCLAD_V3_MAX_FAILED_UPDATES);
        Sleep(IRONCLAD_V3_REPLY_TIMEOUT_MS + 250);
    }
    Check(Sent(dev).size() == 8 + IRONCLAD_V3_MAX_FAILED_UPDATES, "a keyboard that stops replying later is left alone after 3 updates");
    dev.input.unplugged = true;
    IroncladV3KeyboardController::IsStopped("late");
}

static void TestLateReply()
{
    hid_device_ dev;
    size_t      requests = 0;

    /*-----------------------------------------------------*\
    | The first packet of the fourth frame, after the read  |
    | at detection: the next frame starts with a packet for |
    | the same keys                                         |
    \*-----------------------------------------------------*/
    const size_t late = 1 + (3 * 7) + 1;

    dev.answer = GoodAnswer;
    dev.delay  = [&requests]{ return((++requests == late) ? IRONCLAD_V3_REPLY_TIMEOUT_MS + 50 : 0); };
    {
        IroncladV3KeyboardController controller(&dev, "slow", "test");
        controller.Initialize();
        for(int i = 0; i < 40; i++)
        {
            controller.SetColors(std::vector<RGBColor>(126, i));
            Sleep(40);
        }
        Sleep(150);
    }
    std::vector<packet> sent = Sent(dev);
    Check(sent.back()[3] == 0x13, "one late reply does not stop the keyboard");
    Check(sent.size() > 9 && sent[sent.size() - 2][3] == 0x12, "  and live colors go on after it");
}

static void TestStalledComputer()
{
    hid_device_ dev;
    dev.answer      = GoodAnswer;
    dev.stall_ms    = IRONCLAD_V3_REPLY_TIMEOUT_MS + 50;

    IroncladV3KeyboardController controller(&dev, "stalled", "test");
    Check(controller.Initialize(), "a reply that waited while the computer stalled is still read");
}

static void TestLostReply()
{
    hid_device_ dev;
    bool        dropped = false;

    /*-----------------------------------------------------*\
    | No reply to the third packet of the second and last   |
    | frame                                                 |
    \*-----------------------------------------------------*/
    dev.answer = [&dropped](const packet& request) -> packet
    {
        if(!dropped && request[3] == 0x12 && request[5] == 112 && request[8] == 2)
        {
            dropped = true;
            return(packet());
        }
        return(GoodAnswer(request));
    };

    size_t lost = 0;
    {
        IroncladV3KeyboardController controller(&dev, "lost", "test");
        controller.Initialize();
        controller.SetColors(std::vector<RGBColor>(126, ToRGBColor(1, 1, 1)));
        WaitForSent(dev, 1 + 7);
        controller.SetColors(std::vector<RGBColor>(126, ToRGBColor(2, 2, 2)));

        for(int waited = 0; waited < 10000 && lost == 0; waited += 5)
        {
            std::vector<packet> sent = Sent(dev);
            for(size_t i = 0; i < sent.size() && lost == 0; i++)
            {
                lost = (sent[i][5] == 112 && sent[i][8] == 2) ? i + 1 : 0;
            }
            Sleep(5);
        }
        WaitForSent(dev, lost + 7);
    }
    std::vector<packet> sent = Sent(dev);
    bool                full = lost > 0 && sent.size() >= lost + 7;
    for(size_t i = 0; full && i < 7; i++)
    {
        full = sent[lost + i][3] == 0x12 && (size_t)(sent[lost + i][5] | (sent[lost + i][6] << 8)) == i * 56 && sent[lost + i][8] == 2;
    }
    Check(full, "a frame cut short is sent again in full");
}

static void TestDetector()
{
    hid_device_     dev;
    char            path[]  = "detected";
    hid_device_info info    = {};

    dev.answer  = GoodAnswer;
    info.path   = path;
    next_open   = &dev;

    DetectedControllers found = DetectIroncladV3Keyboard(&info, "test");
    Check(found.size() == 1, "the detector lists one keyboard");
    for(RGBController* keyboard : found)
    {
        delete keyboard;
    }
}

int main()
{
    TestCommands();
    TestKeyboard();
    TestStops("a", "no reply to the first read: one packet, then silence",               0x03, false, false, 1);
    TestStops("b", "refused first read: one packet, then silence",                       0x03, true,  false, 1);
    TestStops("c", "unexpected capabilities: one packet, then silence",                  0x03, false, true,  1);
    TestStops("d", "no reply to the first live color: one more packet, then silence",    0x12, false, false, 2);
    TestStops("e", "refused first live color: one more packet, then silence",            0x12, true,  false, 2);
    TestLateFailure();
    TestLateReply();
    TestStalledComputer();
    TestLostReply();
    TestDetector();

    printf("%d failed\n", failures);
    return(failures ? 1 : 0);
}
