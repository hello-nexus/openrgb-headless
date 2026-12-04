/*---------------------------------------------------------*\
| QMKKeychronController.cpp                                 |
|                                                           |
|   Driver for Keychron QMK-based keyboards                 |
|                                                           |
|   Amadej Kastelic                             21 Jun 2026 |
|   Adam Honse <calcprogrammer1@gmail.com>      22 Jun 2026 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include <stdarg.h>
#include <stdio.h>
#include <thread>
#include <string.h>
#include "hsv.h"
#include "QMKKeychronController.h"
#include "QMKKeychronController_Devices.h"
#include "QMKViaCommands.h"
#include "StringUtils.h"
#include "LogManager.h"

#define KEYCHRON_PROBE_RENDER_SETTLE_MS             100

using namespace std::chrono_literals;


QMKKeychronController::QMKKeychronController(hid_device* dev_handle, const char *path, unsigned short dev_pid)
{
    /*-----------------------------------------------------*\
    | Initialize controller fields                          |
    \*-----------------------------------------------------*/
    dev                         = dev_handle;
    location                    = path;
    kc_dongle_firmware_version  = "";
    kc_firmware_version         = "";
    kc_protocol_version         = 0;
    kc_rgb_protocol_version     = 0;
    number_leds                 = 0;
    supported_features          = 0;
    via_protocol_version        = 0;
    wireless_device_pid         = 0;
    wireless_device_vid         = 0;
    direct_mode                 = false;
    last_frame_brightness       = -1;
    last_warning_ms             = 0;
    per_key_effect              = 0;
    suppressed_warnings         = 0;
    via_reply_timeout           = KEYCHRON_QHE_HID_READ_TIMEOUT;

    /*-----------------------------------------------------*\
    | Read product string                                   |
    \*-----------------------------------------------------*/
    wchar_t product_string[256];

    int ret = hid_get_product_string(dev, product_string, 256);

    if(ret != 0)
    {
        name = "";
    }
    else
    {
        name = StringUtils::wstring_to_string(product_string);
    }

    /*-----------------------------------------------------*\
    | Read vendor string                                    |
    \*-----------------------------------------------------*/
    wchar_t vendor_string[256];

    ret = hid_get_manufacturer_string(dev, vendor_string, 256);

    if(ret != 0)
    {
        vendor = "";
    }
    else
    {
        vendor = StringUtils::wstring_to_string(vendor_string);
    }

    /*-----------------------------------------------------*\
    | Read serial string                                    |
    \*-----------------------------------------------------*/
    wchar_t serial_string[256];

    ret = hid_get_serial_number_string(dev, serial_string, 256);

    if(ret != 0)
    {
        serial = "";
    }
    else
    {
        serial = StringUtils::wstring_to_string(serial_string);
    }

    /*-----------------------------------------------------*\
    | If the device is a Keychron wireless dongle that      |
    | supports wireless RGB control, probe the attached     |
    | keyboard's information                                |
    \*-----------------------------------------------------*/
    CmdGetWirelessDeviceInfo(&wireless_device_vid, &wireless_device_pid);

    if(wireless_device_vid != 0 && wireless_device_pid != 0)
    {
        /*-------------------------------------------------*\
        | Wireless keyboard detected, update dev_pid to use |
        | the keyboard's PID instead of the dongle's PID    |
        \*-------------------------------------------------*/
        dev_pid = wireless_device_pid;
    }

    /*-----------------------------------------------------*\
    | Get VIA protocol version                              |
    \*-----------------------------------------------------*/
    CmdGetViaProtocolVersion(&via_protocol_version);

    /*-----------------------------------------------------*\
    | Get Keychron protocol version                         |
    \*-----------------------------------------------------*/
    CmdGetKeychronProtocolVersion(&kc_protocol_version);

    /*-----------------------------------------------------*\
    | Get Keychron firmware version                         |
    \*-----------------------------------------------------*/
    std::string initial_firmware = CmdGetKeychronFirmwareVersion();

    if(wireless_device_vid != 0 && wireless_device_pid != 0)
    {
        /*-------------------------------------------------*\
        | For wireless connections:                         |
        | - The initial firmware is the dongle's version    |
        | - Query the keyboard's firmware via wireless      |
        \*-------------------------------------------------*/
        kc_dongle_firmware_version = initial_firmware;
        kc_firmware_version = CmdGetWirelessKeyboardFirmwareVersion();
    }
    else
    {
        /*-------------------------------------------------*\
        | For wired connections:                            |
        | - Use the firmware version directly               |
        | - No dongle firmware to display                   |
        \*-------------------------------------------------*/
        kc_firmware_version = initial_firmware;
    }

    /*-----------------------------------------------------*\
    | Get supported Keychron features                       |
    \*-----------------------------------------------------*/
    CmdGetSupportFeature(&supported_features);

    /*-----------------------------------------------------*\
    | Get Keychron RGB protocol version, ahead of the       |
    | GetSupported() gate below since it needs the result   |
    \*-----------------------------------------------------*/
    CmdGetKeychronRGBProtocolVersion(&kc_rgb_protocol_version);

    if(!GetSupported())
    {
        via_reply_timeout = KEYCHRON_QHE_HID_REPLY_TIMEOUT;

        return;
    }

    /*-----------------------------------------------------*\
    | Get count of LEDs                                     |
    \*-----------------------------------------------------*/
    CmdGetNumberLEDs(&number_leds);

    led_info.resize(number_leds);
    keycodes.resize(number_leds);

    for(std::size_t led_idx = 0; led_idx < led_info.size(); led_idx++)
    {
        led_info[led_idx].valid = false;
    }

    /*-----------------------------------------------------*\
    | Get info and keycode for all LEDs                     |
    \*-----------------------------------------------------*/
    for(unsigned char row = 0; row < 32; row++)
    {
        std::vector<unsigned char> row_leds = CmdGetLEDIndexByRow(row);

        for(unsigned char col = 0; col < row_leds.size(); col++)
        {
            if(row_leds[col] != 0xFF && row_leds[col] < led_info.size() && led_info[row_leds[col]].valid == false)
            {
                led_info[row_leds[col]].valid   = true;
                led_info[row_leds[col]].col     = col;
                led_info[row_leds[col]].row     = row;
            }
        }
    }

    for(unsigned short led_index = 0; led_index < number_leds; led_index++)
    {
        if(led_info[led_index].valid)
        {
            keycodes[led_index] = CmdGetKeycode(0, led_info[led_index].row, led_info[led_index].col);
        }
        else
        {
            keycodes[led_index] = 0;
        }
    }

    /*-----------------------------------------------------*\
    | Detection is done, so wait for replies only as long   |
    | as a busy keyboard needs                              |
    \*-----------------------------------------------------*/
    via_reply_timeout = KEYCHRON_QHE_HID_REPLY_TIMEOUT;

    /*-----------------------------------------------------*\
    | Apply matrix corrections                              |
    \*-----------------------------------------------------*/
    const std::vector<qmk_rgb_matrix_led_info> raw_led_info = led_info;

    for(unsigned int patch_idx = 0; patch_idx < KEYCHRON_PATCH_COUNT; patch_idx++)
    {
        if(dev_pid == keychron_patches[patch_idx]->pid)
        {
            for(unsigned int patch_entry_idx = 0;
                patch_entry_idx < keychron_patches[patch_idx]->num_entries;
                patch_entry_idx++)
            {
                const keychron_patch_entry& patch_entry =
                    keychron_patches[patch_idx]->patch[patch_entry_idx];

                for(unsigned int led_idx = 0; led_idx < raw_led_info.size(); led_idx++)
                {
                    if(raw_led_info[led_idx].valid &&
                    raw_led_info[led_idx].row == patch_entry.source_row &&
                    raw_led_info[led_idx].col == patch_entry.source_col)
                    {
                        led_info[led_idx].row = patch_entry.row;
                        led_info[led_idx].col = patch_entry.col;
                        break;
                    }
                }
            }

            break;
        }
    }
}

QMKKeychronController::~QMKKeychronController()
{
    hid_close(dev);
}

std::string QMKKeychronController::GetLocation()
{
    return("HID: " + location);
}

std::string QMKKeychronController::GetName()
{
    return(name);
}

std::string QMKKeychronController::GetSerial()
{
    return(serial);
}

std::string QMKKeychronController::GetVendor()
{
    return(vendor);
}

std::string QMKKeychronController::GetVersion()
{
    /*-----------------------------------------------------*\
    | Format multi-line version text                        |
    \*-----------------------------------------------------*/
    std::string result = "VIA: "          + std::to_string(via_protocol_version) + "\r\n" +
                         "Keychron: "     + std::to_string(kc_protocol_version) + "\r\n" +
                         "Keychron RGB: " + std::to_string(kc_rgb_protocol_version) + "\r\n";

    if(!kc_dongle_firmware_version.empty())
    {
        /*-------------------------------------------------*\
        | Wireless - show both dongle and keyboard          |
        \*-------------------------------------------------*/
        result += "Dongle FW: "   + kc_dongle_firmware_version + "\r\n" +
                  "Keyboard FW: " + kc_firmware_version;
    }
    else
    {
        /*-------------------------------------------------*\
        | Wired - show keyboard only                        |
        \*-------------------------------------------------*/
        result += "Keychron FW: " + kc_firmware_version;
    }

    return(result);
}

bool QMKKeychronController::GetSupported()
{
    /*-----------------------------------------------------*\
    | Some boards don't set the feature bit even though the |
    | RGB sub-protocol responds, so fall back to that       |
    \*-----------------------------------------------------*/
    return((supported_features & KC_FEATURE_KEYCHRON_RGB) || (kc_rgb_protocol_version != 0));
}

unsigned short QMKKeychronController::GetKeycode(unsigned short led_index)
{
    return(keycodes[led_index]);
}

unsigned short QMKKeychronController::GetLEDCount()
{
    return(number_leds);
}

qmk_rgb_matrix_led_info QMKKeychronController::GetLEDInfo(unsigned short led_index)
{
    return(led_info[led_index]);
}

void QMKKeychronController::SaveMode()
{
    CmdSaveMode();
}

void QMKKeychronController::SendLEDs(unsigned short number_leds, RGBColor* color_data)
{
    unsigned short      led_start_index     = 0;
    unsigned short      number_packet_leds  = 9;
    unsigned char       frame_brightness    = 0;

    /*-----------------------------------------------------*\
    | The per-key effect ignores each key's value and shows |
    | every key at the matrix brightness, so follow the     |
    | brightest LED in the frame, unsaved. Hardware modes   |
    | keep their own brightness.                            |
    \*-----------------------------------------------------*/
    for(unsigned short led_idx = 0; direct_mode && (led_idx < number_leds); led_idx++)
    {
        unsigned char led_max = RGBGetRValue(color_data[led_idx]);

        if(RGBGetGValue(color_data[led_idx]) > led_max)
        {
            led_max = RGBGetGValue(color_data[led_idx]);
        }

        if(RGBGetBValue(color_data[led_idx]) > led_max)
        {
            led_max = RGBGetBValue(color_data[led_idx]);
        }

        if(led_max > frame_brightness)
        {
            frame_brightness = led_max;
        }
    }

    if(direct_mode && (last_frame_brightness != frame_brightness))
    {
        if(CmdSetBrightness(frame_brightness))
        {
            last_frame_brightness = frame_brightness;
        }
    }

    if(direct_mode && (frame_brightness == 0))
    {
        return;
    }

    while(led_start_index < number_leds)
    {
        if((number_leds - led_start_index) < 9)
        {
            number_packet_leds = (number_leds - led_start_index);
        }

        CmdSendLEDs((unsigned char)led_start_index, (unsigned char)number_packet_leds, &color_data[led_start_index]);

        led_start_index += number_packet_leds;
    }
}

void QMKKeychronController::SetMode(unsigned short mode, unsigned char speed, unsigned char hue, unsigned char sat, unsigned char val)
{
    /*-----------------------------------------------------*\
    | The next frame must resend its brightness             |
    \*-----------------------------------------------------*/
    last_frame_brightness = -1;
    direct_mode           = (mode == 0xFFFF);

    if(mode == 0xFFFF)
    {
        /*-------------------------------------------------*\
        | The per-key effect ignores each key's value and   |
        | uses the matrix brightness, which the firmware    |
        | reloads from EEPROM when the effect changes, so   |
        | save brightness before switching effects. The     |
        | effect itself is left unsaved.                    |
        |                                                   |
        | The save writes only when exactly one value was   |
        | set since the last save and always discards the   |
        | set values, so the first save drops stale ones.   |
        | Saving only after a brightness write that landed  |
        | keeps the effect out of EEPROM.                   |
        \*-------------------------------------------------*/
        if(CmdSetBrightness(KEYCHRON_QHE_MAX_BRIGHTNESS))
        {
            CmdSaveRGBMatrix();
        }

        if(CmdSetBrightness(KEYCHRON_QHE_MAX_BRIGHTNESS))
        {
            CmdSaveRGBMatrix();
        }

        CmdSetRGBMatrixMode(GetPerKeyEffect());
        CmdSetPerKeyRGBType(KEYCHRON_PER_KEY_RGB_SOLID);
    }
    else
    {
        CmdSetRGBMatrixMode((unsigned char)mode);
        CmdSetColorHS(hue, sat);
        CmdSetBrightness(val);
        CmdSetSpeed(speed);
    }
}

unsigned char QMKKeychronController::GetPerKeyEffect()
{
    /*-----------------------------------------------------*\
    | The effect id depends on how many animations the      |
    | firmware enables. The custom effects come last, Per   |
    | Key RGB then Mix RGB, and the firmware clamps an      |
    | out of range mode to the last effect, so asking for   |
    | the highest id reveals Mix RGB and Per Key RGB is the |
    | one before it. The switch is not saved.               |
    \*-----------------------------------------------------*/
    if(per_key_effect == 0)
    {
        /*-------------------------------------------------*\
        | A firmware that ignores the probe leaves the      |
        | current effect in place, so a readback equal to   |
        | the prior mode, or a prior read that failed, is   |
        | probed again from a known mode.                   |
        \*-------------------------------------------------*/
        int prior_effect = CmdGetRGBMatrixMode();

        /*-------------------------------------------------*\
        | Mix RGB copies its LED region table into the      |
        | firmware on its first render, and only the next   |
        | effect change clears it again, which Per Key RGB  |
        | needs to draw every key. The firmware notes the   |
        | effect change only after a complete render, and   |
        | a mode write aborts a render in progress, so let  |
        | each probe step finish rendering before the next. |
        | Entering Per Key RGB while it was already active  |
        | otherwise leaves the stale regions in place.      |
        \*-------------------------------------------------*/
        CmdSetRGBMatrixMode(0xFF);
        std::this_thread::sleep_for(KEYCHRON_PROBE_RENDER_SETTLE_MS * 1ms);

        int last_effect = CmdGetRGBMatrixMode();

        if((prior_effect < 0) || (last_effect == prior_effect))
        {
            CmdSetRGBMatrixMode(1);
            std::this_thread::sleep_for(KEYCHRON_PROBE_RENDER_SETTLE_MS * 1ms);
            CmdSetRGBMatrixMode(0xFF);
            std::this_thread::sleep_for(KEYCHRON_PROBE_RENDER_SETTLE_MS * 1ms);

            last_effect = CmdGetRGBMatrixMode();

            if(last_effect == 1)
            {
                return(KEYCHRON_QHE_PER_KEY_RGB_EFFECT);
            }
        }

        if((last_effect > 2) && (last_effect < 0xFF))
        {
            per_key_effect = last_effect - 1;
        }
        else
        {
            /*---------------------------------------------*\
            | Leave a rendered effect behind so the switch  |
            | to the fallback id is an effect change        |
            \*---------------------------------------------*/
            CmdSetRGBMatrixMode(1);
            std::this_thread::sleep_for(KEYCHRON_PROBE_RENDER_SETTLE_MS * 1ms);

            return(KEYCHRON_QHE_PER_KEY_RGB_EFFECT);
        }
    }

    return((unsigned char)per_key_effect);
}

void QMKKeychronController::LogReplyWarning(const char* format, ...)
{
    /*-----------------------------------------------------*\
    | Log the first occurrence, then at most once per       |
    | warning interval with the number of warnings held back|
    \*-----------------------------------------------------*/
    long long now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();

    if((last_warning_ms != 0) && ((now_ms - last_warning_ms) < KEYCHRON_QHE_WARNING_INTERVAL_MS))
    {
        suppressed_warnings++;
        return;
    }

    char    message[160];
    va_list args;

    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    if(suppressed_warnings > 0)
    {
        LOG_WARNING("[QMK Keychron] %s (%u more since the last report)", message, suppressed_warnings);
    }
    else
    {
        LOG_WARNING("[QMK Keychron] %s", message);
    }

    last_warning_ms     = now_ms;
    suppressed_warnings = 0;
}

unsigned short QMKKeychronController::CmdGetKeycode
    (
    unsigned char       layer,
    unsigned char       row,
    unsigned char       col
    )
{
    unsigned char       args[3];
    unsigned char       response[5] = { 0 };

    args[0] = layer;
    args[1] = row;
    args[2] = col;

    if(ViaSendCommand(QMK_VIA_CMD_VIA_DYNAMIC_KEYMAP_GET_KEYCODE, args, sizeof(args), response, sizeof(response)) <= 0)
    {
        return(0);
    }

    return((response[3] << 8) | response[4]);
}


std::string QMKKeychronController::CmdGetKeychronFirmwareVersion()
{
    char                response[30] = { 0 };

    if(ViaSendCommand(KC_GET_FIRMWARE_VERSION, NULL, 0, (unsigned char*)response, sizeof(response)) <= 0)
    {
        return("");
    }

    /*-----------------------------------------------------*\
    | Ensure response null termination                      |
    \*-----------------------------------------------------*/
    response[29] = 0;

    return(std::string(response));
}

void QMKKeychronController::CmdGetKeychronProtocolVersion
    (
    unsigned char*      kc_protocol_version
    )
{
    *kc_protocol_version = 0;

    ViaSendCommand(KC_GET_PROTOCOL_VERSION, NULL, 0, (unsigned char*)kc_protocol_version, sizeof(unsigned char));
}

void QMKKeychronController::CmdGetKeychronRGBProtocolVersion(unsigned short* kc_rgb_protocol_version)
{
    *kc_rgb_protocol_version = 0;

    if(ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_PROTOCOL_VER, NULL, 0, (unsigned char*)kc_rgb_protocol_version, sizeof(unsigned short)) <= 0)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The RGB protocol version byte order is reversed       |
    \*-----------------------------------------------------*/
    *kc_rgb_protocol_version = ((*kc_rgb_protocol_version & 0x00FF) << 8) | ((*kc_rgb_protocol_version & 0xFF00) >> 8);
}

std::vector<unsigned char> QMKKeychronController::CmdGetLEDIndexByRow(unsigned char row)
{
    unsigned char args[4];
    unsigned char response[KEYCHRON_QHE_PACKET_SIZE - 2];

    args[0] = row;
    args[1] = 0xFF;
    args[2] = 0xFF;
    args[3] = 0xFF;

    int bytes_read = ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_LED_IDX, args, sizeof(args), response, sizeof(response));

    std::vector<unsigned char> result;

    if(bytes_read > 0)
    {
        for(int i = 1; i < bytes_read; i++)
        {
            result.push_back(response[i] == 0xFF ? -1 : response[i]);
        }
    }

    return result;
}

void QMKKeychronController::CmdGetNumberLEDs
    (
    unsigned short*     number_leds
    )
{
    *number_leds = 0;

    if(ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_LED_COUNT, NULL, 0, (unsigned char*)number_leds, sizeof(unsigned short)) <= 0)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The LED count byte order is reversed                  |
    \*-----------------------------------------------------*/
    *number_leds = ((*number_leds & 0x00FF) << 8) | ((*number_leds & 0xFF00) >> 8);
}

void QMKKeychronController::CmdGetSupportFeature(unsigned short* supported_features)
{
    unsigned char response[3] = { 0 };

    *supported_features = 0;

    if(ViaSendCommand(KC_GET_SUPPORT_FEATURE, NULL, 0, response, sizeof(response)) <= 0)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The QMK and ZMK variants of this packet differ by one |
    | byte position                                         |
    \*-----------------------------------------------------*/
    if(response[0] == 0)
    {
        *supported_features = (response[2] << 8) | response[1];
    }
    else
    {
        *supported_features = (response[1] << 8) | response[0];
    }
}

void QMKKeychronController::CmdGetViaProtocolVersion
    (
    unsigned short*     via_protocol_version
    )
{
    *via_protocol_version = 0;

    if(ViaSendCommand(QMK_VIA_CMD_GET_PROTOCOL_VERSION, NULL, 0, (unsigned char*)via_protocol_version, sizeof(unsigned short)) <= 0)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The protocol version byte order is reversed           |
    \*-----------------------------------------------------*/
    *via_protocol_version = ((*via_protocol_version & 0x00FF) << 8) | ((*via_protocol_version & 0xFF00) >> 8);
}

void QMKKeychronController::CmdGetWirelessDeviceInfo
    (
    unsigned short*     wireless_vid,
    unsigned short*     wireless_pid
    )
{
    /*-----------------------------------------------------*\
    | Query wireless keyboard information via dongle        |
    | This allows the controller to identify the actual     |
    | keyboard's USB VID/PID instead of the dongle's        |
    \*-----------------------------------------------------*/
    unsigned char response[10] = { 0 };

    *wireless_vid = 0;
    *wireless_pid = 0;

    if(ViaSendCommand(KC_WIRELESS_DEVICE_INFO, NULL, 0, response, sizeof(response)) <= 0)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | Response format:                                      |
    | Byte 0: Status (0x01 = connected/valid)               |
    | Bytes 1-2: VID (little-endian)                        |
    | Bytes 3-4: PID (little-endian)                        |
    | Bytes 5+: Additional info                             |
    \*-----------------------------------------------------*/
    if(response[0] != 0x01)
    {
        /*-------------------------------------------------*\
        | No wireless keyboard connected                    |
        \*-------------------------------------------------*/
        return;
    }

    *wireless_vid = response[1] | (response[2] << 8);
    *wireless_pid = response[3] | (response[4] << 8);
}

std::string QMKKeychronController::CmdGetWirelessKeyboardFirmwareVersion()
{
    /*-----------------------------------------------------*\
    | Query wireless keyboard firmware version via dongle   |
    | Similar to CmdGetKeychronFirmwareVersion but for      |
    | the connected wireless keyboard instead of the dongle |
    \*-----------------------------------------------------*/
    char response[30] = { 0 };

    if(ViaSendCommand(KC_WIRELESS_FIRMWARE_VERSION, NULL, 0, (unsigned char*)response, sizeof(response)) <= 0)
    {
        return("");
    }

    /*-----------------------------------------------------*\
    | Ensure response null termination                      |
    \*-----------------------------------------------------*/
    response[29] = 0;

    return(std::string(response));
}

void QMKKeychronController::CmdSaveMode()
{
    ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_SAVE, NULL, 0, NULL, 0);
}

int QMKKeychronController::CmdGetRGBMatrixMode()
{
    unsigned char args[2];
    unsigned char response[3] = { 0 };

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;
    args[1] = QMK_VIA_RGB_MATRIX_EFFECT;

    if(ViaSendCommand(QMK_VIA_CMD_CUSTOM_GET_VALUE, args, sizeof(args), response, sizeof(response)) <= 0)
    {
        return(-1);
    }

    return(response[2]);
}

void QMKKeychronController::CmdSaveRGBMatrix()
{
    unsigned char args[1];

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;

    ViaSendCommand(QMK_VIA_CMD_CUSTOM_SAVE, args, sizeof(args), NULL, 0);
}

void QMKKeychronController::CmdSendLEDs(unsigned char start_index, unsigned char number_leds, RGBColor* color_data)
{
    unsigned char args[KEYCHRON_QHE_PACKET_SIZE - 2];

    memset(args, 0, sizeof(args));

    args[0]         = start_index;
    args[1]         = number_leds;

    if(number_leds > 9)
    {
        number_leds = 9;
    }

    for(unsigned char led_index = 0; led_index < number_leds; led_index++)
    {
        /*-------------------------------------------------*\
        | VialRGB sends direct packets in HSV for some      |
        | inexplicable reason, so do the RGB to HSV         |
        | conversion before sending                         |
        \*-------------------------------------------------*/
        hsv_t hsv_color;
        rgb2hsv(color_data[led_index], &hsv_color);

        args[2 + (led_index * 3)]   = (unsigned char)((float)hsv_color.hue * (256.0f / 360.0f));
        args[3 + (led_index * 3)]   = hsv_color.saturation;
        args[4 + (led_index * 3)]   = hsv_color.value;
    }

    unsigned char status = 0;

    ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_PER_KEY_SET_COLOR, args, sizeof(args), &status, sizeof(status));
}

bool QMKKeychronController::CmdSetBrightness(unsigned char brightness)
{
    unsigned char args[3];

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;
    args[1] = QMK_VIA_RGB_MATRIX_BRIGHTNESS;
    args[2] = brightness;

    return(ViaSendCommand(QMK_VIA_CMD_CUSTOM_SET_VALUE, args, sizeof(args), NULL, 0) >= 0);
}

void QMKKeychronController::CmdSetColorHS(unsigned char h, unsigned char s)
{
    unsigned char args[4];

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;
    args[1] = QMK_VIA_RGB_MATRIX_COLOR;
    args[2] = h;
    args[3] = s;

    ViaSendCommand(QMK_VIA_CMD_CUSTOM_SET_VALUE, args, sizeof(args), NULL, 0);
}

void QMKKeychronController::CmdSetPerKeyRGBType(unsigned char type)
{
    unsigned char args[1];

    args[0] = type;

    ViaSendCommandSub(KC_KEYCHRON_RGB, KEYCHRON_RGB_PER_KEY_SET_TYPE, args, sizeof(args), NULL, 0);
}

void QMKKeychronController::CmdSetRGBMatrixMode(unsigned char mode)
{
    unsigned char args[3];

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;
    args[1] = QMK_VIA_RGB_MATRIX_EFFECT;
    args[2] = mode;

    ViaSendCommand(QMK_VIA_CMD_CUSTOM_SET_VALUE, args, sizeof(args), NULL, 0);
}

void QMKKeychronController::CmdSetSpeed(unsigned char speed)
{
    unsigned char args[3];

    args[0] = QMK_VIA_RGB_MATRIX_CHANNEL;
    args[1] = QMK_VIA_RGB_MATRIX_EFFECT_SPEED;
    args[2] = speed;

    ViaSendCommand(QMK_VIA_CMD_CUSTOM_SET_VALUE, args, sizeof(args), NULL, 0);
}

int QMKKeychronController::ViaSendCommand
    (
    unsigned char       cmd,
    unsigned char*      data_in,
    unsigned char       data_in_size,
    unsigned char*      data_out,
    unsigned char       data_out_size
    )
{
    /*-----------------------------------------------------*\
    | Standard VIA command with no sub-command              |
    |                                                       |
    | Byte 0: Command                                       |
    | Byte 1+: Data                                         |
    \*-----------------------------------------------------*/
    unsigned char usb_buf[KEYCHRON_QHE_PACKET_SIZE + 1];

    memset(usb_buf, 0, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Write command, offsetting by 1 for HID report ID      |
    \*-----------------------------------------------------*/
    usb_buf[1] = cmd;
    memcpy(&usb_buf[2], data_in, data_in_size);

    /*-----------------------------------------------------*\
    | Drop reports queued since the last command, such as   |
    | the layer change notifications the firmware sends on  |
    | its own                                               |
    \*-----------------------------------------------------*/
    unsigned char drain_buf[KEYCHRON_QHE_PACKET_SIZE + 1];

    for(unsigned char drain_count = 0; drain_count < 64; drain_count++)
    {
        if(hid_read_timeout(dev, drain_buf, sizeof(drain_buf) - 1, 0) <= 0)
        {
            break;
        }
    }

    if(hid_write(dev, usb_buf, sizeof(usb_buf)) < 0)
    {
        return(-1);
    }

    /*-----------------------------------------------------*\
    | Read until the reply to this command arrives. The     |
    | custom value commands echo the channel and value ID.  |
    \*-----------------------------------------------------*/
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(via_reply_timeout);

    unsigned char discarded[4] = { 0 };
    bool          have_discard = false;

    while(std::chrono::steady_clock::now() < deadline)
    {
        int remaining = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        int bytes_received = hid_read_timeout(dev, usb_buf, sizeof(usb_buf) - 1, (remaining > 0) ? remaining : 0);

        if(bytes_received < 0)
        {
            return(-1);
        }

        if(bytes_received == 0)
        {
            continue;
        }

        if(usb_buf[0] != cmd
        || ((cmd == QMK_VIA_CMD_CUSTOM_SET_VALUE || cmd == QMK_VIA_CMD_CUSTOM_GET_VALUE) && data_in_size >= 2 && (usb_buf[1] != data_in[0] || usb_buf[2] != data_in[1]))
        || (cmd == QMK_VIA_CMD_CUSTOM_SAVE && data_in_size >= 1 && usb_buf[1] != data_in[0]))
        {
            if(!have_discard)
            {
                memcpy(discarded, usb_buf, sizeof(discarded));
                have_discard = true;
            }

            if(usb_buf[0] == 0xFF)
            {
                LogReplyWarning("Command %02X was reported unhandled", cmd);

                return(-1);
            }

            continue;
        }

        if(have_discard)
        {
            LogReplyWarning("Command %02X got a mismatched reply first: %02X %02X %02X %02X", cmd, discarded[0], discarded[1], discarded[2], discarded[3]);
        }

        memcpy(data_out, &usb_buf[1], data_out_size);

        return(bytes_received - 1);
    }

    if(have_discard)
    {
        LogReplyWarning("Command %02X timed out, first discarded reply: %02X %02X %02X %02X", cmd, discarded[0], discarded[1], discarded[2], discarded[3]);
    }
    else
    {
        LogReplyWarning("Command %02X timed out", cmd);
    }

    return(-1);
}

int QMKKeychronController::ViaSendCommandSub
    (
    unsigned char       cmd,
    unsigned char       subcmd,
    unsigned char*      data_in,
    unsigned char       data_in_size,
    unsigned char*      data_out,
    unsigned char       data_out_size
    )
{
    /*-----------------------------------------------------*\
    | Standard VIA command with sub-command                 |
    |                                                       |
    | Byte 0: Command                                       |
    | Byte 1: Sub-Command                                   |
    | Byte 2+: Data                                         |
    \*-----------------------------------------------------*/
    unsigned char usb_buf[KEYCHRON_QHE_PACKET_SIZE + 1];

    memset(usb_buf, 0, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Write command, offsetting by 1 for HID report ID      |
    \*-----------------------------------------------------*/
    usb_buf[1] = cmd;
    usb_buf[2] = subcmd;
    memcpy(&usb_buf[3], data_in, data_in_size);

    /*-----------------------------------------------------*\
    | Drop reports queued since the last command, such as   |
    | the layer change notifications the firmware sends on  |
    | its own                                               |
    \*-----------------------------------------------------*/
    unsigned char drain_buf[KEYCHRON_QHE_PACKET_SIZE + 1];

    for(unsigned char drain_count = 0; drain_count < 64; drain_count++)
    {
        if(hid_read_timeout(dev, drain_buf, sizeof(drain_buf) - 1, 0) <= 0)
        {
            break;
        }
    }

    if(hid_write(dev, usb_buf, sizeof(usb_buf)) < 0)
    {
        return(-1);
    }

    /*-----------------------------------------------------*\
    | Read until the reply to this command arrives          |
    \*-----------------------------------------------------*/
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(via_reply_timeout);

    unsigned char discarded[4] = { 0 };
    bool          have_discard = false;

    while(std::chrono::steady_clock::now() < deadline)
    {
        int remaining = (int)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        int bytes_received = hid_read_timeout(dev, usb_buf, sizeof(usb_buf) - 1, (remaining > 0) ? remaining : 0);

        if(bytes_received < 0)
        {
            return(-1);
        }

        if(bytes_received == 0)
        {
            continue;
        }

        if(usb_buf[0] != cmd || usb_buf[1] != subcmd)
        {
            if(!have_discard)
            {
                memcpy(discarded, usb_buf, sizeof(discarded));
                have_discard = true;
            }

            if(usb_buf[0] == 0xFF)
            {
                LogReplyWarning("Command %02X %02X was reported unhandled", cmd, subcmd);

                return(-1);
            }

            continue;
        }

        if(have_discard)
        {
            LogReplyWarning("Command %02X %02X got a mismatched reply first: %02X %02X %02X %02X", cmd, subcmd, discarded[0], discarded[1], discarded[2], discarded[3]);
        }

        memcpy(data_out, &usb_buf[2], data_out_size);

        return(bytes_received - 2);
    }

    if(have_discard)
    {
        LogReplyWarning("Command %02X %02X timed out, first discarded reply: %02X %02X %02X %02X", cmd, subcmd, discarded[0], discarded[1], discarded[2], discarded[3]);
    }
    else
    {
        LogReplyWarning("Command %02X %02X timed out", cmd, subcmd);
    }

    return(-1);
}
