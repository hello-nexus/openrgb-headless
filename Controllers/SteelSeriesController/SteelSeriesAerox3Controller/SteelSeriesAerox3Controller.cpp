/*---------------------------------------------------------*\
| SteelSeriesAerox3Controller.cpp                           |
|                                                           |
|   Driver for SteelSeries Aerox 3                          |
|                                                           |
|   Chris M (Dr_No)                             09 Jun 2022 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "SteelSeriesAerox3Controller.h"
#include "LogManager.h"

SteelSeriesAerox3Controller::SteelSeriesAerox3Controller(hid_device* dev_handle, steelseries_type proto_type, const char* path, std::string dev_name) : SteelSeriesMouseController(dev_handle, proto_type, path, dev_name)
{
    /*-----------------------------------------------------------------*\
    | The Rival 3 Gen 2 sets sensitivity with 0x34, so the 0x2D init    |
    | does not apply.  0xFF is outside the brightness range, so its     |
    | first color update always sends brightness.                       |
    \*-----------------------------------------------------------------*/
    if(proto == RIVAL_3_GEN2)
    {
        current_brightness = 0xFF;
    }
    else
    {
        SendInit();
    }
}

SteelSeriesAerox3Controller::~SteelSeriesAerox3Controller()
{
    hid_close(dev);
}

void SteelSeriesAerox3Controller::SendInit()
{
    /*-----------------------------------------------------------------*\
    | This sets sensitivity and allows software mode?? max 5 uint8      |
    |   buffer[2]        = Count eg. 0 thru 5                           |
    |   buffer[4] to [8] = dpi / 50 range = 0x04 - 0xC7 eg. 400 = 0x08  |
    \*-----------------------------------------------------------------*/
    uint8_t buffer[STEELSERIES_AEORX3_PACKET_SIZE] = { 0x00, 0x2D };

    hid_send_feature_report(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);
}

std::string SteelSeriesAerox3Controller::GetFirmwareVersion()
{
    int     result      = 0;
    int     reads       = 0;
    const uint8_t CMD   = 0x90;
    const uint8_t sz    = 16;
    char version[sz + 1];

    uint8_t buffer[STEELSERIES_AEORX3_PACKET_SIZE] = { 0x00, CMD, 0x00 };

    /*-----------------------------------------------------------------*\
    | The Rival 3 Gen 2 takes this query as an output report            |
    \*-----------------------------------------------------------------*/
    if(proto == RIVAL_3_GEN2)
    {
        hid_write(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);
    }
    else
    {
        hid_send_feature_report(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);
    }

    do
    {
        result = hid_read_timeout(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE, STEELSERIES_AEORX3_TIMEOUT);
        LOG_DEBUG("[%s] Reading version buffer: Bytes Read %d Buffer %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", STEELSERIES_AEORX3_NAME, result,
                  buffer[0], buffer[1], buffer[2], buffer[3], buffer[4], buffer[5], buffer[6], buffer[7], buffer[8], buffer[9], buffer[10]);
        reads++;
    } while(result > 0 && buffer[0] != CMD && (proto != RIVAL_3_GEN2 || reads < STEELSERIES_RIVAL_3_GEN2_MAX_READS));

    if(buffer[0] == CMD)
    {
        /*-----------------------------------------------------------------*\
        | Read the version from the second character                        |
        \*-----------------------------------------------------------------*/
        memcpy(version, &buffer[1], sz);
        version[sz] = 0;
        std::string tmp = std::string(version);
        LOG_DEBUG("[%s] Version: %s as string %s", STEELSERIES_AEORX3_NAME, version, tmp.c_str());

        return tmp;
    }
    else
    {
        LOG_DEBUG("[%s] Unable to get version: giving up!", STEELSERIES_AEORX3_NAME);
        return "";
    }
}

steelseries_mouse SteelSeriesAerox3Controller::GetMouse()
{
    return aerox_3;
}

void SteelSeriesAerox3Controller::SetLightEffectAll(uint8_t /*effect*/)
{
    /*-----------------------------------------------------------------*\
    | Not used by this device                                           |
    \*-----------------------------------------------------------------*/
}

void SteelSeriesAerox3Controller::SetColor
    (
    unsigned char       zone_id,
    unsigned char       red,
    unsigned char       green,
    unsigned char       blue,
    unsigned char       brightness
    )
{
    uint8_t buffer[STEELSERIES_AEORX3_PACKET_SIZE] = { 0x00, 0x21 };

    buffer[0x02]        = 1 << zone_id;
    uint8_t offset      = 3 + zone_id * 3;

    buffer[offset]      = red;
    buffer[offset + 1]  = green;
    buffer[offset + 2]  = blue;

    hid_write(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);

    if(brightness != current_brightness)
    {
        SetBrightness(brightness);
        current_brightness = brightness;
    }
}

void SteelSeriesAerox3Controller::SetAllColors(const std::vector<RGBColor>& colors, unsigned char brightness)
{
    uint8_t buffer[STEELSERIES_AEORX3_PACKET_SIZE] = { 0x00, 0x21, 0x07 };

    for(std::size_t zone_id = 0; zone_id < 3 && zone_id < colors.size(); zone_id++)
    {
        std::size_t offset  = 3 + zone_id * 3;

        buffer[offset]      = RGBGetRValue(colors[zone_id]);
        buffer[offset + 1]  = RGBGetGValue(colors[zone_id]);
        buffer[offset + 2]  = RGBGetBValue(colors[zone_id]);
    }

    hid_write(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);

    /*-----------------------------------------------------------------*\
    | The mouse can lose or miss its brightness without being detected  |
    | again, so repeat it instead of sending it only on change          |
    \*-----------------------------------------------------------------*/
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    if(brightness != current_brightness || (now - brightness_time) >= STEELSERIES_RIVAL_3_GEN2_BRIGHTNESS_INTERVAL)
    {
        SetBrightness(brightness);
        current_brightness  = brightness;
        brightness_time     = now;
    }
}

void SteelSeriesAerox3Controller::SetBrightness(uint8_t brightness)
{
    uint8_t buffer[STEELSERIES_AEORX3_PACKET_SIZE]  = { 0x00, 0x23, brightness };

    hid_write(dev, buffer, STEELSERIES_AEORX3_PACKET_SIZE);
}

void SteelSeriesAerox3Controller::Save()
{
    /*---------------------------------------------------------------------------------*\
    | Save packet was not confirmed as working but packet is verified as correct.       |
    |   https://github.com/flozz/rivalcfg/blob/master/rivalcfg/devices/aerox3.py#L141   |
    \*---------------------------------------------------------------------------------*/
    uint8_t buffer2[STEELSERIES_AEORX3_PACKET_SIZE]  = { 0x00, 0x11, 0x00 };

    hid_write(dev, buffer2, STEELSERIES_AEORX3_PACKET_SIZE);
}
