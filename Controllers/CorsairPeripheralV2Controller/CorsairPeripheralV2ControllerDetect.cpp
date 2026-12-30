/*---------------------------------------------------------*\
| CorsairPeripheralV2ControllerDetect.cpp                   |
|                                                           |
|   Detector for Corsair V2 peripherals                     |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

/*---------------------------------------------------------*\
| OpenRGB includes                                          |
\*---------------------------------------------------------*/
#include <chrono>
#include <cwchar>
#include <thread>
#include <hidapi.h>
#include "DetectionManager.h"
#include "LogManager.h"

/*---------------------------------------------------------*\
| Corsair Peripheral specific includes                      |
\*---------------------------------------------------------*/
#include "CorsairPeripheralV2Devices.h"
#include "CorsairPeripheralV2Release.h"
#include "RGBController_CorsairV2Hardware.h"
#include "RGBController_CorsairV2Software.h"

#define CORSAIR_PERIPHERAL_CONTROLLER_NAME "Corsair V2 Peripheral"

/*---------------------------------------------------------*\
| Corsair vendor ID                                         |
\*---------------------------------------------------------*/
#define CORSAIR_VID                                 0x1B1C

/*---------------------------------------------------------*\
| Finds the button report collection of the same mouse as   |
|   info: same VID/PID and serial number.  Without serial   |
|   numbers it is used only when exactly one exists, so two |
|   identical mice are never crossed.  Returns an empty     |
|   string when no single collection matches.               |
\*---------------------------------------------------------*/
static std::string FindCorsairV2ButtonReportPath(hid_device_info* info)
{
    std::string         path;
    int                 matches     = 0;
    bool                by_serial   = (info->serial_number != NULL) && (info->serial_number[0] != 0);
    hid_device_info*    devs        = hid_enumerate(info->vendor_id, info->product_id);

    for(hid_device_info* cur = devs; cur != NULL; cur = cur->next)
    {
        if(cur->interface_number != CORSAIR_V2_DPI_EVENT_INTERFACE
        || cur->usage_page       != CORSAIR_V2_DPI_EVENT_USAGE_PAGE
        || cur->usage            != CORSAIR_V2_DPI_EVENT_USAGE)
        {
            continue;
        }

        if(by_serial && (cur->serial_number == NULL || wcscmp(cur->serial_number, info->serial_number) != 0))
        {
            continue;
        }

        path                    = cur->path;
        matches++;
    }

    hid_free_enumeration(devs);

    if(matches != 1)
    {
        path.clear();
    }

    return(path);
}

/*---------------------------------------------------------*\
| Mice in the host DPI list get their DPI buttons handled   |
|   on the host while in software lighting mode             |
\*---------------------------------------------------------*/
static void StartCorsairV2HostDpi(CorsairPeripheralV2Controller* controller, hid_device_info* info)
{
    if(controller->GetDpiDevice() == nullptr)
    {
        return;
    }

    std::string path = FindCorsairV2ButtonReportPath(info);

    controller->StartHostDpi(path.empty() ? nullptr : path.c_str());
}

DetectedControllers DetectCorsairV2HardwareControllers(hid_device_info* info, const std::string& name)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        CorsairPeripheralV2HWController*    controller      = new CorsairPeripheralV2HWController(dev, info->path, name, info->vendor_id, info->product_id);

        /*---------------------------------------------------------*\
        | A device whose PID is not in the device list has no       |
        |   zone or LED data to build an RGBController from.        |
        |   Drop it here: building one anyway indexes the device    |
        |   list with an index that was never set.                  |
        \*---------------------------------------------------------*/
        if(!controller->IsDeviceSupported())
        {
            LOG_WARNING("[%s] not registering device, capabilities unknown.", name.c_str());
            delete controller;
            return(detected_controllers);
        }

        StartCorsairV2HostDpi(controller, info);

        RGBController_CorsairV2HW*          rgb_controller  = new RGBController_CorsairV2HW(controller);

        detected_controllers.push_back(rgb_controller);
    }

    return(detected_controllers);
}

DetectedControllers DetectCorsairV2SoftwareControllers(hid_device_info* info, const std::string& name)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        CorsairPeripheralV2SWController*    controller      = new CorsairPeripheralV2SWController(dev, info->path, name, info->vendor_id, info->product_id);

        if(!controller->IsDeviceSupported())
        {
            LOG_WARNING("[%s] not registering device, capabilities unknown.", name.c_str());
            delete controller;
            return(detected_controllers);
        }

        StartCorsairV2HostDpi(controller, info);

        RGBController_CorsairV2SW*          rgb_controller  = new RGBController_CorsairV2SW(controller);

        detected_controllers.push_back(rgb_controller);
    }

    return(detected_controllers);
}

/*---------------------------------------------------------*\
| Hand a device whose detector is disabled back to hardware |
|   mode: read the render mode and, unless it already reads |
|   hardware, send the SET the controller destructor sends. |
|   Nothing else is written, so no lighting changes hands.  |
\*---------------------------------------------------------*/
static int CorsairV2ReleaseGet(hid_device* dev, uint8_t write_cmd, uint8_t property, uint8_t* buffer)
{
    CorsairV2BuildPropertyPacket(buffer, CORSAIR_V2_RELEASE_REPORT_SIZE, write_cmd, CORSAIR_V2_CMD_GET, property, 0);

    hid_write(dev, buffer, CORSAIR_V2_RELEASE_REPORT_SIZE);

    return(hid_read_timeout(dev, buffer, CORSAIR_V2_RELEASE_MAX_SIZE, CORSAIR_V2_TIMEOUT));
}

static uint16_t CorsairV2ReleaseListPacketSize(uint16_t pid)
{
    for(unsigned int device_idx = 0; device_idx < CORSAIR_V2_DEVICE_COUNT; device_idx++)
    {
        if(corsair_v2_device_list[device_idx]->pid == pid)
        {
            return(corsair_v2_device_list[device_idx]->pkt_size);
        }
    }

    return(0);
}

void ReleaseCorsairV2Device(hid_device_info* info, const std::string& name)
{
    hid_device* dev = hid_open_path(info->path);

    if(!dev)
    {
        LOG_WARNING("[%s] Cannot open the device to hand it back to hardware mode", name.c_str());
        return;
    }

    bool        skip_reads;
    uint8_t     write_cmd   = CorsairV2ReleaseWriteCmd(info->product_id, &skip_reads);
    uint16_t    device_pid  = info->product_id;
    uint8_t     buffer[CORSAIR_V2_RELEASE_MAX_SIZE];
    int         reply_len   = -1;

    /*-----------------------------------------------------*\
    | Behind a receiver the detector PID is the receiver's: |
    | ask the device for its own, as the constructor does   |
    \*-----------------------------------------------------*/
    if(write_cmd == CORSAIR_V2_WRITE_WIRELESS_ID)
    {
        for(unsigned int attempt = 0; attempt < CORSAIR_V2_PID_RETRIES; attempt++)
        {
            unsigned int    value;
            int             pid_len     = CorsairV2ReleaseGet(dev, write_cmd, CORSAIR_V2_RELEASE_PID_PROPERTY, buffer);

            if(CorsairV2ReleaseReadValue(buffer, pid_len, &value) && value != 0)
            {
                device_pid = (uint16_t)value;
                break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(CORSAIR_V2_PID_RETRY_DELAY));
        }
    }

    if(!skip_reads)
    {
        reply_len = CorsairV2ReleaseGet(dev, write_cmd, CORSAIR_V2_VALUE_MODE, buffer);

        if(!CorsairV2ReleaseNeeded(buffer, reply_len))
        {
            LOG_INFO("[%s] Already in hardware mode, nothing to hand back", name.c_str());
            hid_close(dev);
            return;
        }
    }

    uint16_t    pkt_size    = CorsairV2ReleasePacketSize(reply_len, CorsairV2ReleaseListPacketSize(device_pid));

    LOG_INFO("[%s] Handing back to hardware mode (mode read %s %d)", name.c_str(),
             (reply_len >= 4) ? "as" : "failed,", (reply_len >= 4) ? buffer[3] : reply_len);

    CorsairV2BuildPropertyPacket(buffer, pkt_size, write_cmd, CORSAIR_V2_CMD_SET, CORSAIR_V2_VALUE_MODE, CORSAIR_V2_MODE_HW);
    hid_write(dev, buffer, pkt_size);

    if(!skip_reads)
    {
        hid_read_timeout(dev, buffer, pkt_size, CORSAIR_V2_TIMEOUT);
    }

    hid_close(dev);
}

REGISTER_HID_RELEASER(DetectCorsairV2HardwareControllers,   ReleaseCorsairV2Device);
REGISTER_HID_RELEASER(DetectCorsairV2SoftwareControllers,   ReleaseCorsairV2Device);

/*---------------------------------------------------------*\
| Keyboards                                                 |
\*---------------------------------------------------------*/
REGISTER_HID_DETECTOR_IP("Corsair K55 RGB PRO",                     DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_K55_RGB_PRO_PID,                1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K57 RGB (Wired)",                 DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_K57_RGB_WIRED_PID,              1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K60 RGB PRO",                     DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_K60_RGB_PRO_PID,                1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K60 RGB PRO SE",                  DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_K60_RGB_PRO_SE_PID,             1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K60 RGB PRO Low Profile",         DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_K60_RGB_PRO_LP_PID,             1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K60 RGB PRO TKL Black",           DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K60_RGB_PRO_TKL_B_PID,          1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K60 RGB PRO TKL White",           DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K60_RGB_PRO_TKL_W_PID,          1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K65 Mini",                        DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K65_MINI_PID,                   1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K65 PRO MINI",                    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K65_PRO_MINI_PID,               1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 Core RGB",                    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_CORE_RGB_PID,               1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 Core SE RGB",                 DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_CORE_SE_RGB_PID,            1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 Core RGB TKL",                DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_CORE_RGB_TKL_PID,           1,  0xFF42);

REGISTER_HID_DETECTOR_IP("Corsair K70 PRO MINI WIRELESS Black",     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_PRO_MINI_WIRELESS_B_PID,    1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 PRO MINI WIRELESS White",     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_PRO_MINI_WIRELESS_W_PID,    1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 RGB PRO",                     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_RGB_PRO_PID,                1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 RGB PRO V2",                  DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_RGB_PRO_V2_PID,             1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 RGB PRO Optical",             DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_RGB_PRO_OPTICAL_PID,        1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 RGB TKL",                     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_RGB_TKL_PID,                1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K70 RGB TKL Champion Series",     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K70_RGB_TKL_CS_PID,             1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K95 RGB PLATINUM XT",             DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K95_PLATINUM_XT_PID,            1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K100 RGB Optical",                DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K100_OPTICAL_V1_PID,            1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K100 RGB Optical",                DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K100_OPTICAL_V2_PID,            1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair K100 MX Red",                     DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_K100_MXRED_PID,                 1,  0xFF42);

/*---------------------------------------------------------*\
| Mice                                                      |
\*---------------------------------------------------------*/
REGISTER_HID_DETECTOR_IP("Corsair Dark Core RGB SE (Wired)",        DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_DARK_CORE_RGB_PID,              1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Dark Core RGB Pro SE (Wired)",    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_DARK_CORE_RGB_PRO_PID,          1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Dark Core RGB Pro (Wired)",       DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_DARK_CORE_RGB_PRO_WIRED_PID,    1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Harpoon Wireless (Wired)",        DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_HARPOON_WIRELESS_PID,           1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Ironclaw Wireless (Wired)",       DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_IRONCLAW_WIRELESS_PID,          1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Ironclaw Wireless SE (Wired)",    DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_IRONCLAW_WIRELESS_SE_PID,       1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Ironclaw Wireless SE",            DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_SLIPSTREAM_IRONCLAW_SE_PID,     1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Katar Pro",                       DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_KATAR_PRO_PID,                  1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Katar Pro V2",                    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_KATAR_PRO_V2_PID,               1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Katar Pro XT",                    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_KATAR_PRO_XT_PID,               1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M55 RGB PRO",                     DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_M55_RGB_PRO_PID,                1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M65 RGB Ultra Wired",             DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_M65_RGB_ULTRA_WIRED_PID,        1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M65 RGB Ultra Wireless (Wired)",  DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_M65_RGB_ULTRA_WIRELESS_PID,     1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M75 Gaming Mouse",                DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_M75_GAMING_MOUSE_PID,           1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M75 Wireless",                    DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_SLIPSTREAM_M75_PID,             1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair M75 Wireless (Wired)",            DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_M75_WIRELESS_PID,               1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Scimitar Elite RGB",              DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_SCIMITAR_ELITE_RGB_V2_PID,      1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Slipstream Wireless Receiver HW", DetectCorsairV2HardwareControllers, CORSAIR_VID,    CORSAIR_SLIPSTREAM_WIRELESS_PID1,       1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Slipstream Wireless Receiver SW", DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_SLIPSTREAM_WIRELESS_PID2,       1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair Slipstream Wireless Receiver HW", DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_SLIPSTREAM_WIRELESS_V2_PID1,    1,  0xFF42);

/*---------------------------------------------------------*\
| Mousemat                                                  |
\*---------------------------------------------------------*/
REGISTER_HID_DETECTOR_IP("Corsair MM700",                           DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_MM700_PID,                      1,  0xFF42);
REGISTER_HID_DETECTOR_IP("Corsair MM700 3XL",                       DetectCorsairV2SoftwareControllers, CORSAIR_VID,    CORSAIR_MM700_3XL_PID,                  1,  0xFF42);
