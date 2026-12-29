/*---------------------------------------------------------*\
| ColorfulMBoardStreamController.cpp                        |
|                                                           |
|   Vendor color stream of the Colorful MBoard, USB         |
|   2F4C:1013 interface 1                                   |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <cstring>
#include "ColorfulMBoardOwner.h"
#include "ColorfulMBoardStreamController.h"
#include "LogManager.h"
#include "StringUtils.h"

using namespace std::chrono;

/*---------------------------------------------------------*\
| Logged as warnings: Nexus starts the daemon with          |
| --loglevel warning, so nothing below reaches a bundle     |
\*---------------------------------------------------------*/
#define COLORFUL_LOG(fmt, ...)      LOG_WARNING("[Colorful header] " fmt, ##__VA_ARGS__)

static const char*          EXPECTED_PRODUCT    = "Colorful MBoard";
static const int            LISTEN_MS           = 300;
static const minutes        SUMMARY_TIME(10);
static const milliseconds   SLEEP_STOP_WAIT(1000);

ColorfulMBoardStreamController::ColorfulMBoardStreamController(hid_device* dev_handle, const hid_device_info* info)
{
    dev         = dev_handle;
    location    = info->path;

    ColorfulMBoardOwner::get().AddSleepHandler(this, [this](bool new_sleeping) { OnSystemSleep(new_sleeping); });
    ColorfulMBoardOwner::get().WatchPower();
}

ColorfulMBoardStreamController::~ColorfulMBoardStreamController()
{
    ColorfulMBoardOwner::get().RemoveSleepHandler(this);

    {
        std::lock_guard<std::mutex> lock(mutex);
        stop_requested = true;
    }

    stop_cv.notify_all();

    if(stream_thread.joinable())
    {
        stream_thread.join();
        COLORFUL_LOG("off after %u frames", frames);
    }

    hid_close(dev);
}

bool ColorfulMBoardStreamController::Check()
{
    wchar_t product[128] = {};

    if(hid_get_product_string(dev, product, 128) < 0 || StringUtils::wstring_to_string(product) != EXPECTED_PRODUCT)
    {
        COLORFUL_LOG("not started: product name is \"%s\"", StringUtils::wstring_to_string(product).c_str());
        return(false);
    }

    unsigned char   descriptor[HID_API_MAX_REPORT_DESCRIPTOR_SIZE];
    int             size = hid_get_report_descriptor(dev, descriptor, sizeof(descriptor));
    std::string     hex;

    for(int idx = 0; idx < size && idx < 64; idx++)
    {
        char text[4];
        snprintf(text, sizeof(text), "%02X ", descriptor[idx]);
        hex += text;
    }

    COLORFUL_LOG("interface 1 descriptor, %d bytes: %s", size, hex.c_str());

    return(true);
}

/*---------------------------------------------------------*\
| The board sent nothing on this interface during the whole |
| recording. Called only on the stream thread: on Windows a |
| read stays pending and ends with the thread that began it |
\*---------------------------------------------------------*/
bool ColorfulMBoardStreamController::BoardIsSilent(int wait_ms, const std::string& when)
{
    unsigned char   input[COLORFUL_STREAM_WRITE_SIZE] = {};
    int             received = hid_read_timeout(dev, input, sizeof(input), wait_ms);

    if(received == 0)
    {
        return(true);
    }

    if(received < 0)
    {
        StopOnError("reading failed " + when);
        return(false);
    }

    char text[32];
    snprintf(text, sizeof(text), "%02X %02X %02X %02X", input[0], input[1], input[2], input[3]);
    StopOnError("the board sent " + std::to_string(received) + " bytes " + when + " (" + text + "), it never did in the recording");
    return(false);
}

std::string ColorfulMBoardStreamController::GetLocation()
{
    return("HID: " + location);
}

std::string ColorfulMBoardStreamController::GetVendor()
{
    wchar_t text[128] = {};

    return((hid_get_manufacturer_string(dev, text, 128) < 0) ? "" : StringUtils::wstring_to_string(text));
}

void ColorfulMBoardStreamController::SetColors(const std::vector<RGBColor>& frame, bool start)
{
    std::lock_guard<std::mutex> lock(mutex);

    colors = frame;
    colors.resize(COLORFUL_STREAM_LEDS, 0);
    colors_changed = true;

    if(!start || stream_thread.joinable() || stop_requested)
    {
        return;
    }

    running         = true;
    stream_thread   = std::thread(&ColorfulMBoardStreamController::StreamThread, this);
}

void ColorfulMBoardStreamController::StreamThread()
{
    Stream();

    std::lock_guard<std::mutex> lock(mutex);
    running = false;
    parked  = false;
    stop_cv.notify_all();
}

void ColorfulMBoardStreamController::Stream()
{
    COLORFUL_LOG("%s", "stream on");

    if(ColorfulMBoardOwner::get().StreamBlocked())
    {
        COLORFUL_LOG("%s", "not started: it stopped earlier, nothing is written until the OpenRGB process restarts (Nexus restart, or wake from sleep)");
        return;
    }

    bool                        checked     = false;
    steady_clock::time_point    next_frame  = steady_clock::now();

    while(true)
    {
        bool woke           = false;
        bool sleep_frame    = false;

        if(!WaitWhileAsleep(woke, sleep_frame))
        {
            return;
        }

        /*-------------------------------------------------*\
        | The sleep notice cut the wait after the last      |
        | frame short, and the board only ever saw frames   |
        | at this pace                                      |
        \*-------------------------------------------------*/
        if(sleep_frame && !WaitUntil(next_frame, false))
        {
            return;
        }

        if(!checked || woke)
        {
            const char* when = checked ? "after wake" : "before the first write";

            if(!BoardIsSilent(LISTEN_MS, when))
            {
                return;
            }

            COLORFUL_LOG("check ok: silent for %d ms %s", LISTEN_MS, when);

            checked         = true;
            summary_start   = steady_clock::now();
        }

        steady_clock::time_point    frame_start = steady_clock::now();
        std::vector<RGBColor>       frame;

        {
            std::lock_guard<std::mutex> lock(mutex);
            frame           = colors;
            colors_changed  = false;
        }

        if(!SendFrame(frame))
        {
            return;
        }

        /*-------------------------------------------------*\
        | A late frame moves the next ones instead of being |
        | caught up with                                    |
        \*-------------------------------------------------*/
        next_frame = std::max(frame_start + milliseconds(COLORFUL_STREAM_FRAME_MS), steady_clock::now() + milliseconds(COLORFUL_STREAM_FRAME_PAUSE_MS));

        if(!WaitUntil(next_frame, true))
        {
            return;
        }
    }
}

/*---------------------------------------------------------*\
| Runs on the power notice's thread, which the system waits |
| on before it sleeps. A frame in progress is finished, so  |
| the board never sees a frame without its last packet.     |
\*---------------------------------------------------------*/
void ColorfulMBoardStreamController::OnSystemSleep(bool new_sleeping)
{
    std::unique_lock<std::mutex> lock(mutex);

    sleeping = new_sleeping;
    stop_cv.notify_all();

    if(new_sleeping && !stop_cv.wait_for(lock, SLEEP_STOP_WAIT, [this]() { return(!running || parked); }))
    {
        COLORFUL_LOG("sleep: the stream did not pause within %lld ms", (long long)SLEEP_STOP_WAIT.count());
    }
}

/*---------------------------------------------------------*\
| False once a stop is requested. Sets woke after a sleep.  |
| A running stream sends colors set since its last frame,   |
| such as the blank Nexus pushes for sleep, in one more     |
| frame before the pause, and sets sleep_frame for it.      |
\*---------------------------------------------------------*/
bool ColorfulMBoardStreamController::WaitWhileAsleep(bool& woke, bool& sleep_frame)
{
    std::unique_lock<std::mutex> lock(mutex);

    if(!sleeping || stop_requested)
    {
        sleep_frame_sent = false;
        return(!stop_requested);
    }

    if(frames > 0 && colors_changed && !sleep_frame_sent)
    {
        sleep_frame_sent    = true;
        sleep_frame         = true;
        return(true);
    }

    parked = true;
    stop_cv.notify_all();
    COLORFUL_LOG("paused for sleep after %u frames, nothing is written until wake", frames);

    stop_cv.wait(lock, [this]() { return(stop_requested || !sleeping); });
    parked              = false;
    sleep_frame_sent    = false;

    if(stop_requested)
    {
        return(false);
    }

    woke = true;
    COLORFUL_LOG("%s", "awake, starting again");
    return(true);
}

bool ColorfulMBoardStreamController::SendFrame(const std::vector<RGBColor>& frame)
{
    steady_clock::time_point start          = steady_clock::now();
    steady_clock::time_point packet_start   = start;

    /*-----------------------------------------------------*\
    | A stop waits for the frame's last packet: the         |
    | recording has no frame without it                     |
    \*-----------------------------------------------------*/
    for(unsigned int packet = 0; packet <= COLORFUL_STREAM_COLOR_PACKETS; packet++)
    {
        if(packet > 0)
        {
            std::this_thread::sleep_until(packet_start + milliseconds(COLORFUL_STREAM_PACKET_GAP_MS));
        }

        packet_start = steady_clock::now();

        unsigned int    first   = packet * COLORFUL_STREAM_LEDS_PER_PACKET;
        bool            last    = (packet == COLORFUL_STREAM_COLOR_PACKETS);
        unsigned int    count   = last ? 0 : std::min<unsigned int>(COLORFUL_STREAM_LEDS_PER_PACKET, COLORFUL_STREAM_LEDS - first);

        if(!SendPacket(last ? 0xFF : (unsigned char)packet, last ? nullptr : &frame[first], count))
        {
            StopOnError("packet " + std::to_string(packet) + " of frame " + std::to_string(frames + 1) + " failed: " + GetError());
            return(false);
        }
    }

    if(!BoardIsSilent(0, "after frame " + std::to_string(frames + 1)))
    {
        return(false);
    }

    long long write_us = duration_cast<microseconds>(steady_clock::now() - start).count();

    frames++;
    summary_frames++;
    summary_write_us   += write_us;
    summary_worst_us    = std::max(summary_worst_us, write_us);

    if(frames == 1)
    {
        COLORFUL_LOG("first frame: every packet ok in %lld ms", write_us / 1000);
    }

    if(steady_clock::now() - summary_start >= SUMMARY_TIME)
    {
        COLORFUL_LOG("last 10 min: %u frames ok, 0 failed, average %lld ms, worst %lld ms", summary_frames, summary_write_us / summary_frames / 1000, summary_worst_us / 1000);
        summary_start       = steady_clock::now();
        summary_frames      = 0;
        summary_write_us    = 0;
        summary_worst_us    = 0;
    }

    return(true);
}

bool ColorfulMBoardStreamController::SendPacket(unsigned char index, const RGBColor* packet_colors, unsigned int count)
{
    /*-----------------------------------------------------*\
    | Byte 0 is the HID report ID, the interface has none   |
    \*-----------------------------------------------------*/
    unsigned char packet[COLORFUL_STREAM_WRITE_SIZE] = { 0x00, 0x01, 0x00, 0x88, index };

    for(unsigned int led = 0; led < count; led++)
    {
        packet[5 + (led * 3)] = RGBGetRValue(packet_colors[led]);
        packet[6 + (led * 3)] = RGBGetGValue(packet_colors[led]);
        packet[7 + (led * 3)] = RGBGetBValue(packet_colors[led]);
    }

    return(hid_write(dev, packet, sizeof(packet)) == (int)sizeof(packet));
}

bool ColorfulMBoardStreamController::WaitUntil(steady_clock::time_point time, bool until_sleep)
{
    std::unique_lock<std::mutex> lock(mutex);

    stop_cv.wait_until(lock, time, [this, until_sleep]() { return(stop_requested || (until_sleep && sleeping)); });

    return(!stop_requested);
}

/*---------------------------------------------------------*\
| Nothing touches the board again until the OpenRGB process |
| restarts                                                  |
\*---------------------------------------------------------*/
void ColorfulMBoardStreamController::StopOnError(const std::string& reason)
{
    ColorfulMBoardOwner::get().BlockStream();
    COLORFUL_LOG("STOPPED, nothing more is written to the board: %s", reason.c_str());
}

std::string ColorfulMBoardStreamController::GetError()
{
    const wchar_t* error = hid_error(dev);

    return((error != nullptr) ? StringUtils::wstring_to_string(error) : "");
}
