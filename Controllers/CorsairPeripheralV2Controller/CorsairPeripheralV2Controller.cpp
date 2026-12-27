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
#include <cstdio>
#include <thread>

#ifdef _WIN32
#include <hidapi_winapi.h>
#endif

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
    dpi_thread_run      = false;

    memset(dpi_values, 0, sizeof(dpi_values));
    memset(dpi_colors, 0, sizeof(dpi_colors));
    CorsairV2DpiTableRefused(&dpi_hw_table);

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

    /*---------------------------------------------------------*\
    | Mice in the host DPI list read their stage table here,    |
    |   before the subclass switches to software mode, in case  |
    |   the mouse answers it only in hardware mode              |
    \*---------------------------------------------------------*/
    if(GetDpiDevice() != nullptr)
    {
        ReadDpiTable(&dpi_hw_table);
    }
}

CorsairPeripheralV2Controller::~CorsairPeripheralV2Controller()
{
    StopHostDpi();

    /*---------------------------------------------------------*\
    | Hand rendering back to the device's onboard firmware      |
    |   before releasing it.  Some devices (e.g. K70 Core RGB)  |
    |   stop generating onboard input events (e.g. the volume   |
    |   knob) while left in software render mode, and the mode  |
    |   persists until the next USB enumeration if it is never  |
    |   reverted.                                               |
    \*---------------------------------------------------------*/
    const corsair_v2_device* data = GetDeviceData();

    if(data != nullptr && data->pid == CORSAIR_K70_CORE_SE_RGB_PID)
    {
        HandBackChecked();
    }
    else
    {
        SetRenderMode(CORSAIR_V2_MODE_HW);
    }

    hid_close(dev);
}

/*---------------------------------------------------------*\
| GET or SET of the render mode for HandBackChecked().      |
|   Replies left from earlier commands are dropped first,   |
|   and only a reply that echoes this command counts.       |
|   Returns the reply code, -1 without a reply, or -2 when  |
|   the write failed.                                       |
\*---------------------------------------------------------*/
int CorsairPeripheralV2Controller::HandBackExchange(uint8_t cmd, uint8_t value, uint8_t* answer, std::chrono::steady_clock::time_point deadline)
{
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];

    for(int i = 0; i < CORSAIR_V2_DPI_DRAIN_MAX; i++)
    {
        if(hid_read_timeout(dev, buffer, pkt_size, 0) <= 0)
        {
            break;
        }
    }

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]   = write_cmd;
    buffer[2]   = cmd;
    buffer[3]   = CORSAIR_V2_VALUE_MODE;
    buffer[5]   = value;

    if(hid_write(dev, buffer, pkt_size) < 0)
    {
        return -2;
    }

    std::chrono::steady_clock::time_point read_end = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(CORSAIR_V2_TIMEOUT));

    while(true)
    {
        int wait_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(read_end - std::chrono::steady_clock::now()).count();

        if(wait_ms <= 0)
        {
            return -1;
        }

        memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);

        int length = hid_read_timeout(dev, buffer, pkt_size, wait_ms);

        if(length < 0)
        {
            return -1;
        }

        if(length >= 4 && buffer[0] == 0 && buffer[1] == cmd)
        {
            if(answer != nullptr)
            {
                *answer = buffer[3];
            }

            return buffer[2];
        }
    }
}

/*---------------------------------------------------------*\
| Hand-back for a keyboard whose dial stays dead after the  |
|   single unchecked command: repeat it until hardware mode |
|   reads back in two tries in a row.  The mode is read     |
|   after a pause, so one that does not hold is caught.     |
|   The first command goes out whatever happened before it, |
|   and no write starts past the limit after that.  Logged  |
|   as warnings because Nexus runs the daemon at that level.|
\*---------------------------------------------------------*/
void CorsairPeripheralV2Controller::HandBackChecked()
{
    std::lock_guard<std::recursive_mutex>   lock(cmd_mutex);
    std::chrono::steady_clock::time_point   start       = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point   deadline    = start + std::chrono::milliseconds(hand_back_limit);
    uint8_t                                 mode        = 0;
    int                                     mode_reply  = -1;
    int                                     held        = 0;
    int                                     tries       = 0;

#ifdef _WIN32
    hid_winapi_set_write_timeout(dev, CORSAIR_V2_HAND_BACK_WRITE);
#endif

    mode_reply  = HandBackExchange(CORSAIR_V2_CMD_GET, 0, &mode, deadline);

    LOG_WARNING("[%s] Hand-back: mode before %d (reply %d)", device_name.c_str(), mode, mode_reply);

    while(held < 2 && tries < CORSAIR_V2_HAND_BACK_TRIES && (tries == 0 || std::chrono::steady_clock::now() < deadline))
    {
        tries++;
        mode            = 0;
        mode_reply      = -1;

        int set_reply   = HandBackExchange(CORSAIR_V2_CMD_SET, CORSAIR_V2_MODE_HW, nullptr, deadline);

        std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_HAND_BACK_PAUSE));

        if(std::chrono::steady_clock::now() < deadline)
        {
            mode_reply  = HandBackExchange(CORSAIR_V2_CMD_GET, 0, &mode, deadline);
        }

        held            = (mode_reply == 0 && mode == CORSAIR_V2_MODE_HW) ? held + 1 : 0;

        LOG_WARNING("[%s] Hand-back try %d: command reply %d, mode %d (reply %d)", device_name.c_str(), tries, set_reply, mode, mode_reply);
    }

    LOG_WARNING("[%s] Hand-back %s after %d tries in %d ms, final mode %d", device_name.c_str(),
                (held >= 2) ? "confirmed" : "NOT confirmed", tries,
                (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(), mode);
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

/*---------------------------------------------------------*\
| Devices whose own inputs stay dead in software mode after |
|   the daemon exits: mouse buttons and DPI, and the volume |
|   dial of the K70 Core SE RGB                             |
\*---------------------------------------------------------*/
bool CorsairPeripheralV2Controller::ReleaseOnDrainExit()
{
    const corsair_v2_device* data = GetDeviceData();

    return(data != nullptr && (data->type == DEVICE_TYPE_MOUSE || data->pid == CORSAIR_K70_CORE_SE_RGB_PID));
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
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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

bool CorsairPeripheralV2Controller::SetAddress(uint8_t address, unsigned int value)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
    uint8_t buffer[CORSAIR_V2_PACKET_SIZE];
    uint8_t read[CORSAIR_V2_PACKET_SIZE];

    if(!skip_reads)
    {
        for(int i = 0; i < CORSAIR_V2_DPI_DRAIN_MAX; i++)
        {
            if(hid_read_timeout(dev, read, pkt_size, 0) <= 0)
            {
                break;
            }
        }
    }

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);
    memset(read, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]   = write_cmd;
    buffer[2]   = CORSAIR_V2_CMD_SET;
    buffer[3]   = address;
    buffer[5]   = value & 0xFF;
    buffer[6]   = (value >> 8) & 0xFF;
    buffer[7]   = (value >> 16) & 0xFF;
    buffer[8]   = (value >> 24) & 0xFF;

    hid_write(dev, buffer, pkt_size);

    if(skip_reads)
    {
        return true;
    }

    hid_read_timeout(dev, read, pkt_size, CORSAIR_V2_TIMEOUT);

    uint8_t result = read[2];
    if(result > 0)
    {
        LOG_DEBUG("[%s] Set Address %02X to %08X failed - %d %s", device_name.c_str(),
                  address, value, result, GetErrorString(result).c_str());
        return false;
    }
    return true;
}

int CorsairPeripheralV2Controller::StartTransaction(uint8_t opt1)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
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

void CorsairPeripheralV2Controller::SetLedsDirect(std::vector<RGBColor *> colors)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
    std::vector<RGBColor>   values(colors.size());

    for(std::size_t i = 0; i < colors.size(); i++)
    {
        values[i]           = *colors[i];
    }

    /*---------------------------------------------------------*\
    | Keep the frame as the user set it, so a DPI step can      |
    |   redraw the indicator over it                            |
    \*---------------------------------------------------------*/
    last_frame              = values;

    ApplyDpiIndicator(values);
    WriteFrame(values);
}

const corsair_v2_dpi_device* CorsairPeripheralV2Controller::GetDpiDevice()
{
    const corsair_v2_device* dev_data = GetDeviceData();

    if(dev_data == nullptr)
    {
        return nullptr;
    }

    for(unsigned int i = 0; i < CORSAIR_V2_DPI_DEVICE_COUNT; i++)
    {
        if(corsair_v2_dpi_device_list[i].pid == dev_data->pid)
        {
            return &corsair_v2_dpi_device_list[i];
        }
    }

    return nullptr;
}

/*---------------------------------------------------------*\
| A failed property read returns NA, so both name the same  |
|   refused value                                           |
\*---------------------------------------------------------*/
static_assert(NA == CORSAIR_V2_DPI_REFUSED, "NA and CORSAIR_V2_DPI_REFUSED must match");

/*---------------------------------------------------------*\
| GET of one DPI property for host DPI.  A reply echoes the |
|   command but not the property, so replies left from an   |
|   earlier command are dropped first: a late one would     |
|   otherwise read as this property's value.  Returns NA    |
|   when the mouse refuses the property or does not answer, |
|   and sets mismatch when the reply is not a GET reply, so |
|   later replies cannot be trusted either.                 |
\*---------------------------------------------------------*/
unsigned int CorsairPeripheralV2Controller::ReadDpiProperty(uint8_t prop, bool* mismatch)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
    uint8_t         buffer[CORSAIR_V2_PACKET_SIZE];
    uint8_t         read[CORSAIR_V2_PACKET_SIZE];

    for(int i = 0; i < CORSAIR_V2_DPI_DRAIN_MAX; i++)
    {
        if(hid_read_timeout(dev, read, pkt_size, 0) <= 0)
        {
            break;
        }
    }

    memset(buffer, 0, CORSAIR_V2_PACKET_SIZE);
    memset(read, 0, CORSAIR_V2_PACKET_SIZE);

    buffer[1]                   = write_cmd;
    buffer[2]                   = CORSAIR_V2_CMD_GET;
    buffer[3]                   = prop;

    hid_write(dev, buffer, pkt_size);

    int length                  = hid_read_timeout(dev, read, pkt_size, CORSAIR_V2_TIMEOUT);

    if(length < 7)
    {
        return NA;
    }

    if(read[1] != CORSAIR_V2_CMD_GET)
    {
        *mismatch               = true;
        return NA;
    }

    if(read[2] > 0)
    {
        return NA;
    }

    return (unsigned int)(read[6] << 24 | read[5] << 16 | read[4] << 8 | read[3]);
}

/*---------------------------------------------------------*\
| Reads the stage index and enabled stage mask, and the     |
|   stage DPI and colors only when the mask is answered:    |
|   a mouse that refuses the mask refuses them too          |
\*---------------------------------------------------------*/
void CorsairPeripheralV2Controller::ReadDpiTable(corsair_v2_dpi_table* table)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);
    bool    mismatch            = false;

    CorsairV2DpiTableRefused(table);

    table->index                = ReadDpiProperty(CORSAIR_V2_PROP_DPI_INDEX, &mismatch);

    if(mismatch)
    {
        return;
    }

    table->mask                 = ReadDpiProperty(CORSAIR_V2_PROP_DPI_MASK, &mismatch);

    if(mismatch || table->mask == NA)
    {
        return;
    }

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX && !mismatch; stage++)
    {
        table->values[stage]    = ReadDpiProperty(CORSAIR_V2_PROP_DPI_STAGE_FIRST + stage, &mismatch);
    }

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX && !mismatch; stage++)
    {
        table->colors[stage]    = ReadDpiProperty(CORSAIR_V2_PROP_DPI_COLOR_FIRST + stage, &mismatch);
    }
}

/*---------------------------------------------------------*\
| Software lighting mode stops the firmware acting on the   |
|   DPI buttons, so the host does what the firmware would:  |
|   on a DPI button press it moves to the next stage and    |
|   shows that stage on the DPI dots, stopping at the first |
|   and last stage like the firmware.                       |
|                                                           |
|   A mouse that answers its enabled stage mask keeps its   |
|   own stages: each step is written to its stage index.    |
|   A mouse that refuses the mask (the Dark Core RGB Pro    |
|   refuses every stage property) steps the stages Nexus    |
|   sets with NexusDpiSetStages and writes the DPI to the   |
|   active DPI properties.  Until stages are set it leaves  |
|   the DPI as it is.  Mice without a reachable button      |
|   report collection are left as they were.                |
\*---------------------------------------------------------*/
void CorsairPeripheralV2Controller::StartHostDpi(const char* event_path)
{
    const corsair_v2_dpi_device* dpi_info = GetDpiDevice();

    if(dpi_info == nullptr)
    {
        return;
    }

    if(event_path == nullptr)
    {
        LOG_WARNING("[%s] Host DPI off: no button report collection (interface %d, usage page %04X, usage %04X) matched this mouse",
                    device_name.c_str(), CORSAIR_V2_DPI_EVENT_INTERFACE, CORSAIR_V2_DPI_EVENT_USAGE_PAGE, CORSAIR_V2_DPI_EVENT_USAGE);
        return;
    }

    hid_device* event_dev = hid_open_path(event_path);

    if(event_dev == nullptr)
    {
        LOG_WARNING("[%s] Host DPI off: could not open button report collection %s", device_name.c_str(), event_path);
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    corsair_v2_dpi_table    software;

    ReadDpiTable(&software);

    corsair_v2_dpi_table    table       = CorsairV2DpiMergeTables(software, dpi_hw_table);
    unsigned int            mask        = CorsairV2DpiStageMask(table.mask);
    bool                    own_stages  = (table.mask != NA);

    if(own_stages)
    {
        for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX; stage++)
        {
            if(!(mask & (1u << stage)))
            {
                continue;
            }

            if(table.values[stage] == NA || table.values[stage] == 0)
            {
                mask               &= ~(1u << stage);
                continue;
            }

            dpi_values[stage]       = table.values[stage];
            dpi_colors[stage]       = (table.colors[stage] == NA) ? 0 : CorsairV2DpiColor(table.colors[stage]);
        }

        if(table.index == NA || mask == 0)
        {
            LOG_WARNING("[%s] Host DPI off: stage index or enabled stages unreadable", device_name.c_str());
            hid_close(event_dev);
            return;
        }

        dpi_mask                = mask;
    }

    LOG_WARNING("[%s] Host DPI: buttons on %s, %s, stage index %08X, enabled stages %02X", device_name.c_str(), event_path,
                own_stages ? "mouse stages" : "stages from Nexus", table.index, mask);

    dpi_device                  = dpi_info;
    dpi_dev                     = event_dev;
    dpi_host_stages             = !own_stages;
    dpi_stage                   = (table.index < CORSAIR_V2_DPI_STAGES_MAX) ? (int)table.index : 0;
    dpi_thread_run              = true;
    dpi_thread                  = new std::thread(&CorsairPeripheralV2Controller::DpiThread, this);
}

void CorsairPeripheralV2Controller::StopHostDpi()
{
    /*---------------------------------------------------------*\
    | Join without holding cmd_mutex: a step in progress needs  |
    |   it to finish                                            |
    \*---------------------------------------------------------*/
    if(dpi_thread != nullptr)
    {
        dpi_thread_run          = false;
        dpi_thread->join();
        delete dpi_thread;
        dpi_thread              = nullptr;
    }

    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    if(dpi_dev != nullptr)
    {
        hid_close(dpi_dev);
        dpi_dev                 = nullptr;
    }

    dpi_device                  = nullptr;
}

/*---------------------------------------------------------*\
| The DPI dots show the current stage in its color whenever |
|   the host steps stages, over whatever the user's         |
|   lighting sets there: the indicator is not a lighting    |
|   LED while host DPI is active, except in a black frame.  |
\*---------------------------------------------------------*/
void CorsairPeripheralV2Controller::ApplyDpiIndicator(std::vector<RGBColor>& values)
{
    if(dpi_device == nullptr || dpi_stage < 0 || dpi_mask == 0)
    {
        return;
    }

    /*---------------------------------------------------------*\
    | A black frame is lights off or the shutdown blackout:     |
    |   the dots stay dark with the rest                        |
    \*---------------------------------------------------------*/
    if(CorsairV2DpiFrameIsBlack(values.data(), (unsigned int)values.size()))
    {
        return;
    }

    int         dots            = CorsairV2DpiIndicatorDots(dpi_stage, dpi_device->indicator_count);
    RGBColor    color           = (dpi_stage < CORSAIR_V2_DPI_STAGES_MAX) ? dpi_colors[dpi_stage] : 0;

    for(int i = 0; i < dpi_device->indicator_count; i++)
    {
        std::size_t idx         = dpi_device->indicator_first + i;

        if(idx < values.size())
        {
            values[idx]         = (i < dots) ? color : 0;
        }
    }
}

void CorsairPeripheralV2Controller::RedrawDpiIndicator()
{
    if(last_frame.empty())
    {
        return;
    }

    std::vector<RGBColor> values = last_frame;

    ApplyDpiIndicator(values);
    WriteFrame(values);
}

void CorsairPeripheralV2Controller::DpiThread()
{
    unsigned char   report[CORSAIR_V2_PACKET_SIZE];
    unsigned int    last_buttons    = 0;
    unsigned char   subdevice       = write_cmd & 0x07;
    unsigned int    up_bit          = 1u << dpi_device->dpi_up_bit;
    unsigned int    down_bit        = 1u << dpi_device->dpi_down_bit;

    while(dpi_thread_run.load())
    {
        memset(report, 0, sizeof(report));

        int length = hid_read_timeout(dpi_dev, report, sizeof(report), CORSAIR_V2_DPI_READ_TIMEOUT);

        if(length < 0)
        {
            LOG_WARNING("[%s] Host DPI: button report read failed, DPI buttons stop here", device_name.c_str());
            break;
        }

        if(length == 0)
        {
            continue;
        }

        unsigned int pressed = CorsairV2DpiPressedButtons(report, length, subdevice, &last_buttons);

        if(pressed & up_bit)
        {
            StepDpi(1);
        }

        if(pressed & down_bit)
        {
            StepDpi(-1);
        }
    }
}

/*---------------------------------------------------------*\
| Writes the current host stage's DPI to the active DPI     |
|   properties                                              |
\*---------------------------------------------------------*/
void CorsairPeripheralV2Controller::ApplyHostDpiStage()
{
    if(dpi_stage < 0 || dpi_stage >= CORSAIR_V2_DPI_STAGES_MAX || !(dpi_mask & (1u << dpi_stage)))
    {
        return;
    }

    SetAddress(CORSAIR_V2_PROP_DPI_X, dpi_values[dpi_stage]);
    SetAddress(CORSAIR_V2_PROP_DPI_Y, dpi_values[dpi_stage]);
}

void CorsairPeripheralV2Controller::StepDpi(int direction)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    if(dpi_device == nullptr || dpi_mask == 0)
    {
        return;
    }

    /*---------------------------------------------------------*\
    | Step from the stage last applied: a missed reply reads    |
    |   as stage 0, and a mouse that ignores the index write    |
    |   would otherwise hold every press on one stage           |
    \*---------------------------------------------------------*/
    int before                  = dpi_stage;
    int next                    = CorsairV2DpiNextStage(before, dpi_mask, direction, dpi_device->wrap);

    if(next != before)
    {
        dpi_stage               = next;

        if(dpi_host_stages)
        {
            ApplyHostDpiStage();
        }
        else
        {
            SetAddress(CORSAIR_V2_PROP_DPI_INDEX, (unsigned int)next);

            /*-------------------------------------------------*\
            | If the index alone did not apply the stage's      |
            |   stored DPI, set the active DPI to it as well    |
            \*-------------------------------------------------*/
            if(GetAddress(CORSAIR_V2_PROP_DPI_X) != dpi_values[next])
            {
                SetAddress(CORSAIR_V2_PROP_DPI_X, dpi_values[next]);
                SetAddress(CORSAIR_V2_PROP_DPI_Y, dpi_values[next]);
            }
        }
    }

    RedrawDpiIndicator();
}

bool CorsairPeripheralV2Controller::NexusDpiAvailable()
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    return dpi_device != nullptr;
}

bool CorsairPeripheralV2Controller::NexusDpiGetInfo(std::vector<unsigned char>& payload)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    if(dpi_device == nullptr)
    {
        return false;
    }

    corsair_v2_host_stage   host[CORSAIR_V2_DPI_STAGES_MAX];
    corsair_v2_host_stage   own[CORSAIR_V2_DPI_STAGES_MAX];
    int                     host_count  = 0;
    int                     own_count   = 0;

    for(int stage = 0; stage < CORSAIR_V2_DPI_STAGES_MAX; stage++)
    {
        if(!(dpi_mask & (1u << stage)))
        {
            continue;
        }

        corsair_v2_host_stage entry = { dpi_values[stage], dpi_colors[stage] };

        if(dpi_host_stages)
        {
            host[host_count++]      = entry;
        }
        else
        {
            own[own_count++]        = entry;
        }
    }

    CorsairV2DpiBuildInfo(payload, &dpi_device->limits, dpi_host_stages, dpi_host_stages && dpi_stages_set,
                          (dpi_host_stages && !dpi_stages_set) ? -1 : dpi_stage,
                          host, host_count, dpi_device->default_stages, dpi_device->default_count, own, own_count);

    return true;
}

/*---------------------------------------------------------*\
| Replaces the host stages.  An empty list clears them,     |
|   which stops the host handling the DPI buttons and frees |
|   the DPI dots for the user's lighting.  A mouse with     |
|   stages of its own refuses the call.  The current stage  |
|   stays where it is, held inside the new list, and its    |
|   DPI is applied so an edit takes effect straight away.   |
\*---------------------------------------------------------*/
bool CorsairPeripheralV2Controller::NexusDpiSetStages(const unsigned char* payload, unsigned int size)
{
    std::lock_guard<std::recursive_mutex> lock(cmd_mutex);

    if(dpi_device == nullptr || !dpi_host_stages)
    {
        return false;
    }

    corsair_v2_host_stage   stages[CORSAIR_V2_DPI_STAGES_MAX];
    int                     count       = CorsairV2DpiParseStages(payload, size, &dpi_device->limits, stages);

    if(count < 0 || count > CORSAIR_V2_DPI_STAGES_MAX)
    {
        return false;
    }

    memset(dpi_values, 0, sizeof(dpi_values));
    memset(dpi_colors, 0, sizeof(dpi_colors));

    for(int i = 0; i < count; i++)
    {
        dpi_values[i]           = stages[i].dpi;
        dpi_colors[i]           = stages[i].color;
    }

    dpi_mask                    = (count == 0) ? 0 : ((1u << count) - 1);
    dpi_stages_set              = (count > 0);

    if(count > 0)
    {
        dpi_stage               = std::min(std::max(dpi_stage, 0), count - 1);
        ApplyHostDpiStage();
    }

    RedrawDpiIndicator();

    return true;
}
