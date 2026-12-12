/*---------------------------------------------------------*\
| CorsairPeripheralV2Controller.cpp                         |
|                                                           |
|   Driver for Corsair V2 peripherals                       |
|                                                           |
|   Chris M (Dr_No)                             07 Aug 2022 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <chrono>
#include <thread>

#include "CorsairPeripheralV2Controller.h"
#include "StringUtils.h"

using namespace std::chrono_literals;

CorsairPeripheralV2Controller::CorsairPeripheralV2Controller(hid_device* dev_handle, const char* path, std::string name, uint16_t vid, uint16_t pid)
{
    (void)vid;

    dev                 = dev_handle;
    location            = path;
    device_name         = name;
    device_index        = CORSAIR_V2_DEVICE_NOT_FOUND;

    /*---------------------------------------------------------*\
    | Get PID                                                   |
    |   Use the PID reported by the detector unless the device  |
    |   is a known wireless receiver, in which case the PID     |
    |   reported by the detector is the receiver's PID and the  |
    |   real device PID must be queried from the device itself. |
    \*---------------------------------------------------------*/
    unsigned int device_pid = pid;

    switch(pid)
    {
        case CORSAIR_SLIPSTREAM_WIRELESS_PID1:
        case CORSAIR_SLIPSTREAM_WIRELESS_V2_PID1:
        case CORSAIR_SLIPSTREAM_WIRELESS_PID2:
        case CORSAIR_SLIPSTREAM_M75_PID:
        case CORSAIR_SLIPSTREAM_IRONCLAW_SE_PID:
            write_cmd   = CORSAIR_V2_WRITE_WIRELESS_ID;
            device_pid  = GetAddressRetry(0x12);
            break;

        case CORSAIR_K57_RGB_WIRED_PID:
            write_cmd   = 0x80;
            light_ctrl  = CORSAIR_V2_LIGHT_CTRL1;
            skip_reads  = true;
            break;
    }

    /*---------------------------------------------------------*\
    | If the hid_pid passed in from the detector does not match |
    |   the pid reported by the device then it is likey         |
    |   behind a wireless receiver.                             |
    \*---------------------------------------------------------*/
    LOG_DEBUG("[%s] Setting write CMD to %02X for %s mode for PID %04X", device_name.c_str(),
              write_cmd, (write_cmd == CORSAIR_V2_WRITE_WIRELESS_ID) ? "wireless" : "wired", device_pid);

    /*---------------------------------------------------------*\
    | Get VID                                                   |
    |   NB: this can be achieved with GetAddress(0x11) but we   |
    |   also need the report length of the device being set up. |
    \*---------------------------------------------------------*/
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];
    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);
    buffer[1] = write_cmd;
    buffer[2] = CORSAIR_V2_CMD_GET;
    buffer[3] = 0x11;
    hid_write(dev, buffer, CORSAIR_V2_WRITE_SIZE);
    int report_len      = hid_read_timeout(dev, buffer, CORSAIR_V2_PACKET_SIZE, CORSAIR_V2_TIMEOUT);

    /*---------------------------------------------------------*\
    | NB: If the device is not found in the device list         |
    |   then wireless mode may not work reliably                |
    \*---------------------------------------------------------*/
    bool not_found          = true;

    for(uint16_t i = 0; i < CORSAIR_V2_DEVICE_COUNT; i++)
    {
        LOG_DEBUG("[%s] Checking PID %04X against index %d with %04X - %smatch", device_name.c_str(),
                  device_pid, i, corsair_v2_device_list[i]->pid, corsair_v2_device_list[i]->pid == device_pid ? "" : "no ");
        if(corsair_v2_device_list[i]->pid == device_pid)
        {
            /*---------------------------------------------------------*\
            | Set device ID                                             |
            \*---------------------------------------------------------*/
            not_found       = false;
            device_index    = i;
            break;
        }
    }

    /*---------------------------------------------------------*\
    | Unknown PID                                               |
    |   Leave device_index at CORSAIR_V2_DEVICE_NOT_FOUND so    |
    |   GetDeviceData() returns nullptr and the detector drops  |
    |   the device, rather than building an RGBController on    |
    |   top of an out of range index.                           |
    \*---------------------------------------------------------*/
    if(not_found)
    {
        LOG_ERROR("[%s] device capabilities not found for PID %04X. Please creata a new device request.",
                  device_name.c_str(), device_pid);
        return;
    }

    /*---------------------------------------------------------*\
    | Load this device's lighting control register and packet   |
    | size                                                      |
    \*---------------------------------------------------------*/
    light_ctrl_reg  = corsair_v2_device_list[device_index]->light_ctrl_reg;
    pkt_size        = corsair_v2_device_list[device_index]->pkt_size;

    /*---------------------------------------------------------*\
    | Devices with reports larger than 64 bytes must be written |
    |   in full-size packets: a short write is zero padded to   |
    |   the report length and the device takes that padding as  |
    |   LED data.                                               |
    \*---------------------------------------------------------*/
    if(report_len + 1 > pkt_size)
    {
        pkt_size        = (uint16_t)std::min(report_len + 1, CORSAIR_V2_PACKET_SIZE);
    }
    LOG_DEBUG("[%s] Packet length set to %d", device_name.c_str(), pkt_size);

    /*---------------------------------------------------------*\
    | Check lighting control endpoints                          |
    |   If lighting control endpoint 2 is unavailable           |
    |   then use endpoint 1.                                    |
    |   NB: the K100 answers both endpoints, but its software   |
    |   direct lighting only renders through endpoint 2, so     |
    |   it must stay on CORSAIR_V2_LIGHT_CTRL2.                 |
    \*---------------------------------------------------------*/
    ClearPacketBuffer();

    if(light_ctrl == CORSAIR_V2_LIGHT_CTRL2)
    {
        switch(device_pid)
        {
            case CORSAIR_K100_OPTICAL_V1_PID:
            case CORSAIR_K100_OPTICAL_V2_PID:
            case CORSAIR_K100_MXRED_PID:
            case CORSAIR_K70_PRO_MINI_WIRELESS_B_PID:
            case CORSAIR_K70_PRO_MINI_WIRELESS_W_PID:
            case CORSAIR_K65_MINI_PID:
                LOG_INFO("[%s] Lighting endpoint %02X (pinned for PID %04X)",
                         device_name.c_str(), light_ctrl, device_pid);
                break;

            default:
            {
                int          result  = -1;
                unsigned int retries = 0;

                for(unsigned int attempt = 0; attempt < CORSAIR_V2_PROBE_RETRIES; attempt++)
                {
                    retries = attempt;
                    result  = StartTransaction(0);

                    if(result >= 0)
                    {
                        break;
                    }

                    if(attempt + 1 < CORSAIR_V2_PROBE_RETRIES)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_PROBE_RETRY_DELAY));
                        ClearPacketBuffer();
                    }
                }

                if(result > 0)
                {
                    /*-----------------------------------------------------*\
                    | A nonzero reply may mean a previous session left a    |
                    |   transaction handle open; close both handles and     |
                    |   retry the primary endpoint before considering       |
                    |   fallback.                                           |
                    \*-----------------------------------------------------*/
                    StopTransaction(0);
                    StopTransaction(1);

                    int retry_res = StartTransaction(0);

                    if(retry_res == 0)
                    {
                        LOG_INFO("[%s] Lighting endpoint %02X (close-and-retry succeeded after probe reply %d (%s), %u retries)",
                                 device_name.c_str(), light_ctrl,
                                 result, GetErrorString((uint8_t)result).c_str(), retries);
                    }
                    else if(retry_res > 0)
                    {
                        light_ctrl = CORSAIR_V2_LIGHT_CTRL1;
                        int fallback_res = StartTransaction(0);

                        if(fallback_res == 0)
                        {
                            LOG_INFO("[%s] Lighting endpoint %02X (endpoint %02X probe reply %d (%s), close-retry reply %d (%s), %u retries)",
                                     device_name.c_str(), light_ctrl, CORSAIR_V2_LIGHT_CTRL2,
                                     result, GetErrorString((uint8_t)result).c_str(),
                                     retry_res, GetErrorString((uint8_t)retry_res).c_str(), retries);
                        }
                        else
                        {
                            light_ctrl = CORSAIR_V2_LIGHT_CTRL2;
                            LOG_INFO("[%s] Lighting endpoint %02X (both endpoints refused: initial %d (%s), close-retry %d (%s), fallback %d, keeping default)",
                                     device_name.c_str(), light_ctrl,
                                     result, GetErrorString((uint8_t)result).c_str(),
                                     retry_res, GetErrorString((uint8_t)retry_res).c_str(), fallback_res);
                        }
                    }
                    else
                    {
                        LOG_INFO("[%s] Lighting endpoint %02X (close-and-retry got no valid reply after probe reply %d (%s), keeping default)",
                                 device_name.c_str(), light_ctrl,
                                 result, GetErrorString((uint8_t)result).c_str());
                    }
                }
                else if(result == 0)
                {
                    LOG_INFO("[%s] Lighting endpoint %02X (probe reply 0, %u retries)",
                             device_name.c_str(), light_ctrl, retries);
                }
                else
                {
                    LOG_INFO("[%s] Lighting endpoint %02X (no valid probe reply after %u attempts, keeping default)",
                             device_name.c_str(), light_ctrl, CORSAIR_V2_PROBE_RETRIES);
                }

                StopTransaction(0);
                break;
            }
        }
    }
    else
    {
        LOG_INFO("[%s] Lighting endpoint %02X (pinned for PID %04X)",
                 device_name.c_str(), light_ctrl, device_pid);
    }
}

CorsairPeripheralV2Controller::~CorsairPeripheralV2Controller()
{
    /*---------------------------------------------------------*\
    | Hand rendering back to the device's onboard firmware      |
    |   before releasing it.  Some devices (e.g. K70 Core RGB)  |
    |   stop generating onboard input events (e.g. the volume   |
    |   knob) while left in software render mode, and the mode  |
    |   persists until the next USB enumeration if it is never  |
    |   reverted.                                               |
    \*---------------------------------------------------------*/
    SetRenderMode(CORSAIR_V2_MODE_HW);

    hid_close(dev);
}

const corsair_v2_device* CorsairPeripheralV2Controller::GetDeviceData()
{
    if(!IsDeviceSupported())
    {
        return nullptr;
    }

    return corsair_v2_device_list[device_index];
}

bool CorsairPeripheralV2Controller::IsDeviceSupported()
{
    return device_index < CORSAIR_V2_DEVICE_COUNT;
}

std::string CorsairPeripheralV2Controller::GetDeviceLocation()
{
    return("HID: " + location);
}

std::string CorsairPeripheralV2Controller::GetErrorString(uint8_t err)
{
    switch(err)
    {
        case 1:
            return "Invalid Value";
        case 3:
            return "Failed";
        case 5:
            return "Unsupported";
        default:
            return "Protocol Error (Unknown)";
    }
}

std::string CorsairPeripheralV2Controller::GetFirmwareString()
{
    return "";
}

std::string CorsairPeripheralV2Controller::GetName()
{
    return device_name;
}

std::string CorsairPeripheralV2Controller::GetSerialString()
{
    wchar_t serial_string[128];
    int ret = hid_get_serial_number_string(dev, serial_string, 128);

    if(ret != 0)
    {
        return("");
    }

    return(StringUtils::wstring_to_string(serial_string));
}

void CorsairPeripheralV2Controller::SetRenderMode(corsair_v2_device_mode mode)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

    /*---------------------------------------------------------*\
    | Set Mode                                                  |
    \*---------------------------------------------------------*/
    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_SET;
    buffer[3]   = CORSAIR_V2_VALUE_MODE;
    buffer[5]   = mode;

    if(skip_reads)
    {
        hid_write(dev, buffer, pkt_size);
        if(mode == CORSAIR_V2_MODE_SW)
        {
            LOG_INFO("[%s] SetRenderMode(SW): skipped read", device_name.c_str());
        }
        return;
    }

    unsigned int max_attempts = (mode == CORSAIR_V2_MODE_SW) ? CORSAIR_V2_PROBE_RETRIES : 1;
    uint8_t      reply[CORSAIR_V2_PACKET_SIZE];
    int          write_len    = -1;
    int          read_len     = -1;
    unsigned int retries      = 0;

    for(unsigned int attempt = 0; attempt < max_attempts; attempt++)
    {
        retries   = attempt;
        write_len = hid_write(dev, buffer, pkt_size);

        if(write_len >= 0)
        {
            memset(reply, 0, CORSAIR_V2_PACKET_SIZE);
            read_len = hid_read_timeout(dev, reply, pkt_size, CORSAIR_V2_TIMEOUT);

            if(read_len >= 3)
            {
                break;
            }
        }
        else
        {
            read_len = -1;
        }

        if(attempt + 1 < max_attempts)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_PROBE_RETRY_DELAY));
            ClearPacketBuffer();
        }
    }

    if(mode == CORSAIR_V2_MODE_SW)
    {
        if(read_len >= 3)
        {
            LOG_INFO("[%s] SetRenderMode(SW): reply code %d (%u retries)",
                     device_name.c_str(), reply[2], retries);
        }
        else
        {
            LOG_INFO("[%s] SetRenderMode(SW): failed (write=%d, read=%d) after %u attempts",
                     device_name.c_str(), write_len, read_len, max_attempts);
        }
    }
}

void CorsairPeripheralV2Controller::LightingControl(uint8_t opt1)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

    /*---------------------------------------------------------*\
    | The Corsair command is the same for each initialisation   |
    |   packet and the registers and options differ for         |
    |   each peripheral supported by the protocol               |
    \*---------------------------------------------------------*/
    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_GET;
    buffer[3]   = opt1;
    buffer[5]   = 0x00;

    if(skip_reads)
    {
        hid_write(dev, buffer, pkt_size);
        LOG_INFO("[%s] LightingControl(0x%02X): skipped read", device_name.c_str(), opt1);
        return;
    }

    uint8_t      reply[CORSAIR_V2_PACKET_SIZE];
    int          write_len = -1;
    int          read_len  = -1;
    unsigned int retries   = 0;

    for(unsigned int attempt = 0; attempt < CORSAIR_V2_PROBE_RETRIES; attempt++)
    {
        retries   = attempt;
        write_len = hid_write(dev, buffer, pkt_size);

        if(write_len >= 0)
        {
            memset(reply, 0, CORSAIR_V2_PACKET_SIZE);
            read_len = hid_read_timeout(dev, reply, pkt_size, CORSAIR_V2_TIMEOUT);

            if(read_len >= 3)
            {
                break;
            }
        }
        else
        {
            read_len = -1;
        }

        if(attempt + 1 < CORSAIR_V2_PROBE_RETRIES)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_PROBE_RETRY_DELAY));
            ClearPacketBuffer();
        }
    }

    if(read_len >= 3)
    {
        LOG_INFO("[%s] LightingControl(0x%02X): reply code %d (%u retries)",
                 device_name.c_str(), opt1, reply[2], retries);
    }
    else
    {
        LOG_INFO("[%s] LightingControl(0x%02X): failed (write=%d, read=%d) after %u attempts",
                 device_name.c_str(), opt1, write_len, read_len, CORSAIR_V2_PROBE_RETRIES);
    }
}

unsigned int CorsairPeripheralV2Controller::GetKeyboardLayout()
{
    return GetAddress(0x41);
}

/*---------------------------------------------------------*\
| GetAddress returns NA when the device answers with a      |
|   protocol error, and a receiver whose device has not     |
|   woken answers zero.  Straight after enumeration both    |
|   are normal, so poll before treating either as final.    |
\*---------------------------------------------------------*/
unsigned int CorsairPeripheralV2Controller::GetAddressRetry(uint8_t address)
{
    unsigned int value = NA;

    for(unsigned int attempt = 0; attempt < CORSAIR_V2_PID_RETRIES; attempt++)
    {
        value = GetAddress(address);

        if(value != NA && value != 0)
        {
            return value;
        }

        if(attempt + 1 < CORSAIR_V2_PID_RETRIES)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_PID_RETRY_DELAY));
        }
    }

    return value;
}

unsigned int CorsairPeripheralV2Controller::GetAddress(uint8_t address)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];
    uint8_t read[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);
    memset(read, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_GET;
    buffer[3]   = address;

    hid_write(dev, buffer, pkt_size);
    hid_read_timeout(dev, read, pkt_size, CORSAIR_V2_TIMEOUT);

    unsigned int temp = (unsigned int)(read[6] << 24 | read[5] << 16 | read[4] << 8 | read[3]);
    LOG_DEBUG("[%s] GetAddress %02X - %02X %02X - %02X %02X %02X %02X   %02X %02X %02X %02X", device_name.c_str(),
              address, read[0], read[1], read[2], read[3], read[4], read[5], read[6], read[7], read[8], read[9]);

    uint8_t result = read[2];
    if(result > 0)
    {
        LOG_DEBUG("[%s] An error occurred! Get Address %02X failed - %d %s", device_name.c_str(),
                  address, result, GetErrorString(result).c_str());
        return -1;
    }
    return temp;
}

int CorsairPeripheralV2Controller::StartTransaction(uint8_t opt1)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_START_TX;
    buffer[3]   = opt1;
    buffer[4]   = light_ctrl;

    int written = hid_write(dev, buffer, pkt_size);

    if(skip_reads)
    {
        return 0;
    }

    if(written < 0)
    {
        return -1;
    }

    uint8_t reply[CORSAIR_V2_PACKET_SIZE];
    memset(reply, 0, CORSAIR_V2_PACKET_SIZE);

    int read_len = hid_read_timeout(dev, reply, pkt_size, CORSAIR_V2_TIMEOUT);
    if(read_len < 3)
    {
        return -1;
    }

    return reply[2];
}

void CorsairPeripheralV2Controller::StopTransaction(uint8_t opt1)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_STOP_TX;
    buffer[3]   = 0x01;
    buffer[4]   = opt1;

    hid_write(dev, buffer, pkt_size);

    if(!skip_reads)
    {
        hid_read_timeout(dev, buffer, pkt_size, CORSAIR_V2_TIMEOUT);
    }
}

void CorsairPeripheralV2Controller::ClearPacketBuffer()
{
    if(skip_reads)
    {
        return;
    }

    /*---------------------------------------------------------*\
    | Must stay signed: hid_read_timeout() returns a negative   |
    |   value on error; an unsigned result would never exit.    |
    |   Bound the drain so a chatty device cannot stall init.   |
    \*---------------------------------------------------------*/
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    for(int drained = 0; drained < 32; drained++)
    {
        int result = hid_read_timeout(dev, buffer, pkt_size, CORSAIR_V2_TIMEOUT_SHORT);
        if(result <= 0)
        {
            break;
        }
    }
}

void CorsairPeripheralV2Controller::SetLEDs(uint8_t *data, uint16_t data_size)
{
    const corsair_v2_device*    dev_data    = GetDeviceData();
    const uint8_t               offset1     = 8;
    const uint8_t               offset2     = 4;
    uint16_t                    remaining   = data_size;
    uint8_t                     buffer[CORSAIR_V2_PACKET_SIZE];
    uint8_t                     response[CORSAIR_V2_PACKET_SIZE];

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);
    memset(response, 0, CORSAIR_V2_PACKET_SIZE);

    //ClearPacketBuffer();
    StartTransaction(1);

    /*---------------------------------------------------------*\
    | Set the data header in packet 1 with the data length      |
    |   signaling how many packets to expect to the device      |
    \*---------------------------------------------------------*/
    buffer[1]               = write_cmd;
    buffer[2]               = CORSAIR_V2_CMD_BLK_W1;
    buffer[3]               = 1;
    buffer[4]               = data_size & 0xFF;
    buffer[5]               = data_size >> 8;

    /*---------------------------------------------------------*\
    | Check if the data needs more than 1 packet                |
    \*---------------------------------------------------------*/
    uint16_t copy_bytes     = pkt_size - offset1;

    if(remaining < copy_bytes)
    {
        copy_bytes          = remaining;
    }

    memcpy(&buffer[offset1], &data[0], copy_bytes);

    /*---------------------------------------------------------*\
    | A device whose output report is shorter than the size     |
    |   read from the GET reply rejects the write. Retry once   |
    |   so a transient error does not downgrade the device,     |
    |   then fall back to the default write size for good and   |
    |   rebuild packet 1                                        |
    \*---------------------------------------------------------*/
    if(hid_write(dev, buffer, pkt_size) < 0 && pkt_size > CORSAIR_V2_WRITE_SIZE
       && hid_write(dev, buffer, pkt_size) < 0)
    {
        LOG_WARNING("[%s] %d byte write rejected twice, using %d byte packets", device_name.c_str(), pkt_size, CORSAIR_V2_WRITE_SIZE);
        pkt_size            = CORSAIR_V2_WRITE_SIZE;
        copy_bytes          = std::min<uint16_t>(remaining, pkt_size - offset1);
        memset(&buffer[offset1], 0, sizeof(buffer) - offset1);
        memcpy(&buffer[offset1], &data[0], copy_bytes);
        hid_write(dev, buffer, pkt_size);
    }

    if(!skip_reads)
    {
        /*-----------------------------------------------------*\
        | Some devices (e.g. K100) drop packets that arrive     |
        | back to back.  Wait for the transaction response      |
        | before sending the next packet.                       |
        \*-----------------------------------------------------*/
        if(hid_read_timeout(dev, response, pkt_size, CORSAIR_V2_TIMEOUT_SHORT) <= 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_WRITE_PACE));
        }
    }

    remaining              -= copy_bytes;
    buffer[2]               = CORSAIR_V2_CMD_BLK_WN;
    copy_bytes              = pkt_size - offset2;

    /*---------------------------------------------------------*\
    | Send the remaining packets                                |
    \*---------------------------------------------------------*/
    while(remaining)
    {
        uint16_t index      = data_size - remaining;
        if(remaining < copy_bytes)
        {
            memset(&buffer[offset2], 0, copy_bytes);
            copy_bytes      = remaining;
        }

        memcpy(&buffer[offset2], &data[index], copy_bytes);

        hid_write(dev, buffer, pkt_size);

        /*-----------------------------------------------------*\
        | Pace the transfer: the device does not acknowledge    |
        |   continuation packets, so a short sleep keeps the    |
        |   MCU from being flooded.                             |
        \*-----------------------------------------------------*/
        std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_WRITE_PACE));

        remaining          -= copy_bytes;
    }

    StopTransaction(1);
}

void CorsairPeripheralV2Controller::UpdateHWMode(uint16_t mode, corsair_v2_color /*color_mode*/, uint8_t /*speed*/,
                                                 uint8_t /*direction*/, uint8_t /*brightness*/, std::vector<RGBColor> /*colors*/)
{
    /*---------------------------------------------------------*\
    | If we are switching to `Direct` mode                      |
    |   set device in software mode                             |
    \*---------------------------------------------------------*/
    if(mode == CORSAIR_V2_MODE_DIRECT)
    {
        SetRenderMode(CORSAIR_V2_MODE_SW);
        return;
    }

    /*
    SetRenderMode(CORSAIR_V2_MODE_HW);

    uint8_t buffer[CORSAIR_V2_WRITE_SIZE];
    memset(buffer, 0, CORSAIR_V2_WRITE_SIZE);
    */

    /*---------------------------------------------------------*\
    | Set the data header in packet 1 with the data length      |
    |   signaling how many packets to expect to the device      |
    \*---------------------------------------------------------*/

    /*
    buffer[1]               = write_cmd;
    buffer[2]               = CORSAIR_V2_CMD_BLK_W1;
    buffer[3]               = CORSAIR_V2_MODE_HW;
    buffer[4]               = 0x30;
    buffer[8]               = mode & 0xFF;
    buffer[9]               = mode >> 8;

    buffer[10]              = CORSAIR_V2_COLOR_SPECIFIC;
    buffer[11]              = speed;

    buffer[14]              = colors.size();

    for(size_t i = 0; i < colors.size(); ++i)
    {
        uint8_t offset      = 15 + (i * 4);

        buffer[offset]      = brightness;
        buffer[offset + 1]  = RGBGetBValue(colors[i]);
        buffer[offset + 2]  = RGBGetGValue(colors[i]);
        buffer[offset + 3]  = RGBGetRValue(colors[i]);
    }
    */

}
