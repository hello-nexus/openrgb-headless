/*---------------------------------------------------------*\
| RoyuanKeyboardControllerDetect.cpp                        |
|                                                           |
|   Detector for ROYUAN-based keyboard lighting controllers |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <cwchar>
#include <hidapi.h>
#include "DetectionManager.h"
#include "EpomakerController.h"
#include "LogManager.h"
#include "RGBController_AkkoKeyboard.h"
#include "RGBController_EpomakerController.h"
#include "RGBController_SkyloongGK68HEPro.h"
#include "RoyuanKeyboardController.h"
#include "StringUtils.h"

#define ROYUAN_KEYBOARD_VID                         0x3151

#define ROYUAN_AKKO_B_SERIES_PID                    0x4003
#define ROYUAN_EPOMAKER_TH80_PRO_USB_PID            0x4010
#define ROYUAN_EPOMAKER_TH80_PRO_DONGLE_PID         0x4011
#define ROYUAN_ATTACKSHARK_K86_USB_PID              0x4015
#define ROYUAN_SKYLOONG_GK68HE_PRO_PID              0x5029
#define ROYUAN_VGN_NEON75HE_PID                     0x502D

static bool IsDukharoVN66(const wchar_t* product)
{
    return((product != nullptr) && ((wcsstr(product, L"Dukharo") != nullptr) || (wcsstr(product, L"VN66") != nullptr)));
}

DetectedControllers DetectRoyuanAkkoKeyboardControllers(hid_device_info* info, const std::string&)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        bool vn66 = IsDukharoVN66(info->product_string);

        if(!vn66 && (info->product_string == nullptr))
        {
            wchar_t prod_str[256] = { 0 };

            vn66 = (hid_get_product_string(dev, prod_str, 256) == 0) && IsDukharoVN66(prod_str);
        }

        /*-----------------------------------------------------*\
        | Both detectors match PID 4003: the VN66 is driven on  |
        | its vendor interface 1, every other board on          |
        | interface 0, so each keyboard is opened once          |
        \*-----------------------------------------------------*/
        if(info->interface_number != (vn66 ? 1 : 0))
        {
            hid_close(dev);
            return(detected_controllers);
        }

        RoyuanKeyboardProfile profile = vn66 ? RoyuanKeyboardProfile::DukharoVN66() : RoyuanKeyboardProfile::AkkoBSeries();

        RoyuanKeyboardController* controller = new RoyuanKeyboardController(dev, info->path, profile);

        if(controller->IsValid())
        {
            detected_controllers.push_back(new RGBController_AkkoKeyboard(controller));
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

DetectedControllers DetectRoyuanGK68HEProKeyboardControllers(hid_device_info* info, const std::string&)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        RoyuanKeyboardController* controller = new RoyuanKeyboardController(dev, info->path, RoyuanKeyboardProfile::GK68HEPro());

        if(controller->IsValid())
        {
            detected_controllers.push_back(new RGBController_SkyloongGK68HEPro(controller));
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

DetectedControllers DetectRoyuanVGNNeon75HEKeyboardControllers(hid_device_info* info, const std::string&)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        RoyuanKeyboardController* controller = new RoyuanKeyboardController(dev, info->path, RoyuanKeyboardProfile::GK68HEPro());

        if(controller->IsValid())
        {
            detected_controllers.push_back(new RGBController_SkyloongGK68HEPro(controller, &vgn_neon75he_layout));
        }
        else
        {
            delete controller;
        }
    }

    return(detected_controllers);
}

DetectedControllers DetectRoyuanLegacyKeyboardControllers(hid_device_info* info, const std::string&)
{
    DetectedControllers detected_controllers;
    hid_device*         dev;

    dev = hid_open_path(info->path);

    if(dev)
    {
        EpomakerController*               controller     = new EpomakerController(dev, info->path);
        RGBController_EpomakerController* rgb_controller = new RGBController_EpomakerController(controller);

        detected_controllers.push_back(rgb_controller);
    }

    return(detected_controllers);
}

/*---------------------------------------------------------*\
| 3151:4015 is shared by the Attack Shark K86 and the Akko  |
| 5075B Plus. The K86 detector skips the other board by its |
| product string, before opening it. No product string      |
| means a K86 as before                                     |
\*---------------------------------------------------------*/
DetectedControllers DetectRoyuanK86KeyboardControllers(hid_device_info* info, const std::string& name)
{
    if(info->product_string != nullptr && wcsstr(info->product_string, L"Akko") != nullptr)
    {
        LOG_WARNING("[ROYUAN]: Not controlling %s (3151:4015), it is not an Attack Shark K86", StringUtils::wstring_to_string(info->product_string).c_str());
        return(DetectedControllers());
    }

    return(DetectRoyuanLegacyKeyboardControllers(info, name));
}

REGISTER_HID_DETECTOR_I("Akko 3068B Plus / PC75B Plus",              DetectRoyuanAkkoKeyboardControllers,    ROYUAN_KEYBOARD_VID, ROYUAN_AKKO_B_SERIES_PID,              0);
REGISTER_HID_DETECTOR_IP("Akko 3068B Plus / Dukharo VN66 (Vendor)", DetectRoyuanAkkoKeyboardControllers,    ROYUAN_KEYBOARD_VID, ROYUAN_AKKO_B_SERIES_PID,              1, 0xFFFF);
REGISTER_HID_DETECTOR_I("Skyloong GK68HE Pro",              DetectRoyuanGK68HEProKeyboardControllers, ROYUAN_KEYBOARD_VID, ROYUAN_SKYLOONG_GK68HE_PRO_PID,      2);
REGISTER_HID_DETECTOR_I("VGN Neon 75 HE",                  DetectRoyuanVGNNeon75HEKeyboardControllers, ROYUAN_KEYBOARD_VID, ROYUAN_VGN_NEON75HE_PID,           2);
REGISTER_HID_DETECTOR_I("Epomaker TH80 Pro (USB Cable)",    DetectRoyuanLegacyKeyboardControllers,  ROYUAN_KEYBOARD_VID, ROYUAN_EPOMAKER_TH80_PRO_USB_PID,      2);
REGISTER_HID_DETECTOR_I("Epomaker TH80 Pro (USB Dongle)",   DetectRoyuanLegacyKeyboardControllers,  ROYUAN_KEYBOARD_VID, ROYUAN_EPOMAKER_TH80_PRO_DONGLE_PID,   2);
REGISTER_HID_DETECTOR_I("Attack Shark K86 (USB Cable)",     DetectRoyuanK86KeyboardControllers,     ROYUAN_KEYBOARD_VID, ROYUAN_ATTACKSHARK_K86_USB_PID,        2);
