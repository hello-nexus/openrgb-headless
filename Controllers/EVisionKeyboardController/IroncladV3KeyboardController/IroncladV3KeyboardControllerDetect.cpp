/*---------------------------------------------------------*\
| IroncladV3KeyboardControllerDetect.cpp                    |
|                                                           |
|   Detector for the Designed By GG Ironclad V3 keyboard    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <hidapi.h>
#include "DetectionManager.h"
#include "LogManager.h"
#include "IroncladV3KeyboardController.h"
#include "RGBController_IroncladV3Keyboard.h"

#define EVISION_VID                                 0x320F
#define IRONCLAD_V3_PID                             0x511E
#define IRONCLAD_V3_USAGE_PAGE                      0xFF1C

DetectedControllers DetectIroncladV3Keyboard(hid_device_info* info, const std::string& name)
{
    DetectedControllers detected_controllers;

    if(IroncladV3KeyboardController::IsStopped(info->path))
    {
        LOG_WARNING("[%s] Left alone: it gave no valid reply earlier and was not replugged", name.c_str());
        return(detected_controllers);
    }

    hid_device* dev = hid_open_path(info->path);

    if(dev)
    {
        IroncladV3KeyboardController* controller = new IroncladV3KeyboardController(dev, info->path, name);

        if(controller->Initialize())
        {
            detected_controllers.push_back(new RGBController_IroncladV3Keyboard(controller));
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

REGISTER_HID_DETECTOR_IP("Designed By GG Ironclad V3",  DetectIroncladV3Keyboard,   EVISION_VID,    IRONCLAD_V3_PID,    1, IRONCLAD_V3_USAGE_PAGE);
