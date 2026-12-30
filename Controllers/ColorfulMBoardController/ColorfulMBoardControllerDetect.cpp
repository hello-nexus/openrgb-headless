/*---------------------------------------------------------*\
| ColorfulMBoardControllerDetect.cpp                        |
|                                                           |
|   Detector for the ARGB headers of the Colorful MBoard    |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <hidapi.h>
#include "DetectionManager.h"
#include "RGBController_ColorfulMBoardStream.h"

/*---------------------------------------------------------*\
| Interface 1 carries the vendor stream. The board's        |
| LampArray interface is never opened.                      |
\*---------------------------------------------------------*/
DetectedControllers DetectColorfulARGB(hid_device_info* info, const std::string& /*name*/)
{
    DetectedControllers detected_controllers;
    hid_device*         dev = hid_open_path(info->path);

    if(dev)
    {
        ColorfulMBoardStreamController* controller = new ColorfulMBoardStreamController(dev, info);

        if(controller->Check())
        {
            detected_controllers.push_back(new RGBController_ColorfulMBoardStream(controller));
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

REGISTER_HID_DETECTOR_IPU("Colorful ARGB", DetectColorfulARGB, 0x2F4C, 0x1013, 1, 0xFF01, 0x01);
