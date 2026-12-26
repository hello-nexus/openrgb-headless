/*---------------------------------------------------------*\
| HIDLampArrayControllerDetect.cpp                          |
|                                                           |
|   Detector for HID LampArray Devices                      |
|                                                           |
|   Adam Honse (calcprogrammer1@gmail.com)      26 Mar 2024 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-only                   |
\*---------------------------------------------------------*/

#include "DetectionManager.h"
#include "HIDLampArrayController.h"
#include "RGBController.h"
#include "RGBController_HIDLampArray.h"
#include <vector>
#include <hidapi.h>

DetectedControllers DetectHIDLampArrayControllers(hid_device_info* info, const std::string& /*name*/)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        HIDLampArrayController* controller = new HIDLampArrayController(dev, info->path);

        /*-------------------------------------------------*\
        | Only create the RGBController if there are lamps  |
        | detected in the controller.  Otherwise, delete    |
        | the controller.                                   |
        \*-------------------------------------------------*/
        if(controller->GetLampCount() > 0)
        {
            RGBController_HIDLampArray* rgb_controller = new RGBController_HIDLampArray(controller);

            detected_controllers.push_back(rgb_controller);
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

REGISTER_HID_DETECTOR_PU_ONLY("HID LampArray Device", DetectHIDLampArrayControllers, 0x59, 0x01);

/*---------------------------------------------------------*\
| Nexus holds the generic detector above off, since a board |
| with a driver of its own would show up twice. This board  |
| has none, so its LampArray collection gets a detector of  |
| its own name.                                             |
\*---------------------------------------------------------*/
REGISTER_HID_DETECTOR_PU("Colorful MBoard LampArray", DetectHIDLampArrayControllers, 0x2F4C, 0x1013, 0x59, 0x01);

/*---------------------------------------------------------*\
| Runs once, with the detector disabled, for a device an    |
| earlier daemon exited without deleting                    |
\*---------------------------------------------------------*/
static void ReleaseHIDLampArray(hid_device_info* info, const std::string& name)
{
    hid_device* dev = hid_open_path(info->path);

    if(!dev)
    {
        LOG_WARNING("[%s] Cannot open the device to hand it back", name.c_str());
        return;
    }

    HIDLampArrayController controller(dev, info->path);

    if(controller.GetLampCount() > 0)
    {
        controller.SetLampArrayControlReport(true);
    }
}

REGISTER_HID_RELEASER(DetectHIDLampArrayControllers, ReleaseHIDLampArray);
