/*---------------------------------------------------------*\
| AsusAuraMainboardController.cpp                           |
|                                                           |
|   Driver for ASUS Aura mainboard                          |
|                                                           |
|   Martin Hartl (inlart)                       25 Apr 2020 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cstring>
#include "AsusAuraMainboardController.h"

AuraMainboardController::AuraMainboardController(hid_device* dev_handle, const char* path, std::string dev_name, bool has_polymo) : AuraUSBController(dev_handle, path, dev_name), mode(AURA_MODE_DIRECT), polymo_length_sent(false), polymo_owns_effect_channel(false)
{
    unsigned char num_total_mainboard_leds  = config_table[0x1B];
    unsigned char num_rgb_headers           = config_table[0x1D];
    unsigned char num_addressable_headers   = config_table[0x02];
    unsigned char effect_channel            = 0;
    bool          has_gen2_header           = false;

    if(num_total_mainboard_leds < num_rgb_headers)
    {
        num_rgb_headers = 0;
    }

    /*-----------------------------------------------------*\
    | Add mainboard device                                  |
    \*-----------------------------------------------------*/
    if(num_total_mainboard_leds > 0)
    {
        /*-----------------------------------------------------*\
        | AULA3-AR32 ARGB effect channels start at 0, other     |
        | firmwares start at 1.                                 |
        \*-----------------------------------------------------*/
        bool argb_effect_channels_from_zero    = (strncmp(version, "AULA3-AR32", 10) == 0);

        unsigned char mainboard_effect_channel = argb_effect_channels_from_zero ? num_addressable_headers : effect_channel;

        device_info.push_back({mainboard_effect_channel, 0x04, num_total_mainboard_leds, num_rgb_headers, AuraDeviceType::FIXED});

        if(!argb_effect_channels_from_zero)
        {
            effect_channel++;
        }
    }

    /*-----------------------------------------------------*\
    | Add addressable devices                               |
    \*-----------------------------------------------------*/
    for(int i = 0; i < num_addressable_headers; i++)
    {
        /*-----------------------------------------------------*\
        | A header the config table marks Gen2 takes its own    |
        | Gen2 effect channel and the Gen2 subchannel in its    |
        | direct packets                                        |
        \*-----------------------------------------------------*/
        if(i < AURA_CONFIG_HEADER_ENTRIES
        && config_table[AURA_CONFIG_HEADER_PROTOCOL + (i * AURA_CONFIG_HEADER_STRIDE)] == AURA_HEADER_PROTOCOL_GEN2)
        {
            device_info.push_back({(unsigned char)(AURA_GEN2_EFFECT_CHANNEL + i), (unsigned char)i, 0x01, 0, AuraDeviceType::ADDRESSABLE, AURA_GEN2_SUBCHANNEL});
            has_gen2_header = true;
        }
        else
        {
            device_info.push_back({effect_channel, (unsigned char)i, 0x01, 0, AuraDeviceType::ADDRESSABLE});
        }
        effect_channel++;
    }

    /*-----------------------------------------------------*\
    | Add the Polymo display lighting. The board switches   |
    | it to direct mode on the first effect channel, which  |
    | another zone owns, so SetMode sends nothing for it.   |
    | Skipped when an addressable header owns its direct    |
    | channel.                                              |
    \*-----------------------------------------------------*/
    unsigned char num_polymo_leds           = config_table[AURA_CONFIG_POLYMO_LEDS];

    if(has_polymo
    && num_addressable_headers <= AURA_POLYMO_DIRECT_CHANNEL
    && num_polymo_leds > 0
    && num_polymo_leds <= AURA_POLYMO_MAX_LEDS)
    {
        device_info.push_back({0x00, AURA_POLYMO_DIRECT_CHANNEL, num_polymo_leds, 0, AuraDeviceType::FIXED});

        /*-------------------------------------------------*\
        | A Gen2 first header leaves the first effect       |
        | channel to the Polymo zone                        |
        \*-------------------------------------------------*/
        polymo_owns_effect_channel = true;

        for(std::size_t i = 0; i + 1 < device_info.size(); i++)
        {
            if(device_info[i].effect_channel == 0x00)
            {
                polymo_owns_effect_channel = false;
            }
        }
    }

    SetGen1();

    if(has_gen2_header)
    {
        LOG_INFO("[%s] ASUS Aura USB firmware %.16s drives Gen2 headers", name.c_str(), version);

        SendArgbEnable();
    }
}

bool AuraMainboardController::IsGen2Channel(unsigned char channel)
{
    return(device_info[channel].device_type == AuraDeviceType::ADDRESSABLE
        && device_info[channel].subchannel != 0);
}

AuraMainboardController::~AuraMainboardController()
{
}

void AuraMainboardController::SetGen1()
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up custom command packet                          |
    \*-----------------------------------------------------*/
    usb_buf[0x00] = 0xEC;
    usb_buf[0x01] = 0x52;
    usb_buf[0x02] = 0x53;
    usb_buf[0x03] = 0x00;
    usb_buf[0x04] = 0x01;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
}

bool AuraMainboardController::IsPolymoChannel(unsigned char channel)
{
    return(device_info[channel].device_type == AuraDeviceType::FIXED
        && device_info[channel].direct_channel == AURA_POLYMO_DIRECT_CHANNEL);
}

void AuraMainboardController::SetChannelLEDs(unsigned char channel, RGBColor * colors, unsigned int num_colors)
{
    if(IsPolymoChannel(channel) && !polymo_length_sent)
    {
        SendChannelLength(AURA_POLYMO_DIRECT_CHANNEL, device_info[channel].num_leds);
        polymo_length_sent = true;
    }

    SendDirect
    (
        device_info[channel].direct_channel,
        num_colors,
        colors,
        device_info[channel].subchannel
    );

}

void AuraMainboardController::SetMode
    (
    unsigned char   channel,
    unsigned char   mode,
    unsigned char   red,
    unsigned char   grn,
    unsigned char   blu
    )
{
    SetMode(channel, mode, red, grn, blu, false);
}

void AuraMainboardController::SetMode
    (
    unsigned char   channel,
    unsigned char   mode,
    unsigned char   red,
    unsigned char   grn,
    unsigned char   blu,
    bool            shutdown_effect
    )
{
    /*-----------------------------------------------------*\
    | A mode update resends the Polymo channel length       |
    | before the next direct write                          |
    \*-----------------------------------------------------*/
    if(IsPolymoChannel(channel))
    {
        polymo_length_sent = false;

        if(polymo_owns_effect_channel)
        {
            SendEffect(device_info[channel].effect_channel, mode, shutdown_effect);
        }
        return;
    }

    this->mode = mode;
    RGBColor color = ToRGBColor(red, grn, blu);

    /*-----------------------------------------------------*\
    | Every mode update of a Gen2 header resends the Gen2   |
    | enable, which the board loses when it resets          |
    \*-----------------------------------------------------*/
    if(IsGen2Channel(channel))
    {
        SendArgbEnable();
    }

    SendEffect(device_info[channel].effect_channel, mode, shutdown_effect);
    if(mode == AURA_MODE_DIRECT)
    {
        return;
    }

    unsigned char   led_data[60];
    unsigned char   start_led = 0;

    for(std::size_t i = 0; i < channel; ++i)
    {
        start_led += device_info[i].num_leds;
    }

    for(std::size_t led_idx = 0; led_idx < device_info[channel].num_leds; led_idx++)
    {
        led_data[(led_idx * 3) + 0] = RGBGetRValue(color);
        led_data[(led_idx * 3) + 1] = RGBGetGValue(color);
        led_data[(led_idx * 3) + 2] = RGBGetBValue(color);
    }

    SendColor
    (
        channel,
        start_led,
        device_info[channel].num_leds,
        led_data,
        shutdown_effect
    );
}

void AuraMainboardController::SendChannelLength
    (
    unsigned char   channel,
    unsigned short  led_count
    )
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up message packet                                 |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_MAINBOARD_CONTROL_MODE_CHANNEL_LENGTH;
    usb_buf[0x02]   = channel;
    usb_buf[0x03]   = led_count >> 8;
    usb_buf[0x04]   = led_count & 0xFF;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
}

void AuraMainboardController::SendArgbEnable()
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up message packet, sent enabled then committed    |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_MAINBOARD_CONTROL_MODE_ARGB_ENABLE;
    usb_buf[0x02]   = 0x01;
    usb_buf[0x03]   = 0x01;

    /*-----------------------------------------------------*\
    | Send packets                                          |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);

    usb_buf[0x02]   = 0x00;

    hid_write(dev, usb_buf, 65);
}

unsigned short AuraMainboardController::GetMask(int start, int size)
{
    return(((1 << size) - 1) << start);
}

void AuraMainboardController::SendEffect
    (
    unsigned char   channel,
    unsigned char   mode,
    bool            shutdown_effect
    )
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up message packet                                 |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_MAINBOARD_CONTROL_MODE_EFFECT;
    usb_buf[0x02]   = channel;
    usb_buf[0x03]   = 0x00;
    usb_buf[0x04]   = shutdown_effect ? 0x01 : 0x00;
    usb_buf[0x05]   = mode;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
}

void AuraMainboardController::SendColor
    (
    unsigned char   /*channel*/,
    unsigned char   start_led,
    unsigned char   led_count,
    unsigned char*  led_data,
    bool            shutdown_effect
    )
{
    unsigned short  mask = GetMask(start_led, led_count);
    unsigned char   usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up message packet                                 |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_MAINBOARD_CONTROL_MODE_EFFECT_COLOR;
    usb_buf[0x02]   = mask >> 8;
    usb_buf[0x03]   = mask & 0xff;
    usb_buf[0x04]   = shutdown_effect ? 0x01 : 0x00;

    /*-----------------------------------------------------*\
    | Copy in color data bytes                              |
    \*-----------------------------------------------------*/
    memcpy(&usb_buf[0x05 + 3 * start_led], led_data, led_count * 3);

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
}

void AuraMainboardController::SendCommit()
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up message packet                                 |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_MAINBOARD_CONTROL_MODE_COMMIT;
    usb_buf[0x02]   = 0x55;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
}
