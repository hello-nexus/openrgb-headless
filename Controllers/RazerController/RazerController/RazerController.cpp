/*---------------------------------------------------------*\
| RazerController.cpp                                       |
|                                                           |
|   Driver for Razer devices                                |
|                                                           |
|   Adam Honse (CalcProgrammer1)                22 Jan 2021 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <cstdio>
#include <string.h>
#include "RazerController.h"
#include "RazerDevices.h"
#include "LogManager.h"
#include "RazerDeviceGuard.h"

using namespace std::chrono_literals;

/*---------------------------------------------------------*\
| A feature report normally completes in a few ms. Slower   |
| or failed transfers and guard waits are logged, at most   |
| once per interval per device                              |
\*---------------------------------------------------------*/
static const long long                      RAZER_SLOW_TRANSFER_MS                      = 250;
static const std::chrono::seconds           RAZER_TRANSFER_LOG_INTERVAL                 = 10s;

/*---------------------------------------------------------*\
| Set while this thread writes an LED frame. A frame report |
| skipped on a guard timeout is replaced by the next frame; |
| any other write is sent once, so its guard wait is        |
| retried                                                   |
\*---------------------------------------------------------*/
static const unsigned int                   RAZER_GUARD_ONE_SHOT_ATTEMPTS               = 3;
static thread_local bool                    razer_frame_write                           = false;

struct RazerFrameWriteScope
{
    RazerFrameWriteScope()  { razer_frame_write = true;  }
    ~RazerFrameWriteScope() { razer_frame_write = false; }
};

/*---------------------------------------------------------*\
| Wireless ARGB controller retry counts and intervals, from |
| Synapse's USB capture                                     |
|   COMMAND_ATTEMPTS:   sends of a command that fails       |
|   MODE_SENDS:         software mode sends before giving   |
|                       up on a read back                   |
|   MODE_INTERVAL:      wait after a software mode send     |
|   CUSTOM_FRAME_RETRY: wait before retrying a custom frame |
|                       effect that failed                  |
|   TRANSACTION_IDS:    transaction IDs Synapse rolls       |
|                       through                             |
|   FALLBACK_SIZE:      channel size when the sizes cannot  |
|                       be read, the largest seen working   |
\*---------------------------------------------------------*/
static const unsigned int                   RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS        = 3;
static const unsigned int                   RAZER_WIRELESS_ARGB_MODE_SENDS              = 20;
static const std::chrono::milliseconds      RAZER_WIRELESS_ARGB_MODE_INTERVAL           = 30ms;
static const std::chrono::milliseconds      RAZER_WIRELESS_ARGB_CUSTOM_FRAME_RETRY      = 2000ms;
static const unsigned int                   RAZER_WIRELESS_ARGB_TRANSACTION_IDS         = 0x1F;
static const unsigned char                  RAZER_WIRELESS_ARGB_FALLBACK_SIZE           = 120;

RazerController::RazerController(hid_device* dev_handle, hid_device* dev_argb_handle, const char* path, unsigned short pid, std::string dev_name)
{
    dev               = dev_handle;
    dev_argb          = dev_argb_handle;
    dev_pid           = pid;
    location          = path;
    name              = dev_name;
    device_index      = 0;
    effect_list_valid = false;
    memset(supported_effects, 0, sizeof(supported_effects));
    wait_for_response = false;
    guard             = new RazerDeviceGuard();
    transfer_log_suppressed = 0;
    memset(argb_zone_sizes, 0, sizeof(argb_zone_sizes));
    memset(argb_device_zone_sizes, 0, sizeof(argb_device_zone_sizes));
    argb_last_frames_valid = false;
    argb_transaction_id    = 0x00;
    argb_custom_frame_retry_time = std::chrono::steady_clock::time_point();
    argb_mode_sends        = 0;

    /*-----------------------------------------------------------------*\
    | Loop through all known devices to look for a name match           |
    \*-----------------------------------------------------------------*/
    for (unsigned int i = 0; i < RAZER_NUM_DEVICES; i++)
    {
        if (device_list[i]->pid == dev_pid)
        {
            /*---------------------------------------------------------*\
            | Set device ID                                             |
            \*---------------------------------------------------------*/
            device_index = i;
        }
    }

    /*-----------------------------------------------------------------*\
    | Set report index                                                  |
    \*-----------------------------------------------------------------*/
    switch(dev_pid)
    {
        case RAZER_LEVIATHAN_V2_PID:
        case RAZER_LEVIATHAN_V2X_PID:
            report_index    = 0x07;
            response_index  = 0x07;
            break;

        default:
            report_index    = 0;
            response_index  = 0;
    }

    /*-----------------------------------------------------------------*\
    | Determine transaction ID for device                               |
    \*-----------------------------------------------------------------*/
    dev_transaction_id = device_list[device_index]->transaction_id;

    /*-----------------------------------------------------------------*\
    | The ARGB feature report must match the HID descriptor length,     |
    | including the report ID byte                                      |
    \*-----------------------------------------------------------------*/
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        argb_report_size = 381;
    }
    else
    {
        argb_report_size = 321;
    }

    /*-----------------------------------------------------------------*\
    | The Huntsman V2 Analog drops and repeats key presses when custom  |
    | frame rows arrive faster than it acknowledges them, so read the   |
    | status of each report before sending the next                     |
    \*-----------------------------------------------------------------*/
    if(dev_pid == RAZER_HUNTSMAN_V2_ANALOG_PID)
    {
        wait_for_response = true;
    }

    switch(dev_pid)
    {
        case RAZER_CHARGING_PAD_CHROMA_PID:
        case RAZER_CHROMA_MUG_PID:
        case RAZER_FIREFLY_HYPERFLUX_PID:
            {
            razer_set_device_mode(RAZER_DEVICE_MODE_SOFTWARE);
            }
            break;

        /*-------------------------------------------------------------*\
        | The wireless ARGB controller gets Synapse's setup sequence on |
        | every open.  The custom frame effect (0x0F:0x02 effect 0x08)  |
        | is sent with the first frame, see SetLEDsWirelessARGB         |
        \*-------------------------------------------------------------*/
        case RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID:
            razer_wireless_argb_init();
            break;
    }

    /*-----------------------------------------------------------------*\
    | Determine LED ID for device                                       |
    \*-----------------------------------------------------------------*/
    dev_led_id = device_list[device_index]->led_id;

    /*-----------------------------------------------------------------*\
    | Determine matrix type for device                                  |
    \*-----------------------------------------------------------------*/
    matrix_type = device_list[device_index]->matrix_type;

    /*-----------------------------------------------------------------*\
    | Ask the firmware which lighting effects it supports               |
    \*-----------------------------------------------------------------*/
    razer_get_supported_effects();

    /*-----------------------------------------------------------------*\
    | Start keepalive thread for devices that need it to prevent RGB    |
    | from timing out                                                   |
    \*-----------------------------------------------------------------*/
    switch(dev_pid)
    {
        case RAZER_BLADE_14_2021_PID:
        case RAZER_BLADE_14_2022_PID:
        case RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID:
            keepalive_thread_run = true;
            keepalive_thread     = new std::thread(&RazerController::KeepaliveThreadFunction, this);
            break;

        default:
            keepalive_thread_run = false;
            keepalive_thread     = NULL;
            break;
    }
}

RazerController::~RazerController()
{
    if(keepalive_thread != NULL)
    {
        keepalive_thread_run = false;
        keepalive_thread->join();
    }

    hid_close(dev);
    delete guard;
}

std::string RazerController::GetName()
{
    return(name);
}

unsigned int RazerController::GetDeviceIndex()
{
    return(device_index);
}

device_type RazerController::GetDeviceType()
{
    return(device_list[device_index]->type);
}

std::string RazerController::GetDeviceLocation()
{
    return("HID: " + location);
}

std::string RazerController::GetFirmwareString()
{
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        return(argb_firmware_string);
    }

    return(razer_get_firmware());
}

std::string RazerController::GetSerialString()
{
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        return(argb_serial_string);
    }

    return(razer_get_serial());
}

void RazerController::KeepaliveThreadFunction()
{
    /*-----------------------------------------------------------------*\
    | Performing a get device mode request seems to be enough to keep   |
    | the lighting active on devices with the lighting timeout, so      |
    | periodically send a device mode request every 2.5s.               |
    \*-----------------------------------------------------------------*/
    while(keepalive_thread_run.load())
    {
        /*-------------------------------------------------------------*\
        | Synapse resends the last frame set to the wireless ARGB       |
        | controller while the colors do not change                     |
        \*-------------------------------------------------------------*/
        if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
        {
            {
                std::lock_guard<std::mutex> frame_lock(argb_frame_mutex);

                if(custom_frame_applied && argb_last_frames_valid && ((std::chrono::steady_clock::now() - argb_last_frame_time) >= 5s))
                {
                    for(unsigned int row = 0; row < 3; row++)
                    {
                        razer_usb_send_argb(&argb_last_frames[row]);
                    }

                    argb_last_frame_time = std::chrono::steady_clock::now();
                }
            }

            std::this_thread::sleep_for(100ms);
            continue;
        }

        if((std::chrono::steady_clock::now() - last_update_time) > 2500ms)
        {
            razer_get_device_mode();
        }
        std::this_thread::sleep_for(1s);
    }
}

void RazerController::SetAddressableZoneSizes(unsigned char zone_1_size, unsigned char zone_2_size, unsigned char zone_3_size, unsigned char zone_4_size, unsigned char zone_5_size, unsigned char zone_6_size)
{
    /*-----------------------------------------------------------------*\
    | The wireless ARGB controller takes Synapse's 0x0F:0x08 format: a  |
    | channel count, then a channel LED ID (0x1A + channel) and size    |
    | per channel.  A size of 0 frees that channel's share of the       |
    | controller's total LED budget for the other channels              |
    \*-----------------------------------------------------------------*/
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        unsigned char   sizes[3]    = { zone_1_size, zone_2_size, zone_3_size };
        razer_report    report      = razer_create_report(0x0F, 0x08, 0x07);

        report.arguments[0]         = 0x03;

        std::lock_guard<std::mutex> frame_lock(argb_frame_mutex);

        for(unsigned int channel = 0; channel < 3; channel++)
        {
            argb_zone_sizes[channel]            = sizes[channel];
            report.arguments[1 + (channel * 2)] = RAZER_LED_ID_ARGB_CH_1 + channel;
            report.arguments[2 + (channel * 2)] = argb_zone_sizes[channel];
        }

        argb_last_frames_valid = false;

        razer_report response_report = razer_create_response();
        razer_wireless_argb_command(&report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS);
        return;
    }

    razer_report report     = razer_create_addressable_size_report(zone_1_size, zone_2_size, zone_3_size, zone_4_size, zone_5_size, zone_6_size);

    razer_usb_send(&report);
}

unsigned char RazerController::GetMaxBrightness()
{
    /*-----------------------------------------------------*\
    | Max brightness for most devices is 0xFF (255)         |
    |   Add PIDs only for devices that use 0x64 (100)       |
    |   or any another arbitrary value                      |
    \*-----------------------------------------------------*/
    unsigned char max_brightness = 255;

    switch(dev_pid)
    {
        /*-----------------------------------------------------*\
        | Mice                                                  |
        \*-----------------------------------------------------*/
        case RAZER_DEATHADDER_ESSENTIAL_V2_PID:

            max_brightness = 100;
            break;
    }

    return(max_brightness);
}

void RazerController::SetBrightness(unsigned char brightness)
{
    razer_set_brightness(brightness);
}

unsigned char RazerController::GetAddressableDeviceZoneSize(unsigned int zone_idx)
{
    if(zone_idx < 3)
    {
        return(argb_device_zone_sizes[zone_idx]);
    }

    return(0);
}

void RazerController::InvalidateCustomFrame()
{
    std::lock_guard<std::mutex> frame_lock(argb_frame_mutex);
    custom_frame_applied = false;
}

void RazerController::SetLEDsHuntsmanV2Analog(RGBColor* colors)
{
    /*---------------------------------------------------------*\
    | The device takes a fixed matrix of eight rows and one more |
    | column than the keys use. Writing any other row corrupts   |
    | its key scan state, so only these rows are ever sent. The  |
    | zones supply the keyboard rows first, then the underglow   |
    | rows, in that order.                                       |
    \*---------------------------------------------------------*/
    const unsigned int  wire_rows           = 8;
    const unsigned int  wire_cols           = 23;
    const razer_device* device              = device_list[device_index];
    const unsigned int  key_rows            = device->zones[0]->rows;
    const unsigned int  key_cols            = device->zones[0]->cols;
    const unsigned int  glow_rows           = device->zones[1]->rows;
    const unsigned int  glow_cols           = device->zones[1]->cols;
    unsigned char       row_data[wire_cols * 3];

    for(unsigned int row = 0; row < wire_rows; row++)
    {
        const RGBColor* source              = NULL;
        unsigned int    source_cols         = 0;

        if(row < key_rows)
        {
            source                          = &colors[row * key_cols];
            source_cols                     = key_cols;
        }
        else if((row - key_rows) < glow_rows)
        {
            source                          = &colors[(key_rows * key_cols) + ((row - key_rows) * glow_cols)];
            source_cols                     = glow_cols;
        }

        memset(row_data, 0, sizeof(row_data));

        for(unsigned int col = 0; (source != NULL) && (col < source_cols) && (col < wire_cols); col++)
        {
            row_data[(col * 3) + 0]         = RGBGetRValue(source[col]);
            row_data[(col * 3) + 1]         = RGBGetGValue(source[col]);
            row_data[(col * 3) + 2]         = RGBGetBValue(source[col]);
        }

        std::this_thread::sleep_for(1ms);

        razer_set_custom_frame((unsigned char)row, 0, (unsigned char)(wire_cols - 1), row_data);
    }

    /*---------------------------------------------------------*\
    | The vendor app selects the custom effect once per mode     |
    | change, not per frame. Repeat it now and then so a device  |
    | that left the effect after a sleep resumes showing frames  |
    \*---------------------------------------------------------*/
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    if(!custom_frame_applied || (now - custom_frame_applied_at) > 10s)
    {
        razer_report report                 = razer_create_report(0x0F, 0x02, 0x06);

        report.arguments[2]                 = 0x08;

        std::this_thread::sleep_for(1ms);
        razer_usb_send(&report);

        custom_frame_applied_at             = now;
        custom_frame_applied                = true;
    }
}

void RazerController::SetLEDsWirelessARGB(RGBColor* colors)
{
    /*-----------------------------------------------------------------*\
    | Synapse sends all three channels every update, each padded with   |
    | black to the largest channel size, after (re)entering the custom  |
    | frame effect                                                      |
    \*-----------------------------------------------------------------*/
    unsigned int    matrix_cols = device_list[device_index]->cols;
    unsigned char   max_size    = 1;    /* last index never underflows when every channel is 0 */
    unsigned char   row_data[125 * 3];

    std::lock_guard<std::mutex> frame_lock(argb_frame_mutex);

    for(unsigned int channel = 0; channel < 3; channel++)
    {
        if(argb_zone_sizes[channel] > max_size)
        {
            max_size = argb_zone_sizes[channel];
        }
    }

    if(max_size > matrix_cols)
    {
        max_size = (unsigned char)matrix_cols;
    }

    if(!custom_frame_applied && (std::chrono::steady_clock::now() >= argb_custom_frame_retry_time))
    {
        razer_wireless_argb_apply_custom_frame();
    }

    for(unsigned int row = 0; row < 3; row++)
    {
        for(unsigned int col = 0; col < max_size; col++)
        {
            RGBColor color          = colors[(row * matrix_cols) + col];
            row_data[(col * 3) + 0] = RGBGetRValue(color);
            row_data[(col * 3) + 1] = RGBGetGValue(color);
            row_data[(col * 3) + 2] = RGBGetBValue(color);
        }

        argb_last_frames[row]       = razer_create_custom_frame_argb_report((unsigned char)row, (unsigned char)(max_size - 1), row_data);
        razer_usb_send_argb(&argb_last_frames[row]);
    }

    argb_last_frames_valid          = true;
    argb_last_frame_time            = std::chrono::steady_clock::now();
}

bool RazerController::razer_get_wireless_argb_zone_sizes()
{
    /*-----------------------------------------------------------------*\
    | The reply holds the channel count, then a channel LED ID and size |
    | per channel.  If it cannot be read, fall back to the largest size |
    | seen working                                                      |
    \*-----------------------------------------------------------------*/
    struct razer_report report          = razer_create_report(0x0F, 0x88, 0x07);
    struct razer_report response_report = razer_create_response();

    bool                read_ok         = false;

    report.arguments[0]                 = 0x03;

    for(unsigned int channel = 0; channel < 3; channel++)
    {
        argb_device_zone_sizes[channel] = RAZER_WIRELESS_ARGB_FALLBACK_SIZE;
    }

    if((razer_wireless_argb_command(&report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS) == RAZER_WIRELESS_ARGB_SUCCESS)
    && (response_report.arguments[0] == 0x03))
    {
        read_ok = true;

        for(unsigned int channel = 0; channel < 3; channel++)
        {
            unsigned char led_id = response_report.arguments[1 + (channel * 2)];
            unsigned char size   = response_report.arguments[2 + (channel * 2)];

            if(led_id == (RAZER_LED_ID_ARGB_CH_1 + channel))
            {
                if(size > device_list[device_index]->cols)
                {
                    size = (unsigned char)device_list[device_index]->cols;
                }

                argb_device_zone_sizes[channel] = size;
            }
            else
            {
                read_ok = false;
            }
        }
    }

    memcpy(argb_zone_sizes, argb_device_zone_sizes, sizeof(argb_zone_sizes));

    return(read_ok);
}

unsigned char RazerController::razer_wireless_argb_next_transaction_id()
{
    return((unsigned char)(argb_transaction_id.fetch_add(1) % RAZER_WIRELESS_ARGB_TRANSACTION_IDS));
}

razer_wireless_argb_reply RazerController::razer_wireless_argb_command(razer_report* report, razer_report* response_report, unsigned int attempts)
{
    /*-----------------------------------------------------------------*\
    | The dongle relays each command to the controller and replies a    |
    | while later.  Synapse waits for every reply and resends a command |
    | that comes back failed.  Each resend gets a new transaction ID so |
    | the failed reply cannot match it.  The lock keeps other threads'  |
    | commands from landing between a command and its reply             |
    \*-----------------------------------------------------------------*/
    std::lock_guard<std::recursive_mutex> query_lock(argb_query_mutex);

    razer_wireless_argb_reply reply = RAZER_WIRELESS_ARGB_NO_REPLY;

    for(unsigned int attempt = 0; attempt < attempts; attempt++)
    {
        if(attempt > 0)
        {
            report->transaction_id.id = razer_wireless_argb_next_transaction_id();
        }

        if(!razer_usb_query(report, response_report))
        {
            return(RAZER_WIRELESS_ARGB_NO_REPLY);
        }

        if(response_report->status == RAZER_STATUS_SUCCESS)
        {
            return(RAZER_WIRELESS_ARGB_SUCCESS);
        }

        reply = RAZER_WIRELESS_ARGB_FAILED;
    }

    return(reply);
}

razer_wireless_argb_reply RazerController::razer_wireless_argb_set_software_mode()
{
    /*-----------------------------------------------------------------*\
    | Reads the mode with 0x00:0x84.  While it reads another mode, send |
    | 0x00:0x04 software mode, wait and read again, up to MODE_SENDS    |
    | sends, as Synapse does.  The 0x00:0x04 reply never carries the    |
    | command's transaction ID, so only the read back shows whether it  |
    | took.  Returns NO_REPLY as soon as 0x00:0x84 gets no reply        |
    \*-----------------------------------------------------------------*/
    for(unsigned int sends = 0; ; sends++)
    {
        razer_report report             = razer_create_report(0x00, RAZER_COMMAND_ID_GET_DEVICE_MODE, 0x02);
        razer_report response_report    = razer_create_response();
        razer_wireless_argb_reply reply = razer_wireless_argb_command(&report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS);

        if(reply == RAZER_WIRELESS_ARGB_NO_REPLY)
        {
            return(RAZER_WIRELESS_ARGB_NO_REPLY);
        }

        if((reply == RAZER_WIRELESS_ARGB_SUCCESS) && (response_report.arguments[0] == RAZER_DEVICE_MODE_SOFTWARE))
        {
            return(RAZER_WIRELESS_ARGB_SUCCESS);
        }

        if(sends == RAZER_WIRELESS_ARGB_MODE_SENDS)
        {
            break;
        }

        report                          = razer_create_device_mode_report(RAZER_DEVICE_MODE_SOFTWARE, 0x00);
        razer_usb_send(&report);
        std::this_thread::sleep_for(RAZER_WIRELESS_ARGB_MODE_INTERVAL);
    }

    LOG_WARNING("[%s] Controller did not enter software mode", name.c_str());

    return(RAZER_WIRELESS_ARGB_FAILED);
}

void RazerController::razer_wireless_argb_apply_custom_frame()
{
    /*-----------------------------------------------------------------*\
    | Called with argb_frame_mutex held, so each call costs at most one |
    | mode read and one command.  Synapse reads 0x00:0x84 before it     |
    | enters the custom frame effect.  If the controller left software  |
    | mode, one 0x00:0x04 goes out per call, paced by MODE_INTERVAL, up |
    | to MODE_SENDS in a row; anything else that fails waits            |
    | CUSTOM_FRAME_RETRY                                                |
    \*-----------------------------------------------------------------*/
    razer_report report             = razer_create_report(0x00, RAZER_COMMAND_ID_GET_DEVICE_MODE, 0x02);
    razer_report response_report    = razer_create_response();
    razer_wireless_argb_reply reply = razer_wireless_argb_command(&report, &response_report, 1);

    std::chrono::milliseconds retry = RAZER_WIRELESS_ARGB_CUSTOM_FRAME_RETRY;

    if((reply == RAZER_WIRELESS_ARGB_SUCCESS) && (response_report.arguments[0] == RAZER_DEVICE_MODE_SOFTWARE))
    {
        argb_mode_sends         = 0;

        report                  = razer_create_report(0x0F, 0x02, 0x06);
        response_report         = razer_create_response();
        report.arguments[2]     = 0x08;

        custom_frame_applied    = (razer_wireless_argb_command(&report, &response_report, 1) == RAZER_WIRELESS_ARGB_SUCCESS);
    }
    else if((reply == RAZER_WIRELESS_ARGB_SUCCESS) && (argb_mode_sends < RAZER_WIRELESS_ARGB_MODE_SENDS))
    {
        argb_mode_sends++;

        report                  = razer_create_device_mode_report(RAZER_DEVICE_MODE_SOFTWARE, 0x00);
        razer_usb_send(&report);

        retry                   = RAZER_WIRELESS_ARGB_MODE_INTERVAL;
    }
    else
    {
        argb_mode_sends         = 0;
    }

    if(!custom_frame_applied)
    {
        argb_custom_frame_retry_time = std::chrono::steady_clock::now() + retry;
    }
}

void RazerController::razer_wireless_argb_init()
{
    /*-----------------------------------------------------------------*\
    | Synapse's setup sequence, in its order, from a USB capture.  It   |
    | runs on every open (startup, replug, rescan).  The sizes read     |
    | with 0x0F:0x88 go back unchanged, and only if they could be read. |
    | Setup stops at the first command after 0x00:0x81 that gets no     |
    | reply at all.  0x00:0x81 never got a reply in the capture.        |
    | Firmware and serial are read once here and kept                   |
    \*-----------------------------------------------------------------*/
    static const unsigned char steps_before_sizes[][6] =
    {
        /* class, id,   size, arguments      */
        {  0x00,  0xB7, 0x01, 0x00, 0x00, 0x00 },
        {  0x0F,  0x02, 0x06, 0x01, 0x00, 0x03 },
        {  0x00,  0x93, 0x04, 0x00, 0x00, 0x00 },
        {  0x00,  0x87, 0x04, 0x00, 0x00, 0x00 },
        {  0x0F,  0x02, 0x06, 0x01, 0x00, 0x03 },
        {  0x07,  0x8E, 0x03, 0x00, 0x00, 0x00 },
        {  0x00,  0xC4, 0x01, 0x00, 0x00, 0x00 },
        {  0x00,  0xC7, 0x02, 0x00, 0x00, 0x00 },
        {  0x00,  0x36, 0x01, 0x01, 0x00, 0x00 },
    };

    auto replied = [this](razer_report* report)
    {
        razer_report response_report = razer_create_response();

        return(razer_wireless_argb_command(report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS) != RAZER_WIRELESS_ARGB_NO_REPLY);
    };

    razer_report report;
    bool         serial_replied = false;

    /*-----------------------------------------------------------------*\
    | Channel sizes to use if setup stops before they are read          |
    \*-----------------------------------------------------------------*/
    for(unsigned int channel = 0; channel < 3; channel++)
    {
        argb_device_zone_sizes[channel] = RAZER_WIRELESS_ARGB_FALLBACK_SIZE;
        argb_zone_sizes[channel]        = RAZER_WIRELESS_ARGB_FALLBACK_SIZE;
    }

    argb_firmware_string = razer_get_firmware();
    argb_serial_string   = razer_get_serial(&serial_replied);

    if(!serial_replied)
    {
        LOG_WARNING("[%s] Controller did not reply, setup skipped", name.c_str());
        return;
    }

    report = razer_create_report(0x00, 0x86, 0x03);

    if(!replied(&report) || (razer_wireless_argb_set_software_mode() == RAZER_WIRELESS_ARGB_NO_REPLY))
    {
        return;
    }

    for(unsigned int step = 0; step < (sizeof(steps_before_sizes) / sizeof(steps_before_sizes[0])); step++)
    {
        report              = razer_create_report(steps_before_sizes[step][0], steps_before_sizes[step][1], steps_before_sizes[step][2]);
        report.arguments[0] = steps_before_sizes[step][3];
        report.arguments[1] = steps_before_sizes[step][4];
        report.arguments[2] = steps_before_sizes[step][5];

        if(!replied(&report))
        {
            return;
        }
    }

    bool sizes_read     = razer_get_wireless_argb_zone_sizes();

    report              = razer_create_report(0x00, 0xB5, 0x08);
    report.arguments[0] = 0x03;
    report.arguments[1] = 0x03;

    if(!replied(&report))
    {
        return;
    }

    for(unsigned int pass = 0; pass < 2; pass++)
    {
        report = razer_create_report(0x00, (pass == 0) ? 0xB7 : 0xB8, 0x01);

        if(!replied(&report))
        {
            return;
        }

        if(sizes_read)
        {
            report              = razer_create_report(0x0F, 0x08, 0x07);
            report.arguments[0] = 0x03;

            for(unsigned int channel = 0; channel < 3; channel++)
            {
                report.arguments[1 + (channel * 2)] = RAZER_LED_ID_ARGB_CH_1 + channel;
                report.arguments[2 + (channel * 2)] = argb_device_zone_sizes[channel];
            }

            if(!replied(&report))
            {
                return;
            }
        }
    }

    report              = razer_create_report(0x00, 0x47, 0x02);
    report.arguments[0] = 0x01;
    report.arguments[1] = 0x01;

    if(!replied(&report))
    {
        return;
    }

    report = razer_create_report(0x00, 0x86, 0x03);
    replied(&report);
}

void RazerController::SetLEDs(RGBColor* colors)
{
    RazerFrameWriteScope frame_scope;

    if(dev_pid == RAZER_HUNTSMAN_V2_ANALOG_PID)
    {
        SetLEDsHuntsmanV2Analog(colors);
        return;
    }

    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        SetLEDsWirelessARGB(colors);
        return;
    }

    /*---------------------------------------------------------*\
    | Get the matrix layout information from the device list    |
    \*---------------------------------------------------------*/
    unsigned int matrix_cols = device_list[device_index]->cols;
    unsigned int matrix_rows = device_list[device_index]->rows;

    /*---------------------------------------------------------*\
    | Create an output array large enough to hold RGB data for  |
    | a single row                                              |
    \*---------------------------------------------------------*/
    unsigned char* output_array = new unsigned char[matrix_cols * 3];

    /*---------------------------------------------------------*\
    | Send one row of the custom frame at a time                |
    \*---------------------------------------------------------*/
    for (unsigned int row = 0; row < matrix_rows; row++)
    {
        unsigned int row_offset = (row * matrix_cols);

        /*-----------------------------------------------------*\
        | Fill the output array with RGB data                   |
        \*-----------------------------------------------------*/
        for(unsigned int col = 0; col < matrix_cols; col++)
        {
            unsigned int color_idx = col + row_offset;
            output_array[(col * 3) + 0] = (char)RGBGetRValue(colors[color_idx]);
            output_array[(col * 3) + 1] = (char)RGBGetGValue(colors[color_idx]);
            output_array[(col * 3) + 2] = (char)RGBGetBValue(colors[color_idx]);
        }

        /*-----------------------------------------------------*\
        | Send the output array to the device                   |
        \*-----------------------------------------------------*/
        std::this_thread::sleep_for(1ms);

        razer_set_custom_frame(row, 0, matrix_cols - 1, output_array);
    }

    std::this_thread::sleep_for(1ms);

    /*---------------------------------------------------------*\
    | Set custom mode to apply frame                            |
    \*---------------------------------------------------------*/
    razer_set_mode_custom();

    /*---------------------------------------------------------*\
    | Delete the output array                                   |
    \*---------------------------------------------------------*/
    delete[] output_array;
}

void RazerController::SetModeBreathingOneColor(unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_set_mode_breathing_one_color(red, grn, blu);
}

void RazerController::SetModeBreathingRandom()
{
    razer_set_mode_breathing_random();
}

void RazerController::SetModeBreathingTwoColors(unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2)
{
    razer_set_mode_breathing_two_colors(r1, g1, b1, r2, g2, b2);
}

void RazerController::SetModeOff()
{
    razer_set_mode_none();
}

void RazerController::SetModeSpectrumCycle()
{
    razer_set_mode_spectrum_cycle();
}

void RazerController::SetModeStatic(unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_set_mode_static(red, grn, blu);
}

void RazerController::SetModeWave(unsigned char direction)
{
    razer_set_mode_wave(direction);
}

/*---------------------------------------------------------------------------------*\
| The following effects are only offered when the firmware reports them in its      |
| supported effect list, which is only queried on extended matrix devices           |
\*---------------------------------------------------------------------------------*/

void RazerController::SetModeReactive(unsigned char speed, unsigned char red, unsigned char grn, unsigned char blu)
{
    unsigned char       colors[3]           = { red, grn, blu };
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_REACTIVE, 0x00, speed, 1, colors);

    razer_usb_send(&report);
}

void RazerController::SetModeStarlightRandom(unsigned char speed)
{
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_STARLIGHT, 0x00, speed, 0, NULL);

    razer_usb_send(&report);
}

void RazerController::SetModeStarlightOneColor(unsigned char speed, unsigned char red, unsigned char grn, unsigned char blu)
{
    unsigned char       colors[3]           = { red, grn, blu };
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_STARLIGHT, 0x01, speed, 1, colors);

    razer_usb_send(&report);
}

void RazerController::SetModeStarlightTwoColors(unsigned char speed, unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2)
{
    unsigned char       colors[6]           = { r1, g1, b1, r2, g2, b2 };
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_STARLIGHT, 0x02, speed, 2, colors);

    razer_usb_send(&report);
}

void RazerController::SetModeRipple(unsigned char red, unsigned char grn, unsigned char blu)
{
    unsigned char       colors[3]           = { red, grn, blu };
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_RIPPLE, 0x00, 0x1E, 1, colors);

    razer_usb_send(&report);
}

void RazerController::SetModeFire()
{
    /*-----------------------------------------------------*\
    | Firmware rejects fire without a color; Synapse always |
    | sends red                                             |
    \*-----------------------------------------------------*/
    unsigned char       colors[3]           = { 0xFF, 0x00, 0x00 };
    struct razer_report report              = razer_create_mode_effect_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, RAZER_EFFECT_ID_FIRE, 0x00, 0x00, 1, colors);

    razer_usb_send(&report);
}

bool RazerController::SupportsBreathing()
{
    /*-----------------------------------------------------*\
    | Breathing Mode is assumed as supported in hardware    |
    |   Add PIDs only for devices that DO NOT support the   |
    |   hardware breathing mode i.e. Packet captures show   |
    |   software driving the basic `Breathing` mode         |
    \*-----------------------------------------------------*/
    bool supports_breathing = true;

    /*-----------------------------------------------------*\
    | The firmware effect list is not exhaustive (the       |
    | Basilisk V3 Pro 35K and Mouse Dock Pro run wave but   |
    | don't list it), so it can only add modes              |
    \*-----------------------------------------------------*/
    if(effect_list_valid && supported_effects[RAZER_EFFECT_ID_BREATHING])
    {
        return(true);
    }

    switch(dev_pid)
    {
        /*-----------------------------------------------------*\
        | Mice                                                  |
        \*-----------------------------------------------------*/
        case RAZER_BASILISK_V3_PID:
        case RAZER_BASILISK_V3_35K_PID:
        case RAZER_BASILISK_V3_PRO_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_35K_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_BLUETOOTH_PID:
        case RAZER_BASILISK_V3_PRO_BLUETOOTH_PID:
        case RAZER_BASILISK_V4_PRO_WIRED_PID:
        case RAZER_BASILISK_V4_PRO_WIRELESS_PID:
            supports_breathing = false;
            break;
    }

    return(supports_breathing);
}

bool RazerController::SupportsReactive()
{
    /*-----------------------------------------------------*\
    | Reactive and ripple respond to the device's own input |
    | (key presses, clicks).  Devices without input, like   |
    | the Mouse Dock Pro, may list them but only show them  |
    | when Synapse links them to another device in software |
    \*-----------------------------------------------------*/
    return(effect_list_valid && supported_effects[RAZER_EFFECT_ID_REACTIVE] && razer_device_has_input());
}

bool RazerController::SupportsStarlight()
{
    return(effect_list_valid && supported_effects[RAZER_EFFECT_ID_STARLIGHT]);
}

bool RazerController::SupportsRipple()
{
    return(effect_list_valid && supported_effects[RAZER_EFFECT_ID_RIPPLE] && razer_device_has_input());
}

bool RazerController::razer_device_has_input()
{
    switch(device_list[device_index]->type)
    {
        case DEVICE_TYPE_KEYBOARD:
        case DEVICE_TYPE_MOUSE:
        case DEVICE_TYPE_KEYPAD:
            return(true);

        default:
            return(false);
    }
}

bool RazerController::SupportsFire()
{
    return(effect_list_valid && supported_effects[RAZER_EFFECT_ID_FIRE]);
}

bool RazerController::SupportsWave()
{
    bool supports_wave = false;

    if(effect_list_valid && supported_effects[RAZER_EFFECT_ID_WAVE])
    {
        return(true);
    }

    switch(dev_pid)
    {
        /*-----------------------------------------------------*\
        | Keyboards, Keypads, and Laptops                       |
        \*-----------------------------------------------------*/
        case RAZER_BLACKWIDOW_CHROMA_PID:
        case RAZER_BLACKWIDOW_CHROMA_TE_PID:
        case RAZER_BLACKWIDOW_CHROMA_V2_PID:
        case RAZER_BLACKWIDOW_OVERWATCH_PID:
        case RAZER_BLACKWIDOW_V3_PID:
        case RAZER_BLACKWIDOW_V3_PRO_WIRED_PID:
        case RAZER_BLACKWIDOW_V3_PRO_BLUETOOTH_PID:
        case RAZER_BLACKWIDOW_V3_PRO_WIRELESS_PID:
        case RAZER_BLACKWIDOW_V3_TKL_PID:
        case RAZER_BLACKWIDOW_V3_MINI_WIRED_PID:
        case RAZER_BLACKWIDOW_V3_MINI_WIRELESS_PID:
        case RAZER_BLACKWIDOW_V4_PID:
        case RAZER_BLACKWIDOW_V4_PRO_PID:
        case RAZER_BLACKWIDOW_V4_PRO_75_WIRED_PID:
        case RAZER_BLACKWIDOW_V4_PRO_75_WIRELESS_PID:
        case RAZER_BLACKWIDOW_V4_75_WIRED_PID:
        case RAZER_BLACKWIDOW_V4_X_PID:
        case RAZER_BLACKWIDOW_V4_TKL_WIRED_PID:
        case RAZER_BLACKWIDOW_V4_TKL_WIRELESS_PID:
        case RAZER_BLACKWIDOW_V4_LOWPROFILE_TKL_WIRED_PID:
        case RAZER_BLACKWIDOW_V4_LOWPROFILE_TKL_WIRELESS_PID:
        case RAZER_BLACKWIDOW_X_CHROMA_PID:
        case RAZER_BLACKWIDOW_X_CHROMA_TE_PID:
        case RAZER_BLADE_2016_PID:
        case RAZER_BLADE_LATE_2016_PID:
        case RAZER_BLADE_2018_ADVANCED_PID:
        case RAZER_BLADE_2018_MERCURY_PID:
        case RAZER_BLADE_2019_ADVANCED_PID:
        case RAZER_BLADE_2019_BASE_PID:
        case RAZER_BLADE_2019_MERCURY_PID:
        case RAZER_BLADE_2019_STUDIO_PID:
        case RAZER_BLADE_2020_ADVANCED_PID:
        case RAZER_BLADE_LATE_2020_PID:
        case RAZER_BLADE_2020_BASE_PID:
        case RAZER_BLADE_2021_ADVANCED_PID:
        case RAZER_BLADE_2021_BASE_PID:
        case RAZER_BLADE_2021_BASE_V2_PID:
        case RAZER_BLADE_LATE_2021_ADVANCED_PID:
        case RAZER_BLADE_14_2021_PID:
        case RAZER_BLADE_14_2022_PID:
        case RAZER_BLADE_14_2023_PID:
        case RAZER_BLADE_15_2022_PID:
        case RAZER_BLADE_PRO_2016_PID:
        case RAZER_BLADE_PRO_2017_PID:
        case RAZER_BLADE_PRO_2017_FULLHD_PID:
        case RAZER_BLADE_PRO_2019_PID:
        case RAZER_BLADE_PRO_LATE_2019_PID:
        case RAZER_BLADE_PRO_17_2020_PID:
        case RAZER_BLADE_PRO_17_2021_PID:
        case RAZER_BLADE_STEALTH_2016_PID:
        case RAZER_BLADE_STEALTH_LATE_2016_PID:
        case RAZER_BLADE_STEALTH_2017_PID:
        case RAZER_BLADE_STEALTH_LATE_2017_PID:
        case RAZER_BOOK_13_2020_PID:
        case RAZER_CYNOSA_CHROMA_PID:
        case RAZER_CYNOSA_V2_PID:
        case RAZER_DEATHSTALKER_CHROMA_PID:
        case RAZER_DEATHSTALKER_V2_PID:
        case RAZER_DEATHSTALKER_V2_PRO_TKL_WIRED_PID:
        case RAZER_DEATHSTALKER_V2_PRO_TKL_WIRELESS_PID:
        case RAZER_DEATHSTALKER_V2_PRO_WIRED_PID:
        case RAZER_DEATHSTALKER_V2_PRO_WIRELESS_PID:
        case RAZER_ORNATA_CHROMA_PID:
        case RAZER_ORNATA_CHROMA_V2_PID:
        case RAZER_ORNATA_V3_PID:
        case RAZER_ORNATA_V3_REV2_PID:
        case RAZER_ORNATA_V3_TKL_PID:
        case RAZER_ORNATA_V3_X_PID:
        case RAZER_HUNTSMAN_PID:
        case RAZER_HUNTSMAN_ELITE_PID:
        case RAZER_HUNTSMAN_MINI_PID:
        case RAZER_HUNTSMAN_MINI_ANALOG_PID:
        case RAZER_HUNTSMAN_TE_PID:
        case RAZER_HUNTSMAN_V2_ANALOG_PID:
        case RAZER_HUNTSMAN_V2_TKL_PID:
        case RAZER_HUNTSMAN_V2_PID:
        case RAZER_HUNTSMAN_V3_PRO_PID:
        case RAZER_HUNTSMAN_V3_PRO_TKL_WHITE_PID:
        case RAZER_HUNTSMAN_V3_PRO_TKL_8KHZ_PID:
        case RAZER_ORBWEAVER_CHROMA_PID:
        case RAZER_TARTARUS_PRO_PID:
        case RAZER_TARTARUS_V2_PID:

        /*-----------------------------------------------------*\
        | Mice                                                  |
        \*-----------------------------------------------------*/
        case RAZER_BASILISK_ULTIMATE_WIRED_PID:
        case RAZER_BASILISK_ULTIMATE_WIRELESS_PID:
        case RAZER_BASILISK_V3_PID:
        case RAZER_BASILISK_V3_35K_PID:
        case RAZER_BASILISK_V3_PRO_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_35K_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_WIRED_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_WIRELESS_PID:
        case RAZER_BASILISK_V3_PRO_35K_PG_BLUETOOTH_PID:
        case RAZER_BASILISK_V3_PRO_BLUETOOTH_PID:
        case RAZER_BASILISK_V4_PRO_WIRED_PID:
        case RAZER_BASILISK_V4_PRO_WIRELESS_PID:
        case RAZER_COBRA_PRO_WIRED_PID:
        case RAZER_COBRA_PRO_WIRELESS_PID:
        case RAZER_DIAMONDBACK_CHROMA_PID:
        case RAZER_MAMBA_2015_WIRED_PID:
        case RAZER_MAMBA_2015_WIRELESS_PID:
        case RAZER_MAMBA_ELITE_PID:
        case RAZER_MAMBA_TE_PID:
        case RAZER_NAGA_LEFT_HANDED_PID:

        /*-----------------------------------------------------*\
        | Headsets                                              |
        \*-----------------------------------------------------*/
        case RAZER_TIAMAT_71_V2_PID:

        /*-----------------------------------------------------*\
        | Accessories                                           |
        \*-----------------------------------------------------*/
        case RAZER_BASE_STATION_CHROMA_PID:
        case RAZER_BASE_STATION_V2_CHROMA_PID:
        case RAZER_CHARGING_PAD_CHROMA_PID:
        case RAZER_CHROMA_ADDRESSABLE_RGB_CONTROLLER_PID:
        case RAZER_CHROMA_MUG_PID:
        case RAZER_CHROMA_HDK_PID:
        case RAZER_CHROMA_PC_CASE_LIGHTING_KIT_PID:
        case RAZER_CORE_PID:
        case RAZER_CORE_X_PID:
        case RAZER_FIREFLY_PID:
        case RAZER_FIREFLY_V2_PID:
        case RAZER_FIREFLY_V2_PRO_PID:
        case RAZER_FIREFLY_HYPERFLUX_PID:
        case RAZER_LAPTOP_STAND_CHROMA_PID:
        case RAZER_LAPTOP_STAND_CHROMA_V2_PID:
        case RAZER_LEVIATHAN_V2_PID:
        case RAZER_LEVIATHAN_V2X_PID:
        case RAZER_MOUSE_BUNGEE_V3_CHROMA_PID:
        case RAZER_MOUSE_DOCK_PRO_PID:
        case RAZER_MOUSE_DOCK_V2_PRO_PID:
        case RAZER_NOMMO_CHROMA_PID:
        case RAZER_NOMMO_PRO_PID:
        case RAZER_O11_DYNAMIC_PID:
        case RAZER_RAPTOR_27_165HZ_PID:
        case RAZER_STRIDER_CHROMA_PID:
        case RAZER_THUNDERBOLT_4_DOCK_CHROMA_PID:
        case RAZER_THUNDERBOLT_5_DOCK_CHROMA_PID:

            supports_wave = true;
            break;
    }

    return(supports_wave);
}

/*-------------------------------------------------------------------------------------------------*\
| Private packet sending functions.                                                                 |
\*-------------------------------------------------------------------------------------------------*/

unsigned char RazerController::razer_calculate_crc(razer_report* report)
{
    /*---------------------------------------------------------*\
    | The second to last byte of report is a simple checksum    |
    | Just xor all bytes up with overflow and you are done      |
    \*---------------------------------------------------------*/
    unsigned char   crc         = 0;
    unsigned char*  report_ptr  = (unsigned char*)report;

    /*---------------------------------------------------------*\
    | The start and end checks here have been modified compared |
    | to the original OpenRazer version.  This is due to adding |
    | the report ID field to the razer_report structure for     |
    | compatibility with HIDAPI.                                |
    \*---------------------------------------------------------*/
    for(unsigned int i = 3; i < 89; i++)
    {
        crc ^= report_ptr[i];
    }

    return crc;
}

/*---------------------------------------------------------------------------------*\
| Basic report and response creation functions                                      |
\*---------------------------------------------------------------------------------*/

razer_report RazerController::razer_create_report(unsigned char command_class, unsigned char command_id, unsigned char data_size)
{
    razer_report new_report;

    /*---------------------------------------------------------*\
    | Zero out the new report                                   |
    \*---------------------------------------------------------*/
    memset(&new_report, 0, sizeof(razer_report));

    /*---------------------------------------------------------*\
    | Fill in the new report with the given parameters          |
    \*---------------------------------------------------------*/
    new_report.report_id            = report_index;
    new_report.status               = 0x00;
    new_report.transaction_id.id    = dev_transaction_id;
    new_report.remaining_packets    = 0x00;
    new_report.protocol_type        = 0x00;
    new_report.data_size            = data_size;

    /*---------------------------------------------------------*\
    | Synapse rolls the wireless ARGB controller's transaction  |
    | ID, see RAZER_WIRELESS_ARGB_TRANSACTION_IDS               |
    \*---------------------------------------------------------*/
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        new_report.transaction_id.id = razer_wireless_argb_next_transaction_id();
    }
    new_report.command_class        = command_class;
    new_report.command_id.id        = command_id;

    return new_report;
}

razer_report RazerController::razer_create_response()
{
    razer_report new_report;

    /*---------------------------------------------------------*\
    | Zero out the new report                                   |
    \*---------------------------------------------------------*/
    memset(&new_report, 0, sizeof(razer_report));

    /*---------------------------------------------------------*\
    | Fill in the new report with the given parameters          |
    \*---------------------------------------------------------*/
    new_report.report_id            = response_index;
    new_report.status               = 0x00;
    new_report.transaction_id.id    = dev_transaction_id;
    new_report.remaining_packets    = 0x00;
    new_report.protocol_type        = 0x00;
    new_report.command_class        = 0x00;
    new_report.command_id.id        = 0x00;
    new_report.data_size            = 0x00;

    return new_report;
}

/*---------------------------------------------------------------------------------*\
| Command report creation functions                                                 |
\*---------------------------------------------------------------------------------*/

razer_report RazerController::razer_create_addressable_size_report
    (
    unsigned char zone_1_size,
    unsigned char zone_2_size,
    unsigned char zone_3_size,
    unsigned char zone_4_size,
    unsigned char zone_5_size,
    unsigned char zone_6_size
    )
{
    razer_report report         = razer_create_report(0x0F, 0x08, 0x0D);

    report.arguments[0]         = 0x06;
    report.arguments[1]         = (zone_1_size == 0) ? 0x01 : 0x19;
    report.arguments[2]         = zone_1_size;
    report.arguments[3]         = (zone_2_size == 0) ? 0x02 : 0x19;
    report.arguments[4]         = zone_2_size;
    report.arguments[5]         = (zone_3_size == 0) ? 0x03 : 0x19;
    report.arguments[6]         = zone_3_size;
    report.arguments[7]         = (zone_4_size == 0) ? 0x04 : 0x19;
    report.arguments[8]         = zone_4_size;
    report.arguments[9]         = (zone_5_size == 0) ? 0x05 : 0x19;
    report.arguments[10]        = zone_5_size;
    report.arguments[11]        = (zone_6_size == 0) ? 0x06 : 0x19;
    report.arguments[12]        = zone_6_size;

    return report;
}

razer_report RazerController::razer_create_addressable_startup_detect_report(bool enable)
{
    razer_report report         = razer_create_report(0x00, 0x44, 0x01);

    report.arguments[0]         = enable;

    return report;
}

razer_report RazerController::razer_create_brightness_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char brightness)
{
    razer_report report         = razer_create_report(0x0F, 0x04, 0x03);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = brightness;

    return report;
}

razer_report RazerController::razer_create_brightness_standard_report(unsigned char variable_storage, unsigned char led_id, unsigned char brightness)
{
    razer_report report         = razer_create_report(0x03, 0x03, 0x03);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = brightness;

    return report;
}

razer_argb_report RazerController::razer_create_custom_frame_argb_report(unsigned char row_index, unsigned char stop_col, unsigned char* rgb_data)
{
    razer_argb_report report;

    /*---------------------------------------------------------*\
    | Zero out the new report                                   |
    \*---------------------------------------------------------*/
    memset(&report, 0, sizeof(razer_argb_report));

    /*---------------------------------------------------------*\
    | Fill in report header                                     |
    \*---------------------------------------------------------*/
    report.hid_id               = 0;

    if(row_index < (device_list[device_index]->rows - 1))
    {
        report.report_id        = 0x04;
    }
    else
    {
        report.report_id        = 0x84;
    }

    report.channel_1            = row_index;
    report.channel_2            = row_index;
    report.pad                  = 0;
    report.last_idx             = stop_col;

    /*---------------------------------------------------------*\
    | Copy in the RGB data                                      |
    \*---------------------------------------------------------*/
    memcpy(&report.color_data, rgb_data, (stop_col + 1) * 3);

    return report;
}

razer_report RazerController::razer_create_custom_frame_linear_report(unsigned char start_col, unsigned char stop_col, unsigned char* rgb_data)
{
    razer_report report         = razer_create_report(0x03, 0x0C, 0x32);
    size_t       row_length     = (size_t) (((stop_col + 1) - start_col) * 3);

    report.arguments[0]         = start_col;
    report.arguments[1]         = stop_col;

    /*---------------------------------------------------------*\
    | Copy in the RGB data                                      |
    \*---------------------------------------------------------*/
    memcpy(&report.arguments[2], rgb_data, row_length);

    return report;
}

razer_report RazerController::razer_create_custom_frame_extended_matrix_report(unsigned char row_index, unsigned char start_col, unsigned char stop_col, unsigned char* rgb_data)
{
    const size_t row_length     = (size_t)(((stop_col + 1) - start_col) * 3);
    const size_t packet_length  = row_length + 5;

    razer_report report         = razer_create_report(0x0F, 0x03, (unsigned char)packet_length);

    report.arguments[2]         = row_index;
    report.arguments[3]         = start_col;
    report.arguments[4]         = stop_col;

    /*---------------------------------------------------------*\
    | Copy in the RGB data                                      |
    \*---------------------------------------------------------*/
    memcpy(&report.arguments[5], rgb_data, row_length);

    return report;
}

razer_report RazerController::razer_create_custom_frame_standard_matrix_report(unsigned char row_index, unsigned char start_col, unsigned char stop_col, unsigned char* rgb_data)
{
    const size_t row_length     = (size_t)(((stop_col + 1) - start_col) * 3);
    const size_t packet_length  = row_length + 4;

    razer_report report         = razer_create_report(0x03, 0x0B, (unsigned char)packet_length);

    report.arguments[0]         = 0xFF;
    report.arguments[1]         = row_index;
    report.arguments[2]         = start_col;
    report.arguments[3]         = stop_col;

    /*---------------------------------------------------------*\
    | Copy in the RGB data                                      |
    \*---------------------------------------------------------*/
    memcpy(&report.arguments[4], rgb_data, row_length);

    return report;
}

razer_report RazerController::razer_create_device_mode_report(unsigned char mode, unsigned char param)
{
    razer_report report         = razer_create_report(0x00, 0x04, 0x02);

    report.arguments[0]         = mode;
    report.arguments[1]         = param;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_one_color_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x09);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x02;

    report.arguments[3]         = 0x01;
    report.arguments[5]         = 0x01;

    report.arguments[6]         = red;
    report.arguments[7]         = grn;
    report.arguments[8]         = blu;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_one_color_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/, unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x08);

    report.arguments[0]         = 0x03;
    report.arguments[1]         = 0x01;
    report.arguments[2]         = red;
    report.arguments[3]         = grn;
    report.arguments[4]         = blu;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_random_extended_matrix_report(unsigned char variable_storage, unsigned char led_id)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x06);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x02;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_random_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x08);

    report.arguments[0]         = 0x03;
    report.arguments[1]         = 0x03;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_two_colors_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x0C);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x02;

    report.arguments[3]         = 0x02;
    report.arguments[5]         = 0x02;

    report.arguments[6]         = r1;
    report.arguments[7]         = g1;
    report.arguments[8]         = b1;
    report.arguments[9]         = r2;
    report.arguments[10]        = g2;
    report.arguments[11]        = b2;

    return report;
}

razer_report RazerController::razer_create_mode_breathing_two_colors_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/, unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x08);

    report.arguments[0]         = 0x03;
    report.arguments[1]         = 0x02;
    report.arguments[2]         = r1;
    report.arguments[3]         = g1;
    report.arguments[4]         = b1;
    report.arguments[5]         = r2;
    report.arguments[6]         = g2;
    report.arguments[7]         = b2;

    return report;
}

razer_report RazerController::razer_create_mode_custom_extended_matrix_report()
{
    struct razer_report report  = razer_create_report(0x0F, 0x02, 0x0C);

    report.arguments[0]         = 0x00;
    report.arguments[1]         = 0x00;
    report.arguments[2]         = 0x08;

    return report;
}

razer_report RazerController::razer_create_mode_custom_standard_matrix_report(unsigned char variable_storage)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x02);

    report.arguments[0]         = 0x05;
    report.arguments[1]         = variable_storage;

    return report;
}

razer_report RazerController::razer_create_mode_none_extended_matrix_report(unsigned char variable_storage, unsigned char led_id)
{
    struct razer_report report  = razer_create_report(0x0F, 0x02, 06);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x00;

    return report;
}

razer_report RazerController::razer_create_mode_none_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/)
{
    struct razer_report report  = razer_create_report(0x03, 0x0A, 0x01);

    report.arguments[0]         = 0x00;

    return report;
}

razer_report RazerController::razer_create_mode_spectrum_cycle_extended_matrix_report(unsigned char variable_storage, unsigned char led_id)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x06);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x03;

    return report;
}

razer_report RazerController::razer_create_mode_spectrum_cycle_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x01);

    report.arguments[0]         = 0x04;

    return report;
}

razer_report RazerController::razer_create_mode_static_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x09);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x01;

    report.arguments[5]         = 0x01;
    report.arguments[6]         = red;
    report.arguments[7]         = grn;
    report.arguments[8]         = blu;

    return report;
}

razer_report RazerController::razer_create_mode_static_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/, unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x04);

    report.arguments[0]         = 0x06;
    report.arguments[1]         = red;
    report.arguments[2]         = grn;
    report.arguments[3]         = blu;

    return report;
}

razer_report RazerController::razer_create_mode_wave_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char direction)
{
    razer_report report         = razer_create_report(0x0F, 0x02, 0x06);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = 0x04;

    report.arguments[3]         = direction;
    report.arguments[4]         = 0x28;

    return report;
}

razer_report RazerController::razer_create_mode_effect_extended_matrix_report(unsigned char variable_storage, unsigned char led_id, unsigned char effect_id, unsigned char flags, unsigned char rate, unsigned char color_count, unsigned char* colors)
{
    /*---------------------------------------------------------*\
    | Arguments are storage, LED, effect, flags (sub-mode or    |
    | direction), rate (speed or duration), color count, and    |
    | the RGB triplets                                          |
    \*---------------------------------------------------------*/
    razer_report report         = razer_create_report(0x0F, 0x02, (unsigned char)(0x06 + (color_count * 3)));

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = effect_id;
    report.arguments[3]         = flags;
    report.arguments[4]         = rate;
    report.arguments[5]         = color_count;

    if(color_count > 0)
    {
        memcpy(&report.arguments[6], colors, color_count * 3);
    }

    return report;
}

razer_report RazerController::razer_create_mode_wave_standard_matrix_report(unsigned char /*variable_storage*/, unsigned char /*led_id*/, unsigned char direction)
{
    razer_report report         = razer_create_report(0x03, 0x0A, 0x02);

    report.arguments[0]         = 0x01;
    report.arguments[1]         = direction;

    return report;
}

razer_report RazerController::razer_create_set_led_rgb_report(unsigned char variable_storage, unsigned char led_id, unsigned char* rgb_data)
{
    razer_report report         = razer_create_report(0x03, 0x01, 0x05);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;
    report.arguments[2]         = rgb_data[0];
    report.arguments[3]         = rgb_data[1];
    report.arguments[4]         = rgb_data[2];

    return report;
}

razer_report RazerController::razer_create_set_led_effect_report(unsigned char variable_storage, unsigned char led_id, unsigned char effect)
{
    razer_report report         = razer_create_report(0x03, 0x02, 0x03);

    report.arguments[0]         = variable_storage;
    report.arguments[1]         = led_id;

    if(effect > 5)
    {
        report.arguments[2]     = 5;
    }
    else
    {
        report.arguments[2]     = effect;
    }

    return report;
}

/*---------------------------------------------------------------------------------*\
| Get functions (request information from device)                                   |
\*---------------------------------------------------------------------------------*/

unsigned char RazerController::razer_get_device_mode()
{
    std::string         firmware_string         = "";
    struct razer_report report                  = razer_create_report(0x00, RAZER_COMMAND_ID_GET_DEVICE_MODE, 0x02);
    struct razer_report response_report         = razer_create_response();

    std::this_thread::sleep_for(2ms);

    /*---------------------------------------------------------*\
    | A skipped send would read another program's reply that    |
    | is still buffered in the device                           |
    \*---------------------------------------------------------*/
    if(razer_usb_send(&report) >= 0)
    {
        std::this_thread::sleep_for(5ms);
        razer_usb_receive(&response_report);
    }

    return(response_report.arguments[0]);
}

std::string RazerController::razer_get_firmware()
{
    std::string         firmware_string         = "";
    struct razer_report report                  = razer_create_report(0x00, RAZER_COMMAND_ID_GET_FIRMWARE_VERSION, 0x02);
    struct razer_report response_report         = razer_create_response();

    /*---------------------------------------------------------*\
    | The wireless ARGB controller replies later than a single  |
    | query waits, so wait for the reply to this command        |
    \*---------------------------------------------------------*/
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        if(razer_wireless_argb_command(&report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS) != RAZER_WIRELESS_ARGB_SUCCESS)
        {
            response_report = razer_create_response();
        }
    }
    else
    {
        /*-------------------------------------------------------------*\
        | Devices behind a receiver answer busy first, so wait for the  |
        | final response. On failure, the last response is used.        |
        \*-------------------------------------------------------------*/
        razer_usb_query(&report, &response_report);
    }

    firmware_string = "v" + std::to_string(response_report.arguments[0]) + "." + std::to_string(response_report.arguments[1]);

    return firmware_string;
}

void RazerController::SetWaitForResponse(bool wait)
{
    wait_for_response = wait;
}

std::string RazerController::razer_get_serial(bool* replied)
{
    char                serial_string[64]   = "";
    struct razer_report report              = razer_create_report(0x00, RAZER_COMMAND_ID_GET_SERIAL_STRING, 0x16);
    struct razer_report response_report     = razer_create_response();

    /*---------------------------------------------------------*\
    | The wireless ARGB controller replies later than a single  |
    | query waits, which returns a blank serial or another      |
    | command's reply, so wait for the reply to this command    |
    \*---------------------------------------------------------*/
    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        razer_wireless_argb_reply reply = razer_wireless_argb_command(&report, &response_report, RAZER_WIRELESS_ARGB_COMMAND_ATTEMPTS);

        if(replied != nullptr)
        {
            *replied = (reply != RAZER_WIRELESS_ARGB_NO_REPLY);
        }

        if(reply != RAZER_WIRELESS_ARGB_SUCCESS)
        {
            response_report = razer_create_response();
        }
    }
    else
    {
        /*-------------------------------------------------------------*\
        | Devices behind a receiver answer busy first, so wait for the  |
        | final response. On failure, the last response is used.        |
        \*-------------------------------------------------------------*/
        razer_usb_query(&report, &response_report);
    }

    memcpy(&serial_string[0], &response_report.arguments[0], 22);
    serial_string[22] = '\0';

    for(size_t i = 0; i < 22; i++)
    {
        if(serial_string[i] < 30 || serial_string[i] > 126)
        {
            serial_string[i] = ' ';
        }
    }

    std::string ret_string = serial_string;
    return ret_string;
}

bool RazerController::razer_usb_query(razer_report* report, razer_report* response_report)
{
    /*-----------------------------------------------------------------*\
    | Other software may be talking to the same device, so only accept  |
    | a final response to this command and resend if it gets lost       |
    \*-----------------------------------------------------------------*/
    for(unsigned int send_attempt = 0; send_attempt < 3; send_attempt++)
    {
        std::this_thread::sleep_for(2ms);

        if(razer_usb_send(report) < 0)
        {
            continue;
        }

        for(unsigned int read_attempt = 0; read_attempt < 25; read_attempt++)
        {
            *response_report = razer_create_response();

            std::this_thread::sleep_for(2ms);
            razer_usb_receive(response_report);

            if((response_report->transaction_id.id == report->transaction_id.id)
            && (response_report->command_class     == report->command_class)
            && (response_report->command_id.id     == report->command_id.id)
            && (response_report->status            != RAZER_STATUS_NEW)
            && (response_report->status            != RAZER_STATUS_BUSY))
            {
                return(true);
            }
        }
    }

    return(false);
}

void RazerController::razer_get_supported_effects()
{
    /*-----------------------------------------------------------------*\
    | Extended matrix devices list their lighting regions (0x0F:0x80,   |
    | 5 byte records starting with the region/LED ID) and the effects   |
    | each region supports (0x0F:0x81).  Devices that address a single  |
    | LED ID only need that one; devices driven through LED ID 0 get    |
    | the effects every region supports.  If anything fails, the PID    |
    | based support checks are used instead.                            |
    \*-----------------------------------------------------------------*/
    if((matrix_type != RAZER_MATRIX_TYPE_EXTENDED) && (matrix_type != RAZER_MATRIX_TYPE_EXTENDED_ARGB))
    {
        return;
    }

    unsigned char regions[16];
    unsigned int  region_count = 0;

    if(dev_led_id != RAZER_LED_ID_ZERO)
    {
        regions[region_count++] = dev_led_id;
    }
    else
    {
        struct razer_report report          = razer_create_report(0x0F, 0x80, 0x50);
        struct razer_report response_report = razer_create_response();

        if(!razer_usb_query(&report, &response_report) || (response_report.status != RAZER_STATUS_SUCCESS))
        {
            return;
        }

        for(unsigned int offset = 0; ((offset + 4) < sizeof(response_report.arguments)) && (region_count < 16); offset += 5)
        {
            if(response_report.arguments[offset] == 0x00)
            {
                break;
            }

            regions[region_count++] = response_report.arguments[offset];
        }
    }

    bool first_region = true;

    for(unsigned int region_idx = 0; region_idx < region_count; region_idx++)
    {
        struct razer_report report          = razer_create_report(0x0F, 0x81, 0x50);
        struct razer_report response_report = razer_create_response();
        bool                region_effects[256];

        report.arguments[0]                 = regions[region_idx];

        if(!razer_usb_query(&report, &response_report) || (response_report.status != RAZER_STATUS_SUCCESS))
        {
            return;
        }

        memset(region_effects, 0, sizeof(region_effects));

        for(unsigned int arg_idx = 1; (arg_idx < response_report.data_size) && (arg_idx < sizeof(response_report.arguments)); arg_idx++)
        {
            region_effects[response_report.arguments[arg_idx]] = true;
        }

        for(unsigned int effect_idx = 0; effect_idx < 256; effect_idx++)
        {
            supported_effects[effect_idx] = first_region ? region_effects[effect_idx] : (supported_effects[effect_idx] && region_effects[effect_idx]);
        }

        first_region = false;
    }

    effect_list_valid = !first_region;
}

unsigned int RazerController::GetPairedDevicePIDs(unsigned short* pids, unsigned int max_pids)
{
    /*-----------------------------------------------------------------*\
    | Wireless receivers (the Mouse Dock Pro, HyperSpeed dongles) list  |
    | their pairing slots: a slot count followed by a connection status |
    | (1 = connected) and a big endian PID (0xFFFF = empty) per slot.   |
    | Paired devices are reported whether or not they are connected, as |
    | a sleeping mouse only reconnects once it is used.  Devices that   |
    | are not receivers reject the command.                             |
    \*-----------------------------------------------------------------*/
    struct razer_report report                  = razer_create_report(0x00, RAZER_COMMAND_ID_GET_WIRELESS_CONNECTIONS, 0x50);
    struct razer_report response_report         = razer_create_response();
    unsigned int        pid_count               = 0;

    if(!razer_usb_query(&report, &response_report) || (response_report.status != RAZER_STATUS_SUCCESS))
    {
        return(0);
    }

    unsigned int slot_count = response_report.arguments[0];

    for(unsigned int slot = 0; (slot < slot_count) && (((slot * 3) + 3) < sizeof(response_report.arguments)); slot++)
    {
        unsigned short slot_pid = (response_report.arguments[(slot * 3) + 2] << 8) | response_report.arguments[(slot * 3) + 3];

        if((slot_pid != 0x0000) && (slot_pid != 0xFFFF) && (pid_count < max_pids))
        {
            pids[pid_count] = slot_pid;
            pid_count++;
        }
    }

    return(pid_count);
}

void RazerController::razer_get_keyboard_info(unsigned char* layout, unsigned char* variant)
{
    struct razer_report report              = razer_create_report(0x00, RAZER_COMMAND_ID_GET_KEYBOARD_INFO, 0x00);
    struct razer_report response_report     = razer_create_response();

    std::this_thread::sleep_for(1ms);

    if(razer_usb_send(&report) >= 0)
    {
        std::this_thread::sleep_for(1ms);
        razer_usb_receive(&response_report);
    }

    *layout = response_report.arguments[0];
    *variant = response_report.arguments[1];
}

unsigned char RazerController::GetKeyboardLayoutType()
{
    unsigned char layout;
    unsigned char variant;

    RazerController::razer_get_keyboard_info(&layout, &variant);

    switch(layout)
    {
        case RAZER_KEYBOARD_LAYOUT_US:
        case RAZER_KEYBOARD_LAYOUT_RUSSIAN:                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_CHT:                    // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_TURKISH:                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_THAILAND:               // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_ARABIC:                 // Unconfirmed
            return RAZER_LAYOUT_TYPE_ANSI;

        case RAZER_KEYBOARD_LAYOUT_GREEK:                  // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_UK:
        case RAZER_KEYBOARD_LAYOUT_NORDIC:
        case RAZER_KEYBOARD_LAYOUT_KOREAN:                 // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_PORTUGESE_BRAZIL:       // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SPANISH_LATIN_AMERICAN: // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SWISS:                  // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SPANISH_EUR:            // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_ITALIAN:                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_PORTUGESE_PORTUGA:      // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_HEBREW:                 // Unconfirmed
            return RAZER_LAYOUT_TYPE_ISO;

        case RAZER_KEYBOARD_LAYOUT_FRENCH:
            return RAZER_LAYOUT_TYPE_AZERTY;

        case RAZER_KEYBOARD_LAYOUT_JAPAN:                  // Unconfirmed
            return RAZER_LAYOUT_TYPE_JIS;

        case RAZER_KEYBOARD_LAYOUT_GERMAN:
            return RAZER_LAYOUT_TYPE_QWERTZ;

        default:
            return RAZER_LAYOUT_TYPE_ALL;
    }
}

std::string RazerController::GetKeyboardLayoutString()
{
    unsigned char layout;
    unsigned char variant;

    RazerController::razer_get_keyboard_info(&layout, &variant);

    switch(layout)
    {
        case RAZER_KEYBOARD_LAYOUT_US:                     return "US (ANSI)";
        case RAZER_KEYBOARD_LAYOUT_GERMAN:                 return "German (QWERTZ)";
        case RAZER_KEYBOARD_LAYOUT_GREEK:                  return "Greek (ISO)";                   // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_FRENCH:                 return "French (ISO)";
        case RAZER_KEYBOARD_LAYOUT_RUSSIAN:                return "Russian (ANSI)";                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_UK:                     return "UK (ISO)";
        case RAZER_KEYBOARD_LAYOUT_NORDIC:                 return "Nordic (ISO)";
        case RAZER_KEYBOARD_LAYOUT_CHT:                    return "Chinese Traditional (ANSI)";    // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_KOREAN:                 return "Korean (ISO)";                  // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_TURKISH:                return "Turkish (ANSI)";                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_THAILAND:               return "Thai (ANSI)";                   // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_JAPAN:                  return "Japanese (JIS)";                // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_PORTUGESE_BRAZIL:       return "Portugese (Brazil) (ISO)";      // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SPANISH_LATIN_AMERICAN: return "Spanish (Latin america) (ISO)"; // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SWISS:                  return "Swiss (ISO)";                   // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_SPANISH_EUR:            return "Spanish (Europe) (ISO)";        // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_ITALIAN:                return "Italian (ISO)";                 // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_PORTUGESE_PORTUGA:      return "Portugese (Portugal) (ISO)";    // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_HEBREW:                 return "Hebrew (ISO)";                  // Unconfirmed
        case RAZER_KEYBOARD_LAYOUT_ARABIC:                 return "Arabic (ANSI)";                 // Unconfirmed
        default:
            std::string tmp = "Unknown: ";
            tmp.append(std::to_string(layout));
            return tmp;
    }
}

std::string RazerController::GetVariantName()
{
    unsigned char layout;
    unsigned char variant;

    RazerController::razer_get_keyboard_info(&layout, &variant);

    switch(variant)
    {
        case RAZER_KEYBOARD_VARIANT_BLACK:   return "Black";
        case RAZER_KEYBOARD_VARIANT_QUARTZ:  return "Quartz";
        case RAZER_KEYBOARD_VARIANT_MERCURY: return "Mercury";
        default:                             return "Unkown Variant";
    }
}

/*---------------------------------------------------------------------------------*\
| Set functions (send information to device)                                        |
\*---------------------------------------------------------------------------------*/

void RazerController::razer_set_brightness(unsigned char brightness)
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_brightness_standard_report(RAZER_STORAGE_NO_SAVE, dev_led_id, brightness);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
            report                          = razer_create_brightness_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, brightness);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            {
            /*-------------------------------------------------*\
            | One LED ID per channel.  Synapse sends storage    |
            | 0x01 to the wireless controller                   |
            \*-------------------------------------------------*/
            unsigned char storage           = (dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID) ? RAZER_STORAGE_SAVE : RAZER_STORAGE_NO_SAVE;

            for(unsigned int channel = 0; channel < device_list[device_index]->rows; channel++)
            {
                report                      = razer_create_brightness_extended_matrix_report(storage, RAZER_LED_ID_ARGB_CH_1 + channel, brightness);
                razer_usb_send(&report);
            }
            }
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_brightness_standard_report(RAZER_STORAGE_NO_SAVE, dev_led_id, brightness);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_custom_frame(unsigned char row_index, unsigned char start_col, unsigned char stop_col, unsigned char* rgb_data)
{
    razer_argb_report   argb_report;
    razer_report        report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
            report                          = razer_create_custom_frame_standard_matrix_report(row_index, start_col, stop_col, rgb_data);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
            report                          = razer_create_custom_frame_extended_matrix_report(row_index, start_col, stop_col, rgb_data);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_custom_frame_linear_report(start_col, stop_col, rgb_data);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            argb_report                     = razer_create_custom_frame_argb_report(row_index, stop_col, rgb_data);
            razer_usb_send_argb(&argb_report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, rgb_data);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, &rgb_data[3]);
                    razer_usb_send(&report);
                    break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, &rgb_data[3]);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | The Orbweaver Chroma has an unusual matrix layout |
                | and the following code allows it to present as a  |
                | 5x5 matrix.  The hardware layout is:              |
                |                                                   |
                |   XX  XX  XX  XX  XX  XX  XX                      |
                |   XX  01  02  03  04  05  XX                      |
                |   XX  06  07  08  09  10  XX                      |
                |   XX  11  12  13  14  15  XX                      |
                |   XX  16  XX  17  18  19  20                      |
                |                                                   |
                | It uses a standard matrix report and transaction  |
                | ID 0x3F                                           |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    if(row_index != 3)
                    {
                        report              = razer_create_custom_frame_standard_matrix_report(row_index + 1, start_col + 1, stop_col + 1, rgb_data);
                        razer_usb_send(&report);
                    }
                    else
                    {
                        unsigned char rgb_data_adj[6*3];

                        memcpy(&rgb_data_adj[0], &rgb_data[0], 3);
                        memcpy(&rgb_data_adj[6], &rgb_data[3], 3*4);

                        report              = razer_create_custom_frame_standard_matrix_report(row_index + 1, start_col + 1, stop_col + 2, rgb_data_adj);
                        razer_usb_send(&report);
                    }
                    break;
            }
            break;
    }
}

void RazerController::razer_set_device_mode(unsigned char device_mode)
{
    razer_report report                  = razer_create_device_mode_report(device_mode, 0x00);
    razer_usb_send(&report);
}

void RazerController::razer_set_mode_breathing_one_color(unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_breathing_one_color_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_breathing_one_color_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            unsigned char rgb_data[6];
            rgb_data[0]             = red;
            rgb_data[1]             = grn;
            rgb_data[2]             = blu;
            rgb_data[3]             = red;
            rgb_data[4]             = grn;
            rgb_data[5]             = blu;

            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 2);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 2);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, &rgb_data[3]);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, 2);
                    razer_usb_send(&report);
                break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 2);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, &rgb_data[3]);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 2);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 2);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_breathing_one_color_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_breathing_random()
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_breathing_random_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_breathing_random_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_breathing_random_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_breathing_two_colors(unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2)
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_breathing_two_colors_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, r1, g1, b1, r2, g2, b2);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_breathing_two_colors_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, r1, g1, b1, r2, g2, b2);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_breathing_two_colors_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, r1, g1, b1, r2, g2, b2);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_custom()
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_custom_standard_matrix_report(RAZER_STORAGE_NO_SAVE);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
            report                          = razer_create_mode_custom_extended_matrix_report();
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_custom_standard_matrix_report(RAZER_STORAGE_NO_SAVE);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_none()
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_none_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_none_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            unsigned char rgb_data[6];
            rgb_data[0]             = 0x00;
            rgb_data[1]             = 0x00;
            rgb_data[2]             = 0x00;
            rgb_data[3]             = 0x00;
            rgb_data[4]             = 0x00;
            rgb_data[5]             = 0x00;

            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, &rgb_data[3]);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, 0);
                    razer_usb_send(&report);
                break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, &rgb_data[3]);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_none_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_spectrum_cycle()
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_spectrum_cycle_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_spectrum_cycle_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 4);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 4);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, 4);
                    razer_usb_send(&report);
                break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 4);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 4);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 4);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_spectrum_cycle_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_static(unsigned char red, unsigned char grn, unsigned char blu)
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_static_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_static_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            unsigned char rgb_data[6];
            rgb_data[0]             = red;
            rgb_data[1]             = grn;
            rgb_data[2]             = blu;
            rgb_data[3]             = red;
            rgb_data[4]             = grn;
            rgb_data[5]             = blu;

            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use individual LED effect reports   |
                \*-------------------------------------------------*/
                case RAZER_TARTARUS_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_DEATHADDER_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, &rgb_data[3]);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_LOGO, 0);
                    razer_usb_send(&report);
                break;

                case RAZER_NAGA_EPIC_CHROMA_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, &rgb_data[3]);
                    razer_usb_send(&report);

                    std::this_thread::sleep_for(1ms);

                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_BACKLIGHT, 0);
                    razer_usb_send(&report);
                    break;

                case RAZER_MAMBA_2012_WIRED_PID:
                case RAZER_MAMBA_2012_WIRELESS_PID:
                    report                  = razer_create_set_led_rgb_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, rgb_data);
                    razer_usb_send(&report);
                    report                  = razer_create_set_led_effect_report(RAZER_STORAGE_NO_SAVE, RAZER_LED_ID_SCROLL_WHEEL, 0);
                    razer_usb_send(&report);
                    break;

                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_static_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, red, grn, blu);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

void RazerController::razer_set_mode_wave(unsigned char direction)
{
    razer_report report;

    switch(matrix_type)
    {
        case RAZER_MATRIX_TYPE_STANDARD:
        case RAZER_MATRIX_TYPE_LINEAR:
            report                          = razer_create_mode_wave_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, direction);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_EXTENDED:
        case RAZER_MATRIX_TYPE_EXTENDED_ARGB:
            report                          = razer_create_mode_wave_extended_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, direction);
            razer_usb_send(&report);
            break;

        case RAZER_MATRIX_TYPE_CUSTOM:
            switch(dev_pid)
            {
                /*-------------------------------------------------*\
                | These devices use standard matrix reports         |
                \*-------------------------------------------------*/
                case RAZER_ORBWEAVER_CHROMA_PID:
                    report                  = razer_create_mode_wave_standard_matrix_report(RAZER_STORAGE_NO_SAVE, dev_led_id, direction);
                    razer_usb_send(&report);
                    break;
            }
            break;
    }
}

/*---------------------------------------------------------------------------------*\
| USB transfer functions                                                            |
\*---------------------------------------------------------------------------------*/

static long long razer_elapsed_ms(std::chrono::steady_clock::time_point start)
{
    return(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

static const char* razer_guard_skip_text(char* text, size_t size, const char* transfer, unsigned long wait_error)
{
    if(wait_error != 0)
    {
        snprintf(text, size, "guard mutex wait failed (Windows error %lu, 6 = mutex never opened), skipped %s", wait_error, transfer);
    }
    else
    {
        snprintf(text, size, "guard wait timed out, skipped %s", transfer);
    }

    return(text);
}

void RazerController::razer_usb_log_transfer(const char* operation, int ret, long long elapsed_ms)
{
    if(ret >= 0 && elapsed_ms <= RAZER_SLOW_TRANSFER_MS)
    {
        return;
    }

    std::lock_guard<std::mutex> log_lock(transfer_log_mutex);

    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    if(transfer_log_time != std::chrono::steady_clock::time_point() && (now - transfer_log_time) < RAZER_TRANSFER_LOG_INTERVAL)
    {
        transfer_log_suppressed++;
        return;
    }

    LOG_WARNING("[%s] 1532:%04X %s returned %d after %lld ms (%u more slow or failed since the last report)", name.c_str(), dev_pid, operation, ret, elapsed_ms, transfer_log_suppressed);

    transfer_log_time       = now;
    transfer_log_suppressed = 0;
}

int RazerController::razer_usb_receive(razer_report* report)
{
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    int ret = hid_get_feature_report(dev, (unsigned char*)report, sizeof(*report));

    razer_usb_log_transfer("get feature report", ret, razer_elapsed_ms(start));

    return(ret);
}

int RazerController::razer_usb_send(razer_report* report)
{
    report->crc = razer_calculate_crc(report);

    /*-----------------------------------------------------------------*\
    | A wireless ARGB controller command waits while another thread's   |
    | command and reply are in flight, see razer_wireless_argb_command  |
    \*-----------------------------------------------------------------*/
    std::unique_lock<std::recursive_mutex> query_lock(argb_query_mutex, std::defer_lock);

    if(dev_pid == RAZER_CHROMA_WIRELESS_ARGB_CONTROLLER_PID)
    {
        query_lock.lock();
    }

    std::lock_guard<std::mutex> send_lock(send_mutex);

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    unsigned long   wait_error  = 0;
    unsigned int    attempts    = razer_frame_write ? 1 : RAZER_GUARD_ONE_SHOT_ATTEMPTS;
    bool            acquired    = false;

    for(unsigned int attempt = 0; (attempt < attempts) && !acquired && (wait_error == 0); attempt++)
    {
        acquired = guard->TryAcquire(razer_frame_write, &wait_error);
    }

    if(!acquired)
    {
        char text[128];
        razer_usb_log_transfer(razer_guard_skip_text(text, sizeof(text), "send", wait_error), -1, razer_elapsed_ms(start));
        return(-1);
    }

    long long guard_ms      = razer_elapsed_ms(start);
    long long poll_ms       = 0;
    int       poll_ret      = 0;

    start                   = std::chrono::steady_clock::now();
    int ret = hid_send_feature_report(dev, (unsigned char*)report, sizeof(*report));
    long long send_ms       = razer_elapsed_ms(start);

    /*-----------------------------------------------------------------*\
    | Devices behind a receiver (e.g. a mouse on the Mouse Dock Pro)    |
    | report busy while the command is relayed and drop any command     |
    | sent in the meantime, so poll until this command completes        |
    \*-----------------------------------------------------------------*/
    if(wait_for_response && ret >= 0)
    {
        for(unsigned int attempt = 0; attempt < 50; attempt++)
        {
            razer_report response = razer_create_response();

            std::this_thread::sleep_for(2ms);

            start       = std::chrono::steady_clock::now();
            poll_ret    = hid_get_feature_report(dev, (unsigned char*)&response, sizeof(response));
            poll_ms     = (std::max)(poll_ms, razer_elapsed_ms(start));

            if(poll_ret < 0)
            {
                break;
            }

            if((response.transaction_id.id == report->transaction_id.id)
            && (response.command_class == report->command_class)
            && (response.command_id.id == report->command_id.id)
            && (response.status != RAZER_STATUS_NEW)
            && (response.status != RAZER_STATUS_BUSY))
            {
                break;
            }
        }
    }

    guard->Release();

    razer_usb_log_transfer("guard wait", 0, guard_ms);
    razer_usb_log_transfer("send feature report", ret, send_ms);
    razer_usb_log_transfer("busy poll get feature report", poll_ret, poll_ms);

    return(ret);
}

int RazerController::razer_usb_send_argb(razer_argb_report* report)
{
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    unsigned long wait_error = 0;

    if(!guard->TryAcquire(true, &wait_error))
    {
        char text[128];
        razer_usb_log_transfer(razer_guard_skip_text(text, sizeof(text), "ARGB send", wait_error), -1, razer_elapsed_ms(start));
        return(-1);
    }

    long long guard_ms = razer_elapsed_ms(start);

    start   = std::chrono::steady_clock::now();
    int ret = hid_send_feature_report(dev_argb, (unsigned char*)report, argb_report_size);
    long long send_ms  = razer_elapsed_ms(start);

    guard->Release();

    razer_usb_log_transfer("guard wait", 0, guard_ms);
    razer_usb_log_transfer("ARGB send feature report", ret, send_ms);

    return(ret);
}
