/*---------------------------------------------------------*\
| AsusAuraMainboardController.h                             |
|                                                           |
|   Driver for ASUS Aura mainboard                          |
|                                                           |
|   Martin Hartl (inlart)                       25 Apr 2020 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <string>
#include <hidapi.h>
#include "RGBController.h"
#include "AsusAuraUSBController.h"

enum
{
    AURA_MAINBOARD_CONTROL_MODE_EFFECT            = 0x35,     /* Effect control mode                  */
    AURA_MAINBOARD_CONTROL_MODE_EFFECT_COLOR      = 0x36,     /* Effect color control mode            */
    AURA_MAINBOARD_CONTROL_MODE_ARGB_ENABLE       = 0x38,     /* Gen2 header enable                   */
    AURA_MAINBOARD_CONTROL_MODE_CHANNEL_LENGTH    = 0x3B,     /* Direct channel LED count             */
    AURA_MAINBOARD_CONTROL_MODE_COMMIT            = 0x3F,     /* Commit mode                          */
};

enum
{
    AURA_CONFIG_HEADER_PROTOCOL                   = 0x04,     /* Config table protocol of header 1    */
    AURA_CONFIG_HEADER_STRIDE                     = 6,        /* Config table bytes per header        */
    AURA_CONFIG_HEADER_ENTRIES                    = 4,        /* Header entries in the config table   */
    AURA_HEADER_PROTOCOL_GEN2                     = 0x02,     /* Config table Gen2 header protocol    */
    AURA_GEN2_EFFECT_CHANNEL                      = 0x10,     /* Effect channel of Gen2 header 1      */
    AURA_GEN2_SUBCHANNEL                          = 0x01,     /* Direct subchannel of Gen2 headers    */
};

class AuraMainboardController : public AuraUSBController
{
public:
    AuraMainboardController(hid_device* dev_handle, const char* path, std::string dev_name, bool has_polymo = false);
    ~AuraMainboardController();

    void SetChannelLEDs
        (
        unsigned char   channel,
        RGBColor *      colors,
        unsigned int    num_colors
        );

    void SetMode
        (
        unsigned char   channel,
        unsigned char   mode,
        unsigned char   red,
        unsigned char   grn,
        unsigned char   blu
        );

    void SetMode
        (
        unsigned char   channel,
        unsigned char   mode,
        unsigned char   red,
        unsigned char   grn,
        unsigned char   blu,
        bool            shutdown_effect
        );

    void SendCommit();

    bool IsPolymoChannel(unsigned char channel);

    bool IsGen2Channel(unsigned char channel);

private:
    unsigned int mode;
    bool         polymo_length_sent;
    bool         polymo_owns_effect_channel;

    unsigned short GetMask(int start, int size);

    void SendEffect
        (
        unsigned char   channel,
        unsigned char   mode,
        bool            shutdown_effect
        );

    void SendColor
        (
        unsigned char   channel,
        unsigned char   start_led,
        unsigned char   led_count,
        unsigned char*  led_data,
        bool            shutdown_effect
        );

    void SendChannelLength
        (
        unsigned char   channel,
        unsigned short  led_count
        );

    void SendArgbEnable();

    void SetGen1();
};
