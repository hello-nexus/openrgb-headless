/*---------------------------------------------------------*\
| DetectionManager.cpp                                      |
|                                                           |
|   OpenRGB Detection Manager handles detecting supported   |
|   devices and initializing their RGBControllers           |
|                                                           |
|   Adam Honse <calcprogrammer1@gmail.com>      08 Jan 2026 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <set>
#include <system_error>
#include <thread>
#include "DetectionManager.h"
#include "ExitRelease.h"
#include "JsonUtils.h"
#include "LogManager.h"
#include "pci_ids.h"
#include "ProfileManager.h"
#include "ResourceManager.h"
#include "SettingsManager.h"
#include "StringUtils.h"

#ifdef __linux__
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <hidapi_darwin.h>
#endif

using namespace std::chrono_literals;

/*---------------------------------------------------------*\
| DetectionManager name for log entries                     |
\*---------------------------------------------------------*/
const char* DETECTIONMANAGER = "DetectionManager";

/*---------------------------------------------------------*\
| Upper bound for WaitForDetection(), in milliseconds       |
\*---------------------------------------------------------*/
#define DETECTION_WAIT_TIMEOUT_MS   60000

/*---------------------------------------------------------*\
| Warning Dialog Strings                                    |
\*---------------------------------------------------------*/
#ifdef _WIN32
static const char* I2C_ERR_WIN =   QT_TRANSLATE_NOOP("DetectionManager",
                                                     "<h2>Warning:</h2>"
                                                     "<p>One or more I2C/SMBus interfaces failed to initialize.</p>"
                                                     "<p>Depending on which interfaces failed to initialize, some RGB DRAM modules, some motherboards' onboard RGB lighting, and RGB graphics cards may not be available in OpenRGB.</p>"
                                                     "<p>On Windows, this is usually caused by a failure to load the PawnIO driver.</p>"
                                                     "<p>For OpenRGB to access these devices, you must install PawnIO from <a href='https://pawnio.eu/'>https://pawnio.eu</a> and run OpenRGB as administrator or as a system service.</p>"
                                                     "<p>If you are not using any of the devices listed above, you can safely ignore this message.</p>");
#endif
#ifdef __linux__
static const char* I2C_ERR_LINUX = QT_TRANSLATE_NOOP("DetectionManager",
                                                     "<h2>Warning:</h2>"
                                                     "<p>One or more I2C/SMBus interfaces failed to initialize.</p>"
                                                     "<p>Depending on which interfaces failed to initialize, some RGB DRAM modules, some motherboards' onboard RGB lighting, and RGB graphics cards may not be available in OpenRGB.</p>"
                                                     "<p>On Linux, this is usually because the i2c-dev module is not loaded.</p>"
                                                     "<p>For OpenRGB to access these devices, you must load the i2c-dev module along with the correct I2C driver module for your motherboard. "
                                                     "This is usually i2c-piix4 for AMD systems and i2c-i801 for Intel systems.</p>"
                                                     "<p>If you are not using any of the devices listed above, you can safely ignore this message.</p>");
#endif

#ifdef __linux__
static const char* UDEV_MISSING =  QT_TRANSLATE_NOOP("DetectionManager",
                                                     "<h2>Warning:</h2>"
                                                     "<p>The OpenRGB udev rules are not installed.</p>"
                                                     "<p>Most devices will not be available unless running OpenRGB as as a system service or as root.</p>"
                                                     "<p>If using AppImage, Flatpak, or self-compiled versions of OpenRGB you must install the udev rules manually</p>"
                                                     "<p>See <a href='https://openrgb.org/udev'>https://openrgb.org/udev</a> to install the udev rules manually</p>");
static const char* UDEV_MUTLI =    QT_TRANSLATE_NOOP("DetectionManager",
                                                     "<h2>Warning:</h2>"
                                                     "<p>Multiple OpenRGB udev rules are installed.</p>"
                                                     "<p>The udev rules file 60-openrgb.rules is installed in both /etc/udev/rules.d and /usr/lib/udev/rules.d.</p>"
                                                     "<p>Multiple udev rules files can conflict, it is recommended to remove one of them.</p>");
#endif

/*---------------------------------------------------------*\
| Default hidapi wrappter that just uses default hidapi     |
\*---------------------------------------------------------*/
const hidapi_wrapper default_hidapi_wrapper =
{
    NULL,
    (hidapi_wrapper_send_feature_report)            hid_send_feature_report,
    (hidapi_wrapper_get_feature_report)             hid_get_feature_report,
    (hidapi_wrapper_write)                          hid_write,
    (hidapi_wrapper_get_input_report)               hid_get_input_report,
    (hidapi_wrapper_get_serial_number_string)       hid_get_serial_number_string,
    (hidapi_wrapper_open_path)                      hid_open_path,
    (hidapi_wrapper_enumerate)                      hid_enumerate,
    (hidapi_wrapper_free_enumeration)               hid_free_enumeration,
    (hidapi_wrapper_close)                          hid_close,
    (hidapi_wrapper_error)                          hid_error,
#if(HID_HOTPLUG_ENABLED)
    (hidapi_wrapper_hotplug_register_callback)      hid_hotplug_register_callback,
    (hidapi_wrapper_hotplug_deregister_callback)    hid_hotplug_deregister_callback,
#endif
};

/*---------------------------------------------------------*\
| BasicHIDBlock Implementation                              |
\*---------------------------------------------------------*/
bool BasicHIDBlock::compare(hid_device_info* info)
{
    return(((vid        == HID_VID_ANY)
         || (vid == info->vendor_id))
        && ((pid        == HID_PID_ANY)
         || (pid == info->product_id))
        && ((usage_page == HID_USAGE_PAGE_ANY)
         || (usage_page == info->usage_page))
        && ((usage      == HID_USAGE_ANY)
         || (usage      == info->usage))
        && ((interface  == HID_INTERFACE_ANY)
         || (interface  == info->interface_number))
        && ((bus        == HID_BUS_ANY)
         || (bus        == (int)info->bus_type))
        );
}

bool BasicHIDBlock::matching_id(hid_device_info* info)
{
    return(((vid == info->vendor_id))
        && ((pid == info->product_id) || (pid == HID_PID_ANY)));
}

/*---------------------------------------------------------*\
| DetectionManager Global Instance Pointer                  |
\*---------------------------------------------------------*/
DetectionManager* DetectionManager::instance;

DetectionManager::DetectionManager()
{
    /*-----------------------------------------------------*\
    | Initialize global instance pointer the when created   |
    | There should only ever be one instance of             |
    | DetectionManager                                      |
    \*-----------------------------------------------------*/
    if(!instance)
    {
        instance = this;
    }
    /*-----------------------------------------------------*\
    | If, for whatever reason, DetectionManager already     |
    | exists, delete this instance as only one should exist |
    \*-----------------------------------------------------*/
    else
    {
        delete this;
        return;
    }

    /*-----------------------------------------------------*\
    | Initialize variables                                  |
    \*-----------------------------------------------------*/
    detection_in_progress           = false;
    detection_percent               = 100;
    detection_percent_denominator   = 0;
    detection_string                = "";
    dynamic_detectors_processed     = false;
    initial_detection               = true;
    held_devices_loaded             = false;
    registration_count              = 0;

#ifdef __linux__
#ifdef __GLIBC__
    hidapi_libusb_handle            = nullptr;
#endif
#endif

    /*-----------------------------------------------------*\
    | Start the background thread                           |
    \*-----------------------------------------------------*/
    background_thread_running       = true;
    BackgroundThread                = new std::thread(&DetectionManager::BackgroundThreadFunction, this);
}

DetectionManager::~DetectionManager()
{
    /*-----------------------------------------------------*\
    | Exit HID in background thread                         |
    \*-----------------------------------------------------*/
    RunInBackgroundThread(std::bind(&DetectionManager::BackgroundHIDExit, this));

    /*-----------------------------------------------------*\
    | Mark the background detection thread as not running   |
    | and then wake it up so it knows that it has to stop   |
    \*-----------------------------------------------------*/
    background_thread_running = false;
    BackgroundThreadScheduledFunctionStart.notify_one();

    /*-----------------------------------------------------*\
    | Stop the background thread                            |
    \*-----------------------------------------------------*/
    if(BackgroundThread)
    {
        BackgroundThread->join();
        delete BackgroundThread;
        BackgroundThread = nullptr;
    }
}

/*---------------------------------------------------------*\
| DetectionManager Global Instance Accessor                 |
\*---------------------------------------------------------*/
DetectionManager* DetectionManager::get()
{
    /*-----------------------------------------------------*\
    | If DetectionManager does not exist yet, create it     |
    \*-----------------------------------------------------*/
    if(!instance)
    {
        instance = new DetectionManager();
    }

    return instance;
}

/*---------------------------------------------------------*\
| Functions to access device lists                          |
\*---------------------------------------------------------*/
std::vector<i2c_smbus_interface*>& DetectionManager::GetI2CBuses()
{
    return(i2c_buses);
}

void DetectionManager::Cleanup()
{
    LOG_INFO("[%s] Cleaning up detected devices", DETECTIONMANAGER);

    ProcessPreDetectionHooks();
    ProcessCleanup();
}

std::vector<RGBController*>& DetectionManager::GetRGBControllers()
{
    /*-----------------------------------------------------*\
    | Caller must hold the list lock (LockRGBControllers)   |
    | while iterating; registration runs on other threads   |
    \*-----------------------------------------------------*/
    return(rgb_controllers);
}

void DetectionManager::LockRGBControllers()
{
    RGBControllersMutex.lock();
}

void DetectionManager::UnlockRGBControllers()
{
    RGBControllersMutex.unlock();
}

/*---------------------------------------------------------*\
| I2C Bus Detector Registration Function                    |
\*---------------------------------------------------------*/
void DetectionManager::RegisterI2CBusDetector(I2CBusDetectorFunction detector)
{
    i2c_bus_detectors.push_back(detector);
}

/*---------------------------------------------------------*\
| RGBController Detector Registration Functions             |
\*---------------------------------------------------------*/
void DetectionManager::RegisterDeviceDetector(std::string name, DeviceDetectorFunction detector, bool enabled_by_default)
{
    device_detector_strings.push_back(name);
    device_detectors.push_back(detector);
    device_detector_default_enabled.push_back(enabled_by_default);
}

void DetectionManager::RegisterDynamicDetector(std::string name, DynamicDetectorFunction detector)
{
    dynamic_detector_strings.push_back(name);
    dynamic_detectors.push_back(detector);
}

void DetectionManager::RegisterHIDDeviceDetector(std::string name, HIDDeviceDetectorFunction  detector, int vid, int pid, int interface, int usage_page, int usage, bool enabled_by_default, int bus)
{
    HIDDeviceDetectorBlock block;

    block.name                  = name;
    block.vid                   = vid;
    block.pid                   = pid;
    block.function              = detector;
    block.interface             = interface;
    block.usage_page            = usage_page;
    block.usage                 = usage;
    block.bus                   = bus;
    block.enabled_by_default    = enabled_by_default;

    if(block.vid == HID_VID_ANY && block.pid == HID_PID_ANY)
    {
        hid_generic_detectors.push_back(block);
    }
    else
    {
        hid_specific_detectors.push_back(block);
    }
}

void DetectionManager::RegisterHIDWrappedDeviceDetector(std::string name, HIDWrappedDeviceDetectorFunction  detector, int vid, int pid, int interface, int usage_page, int usage, bool enabled_by_default, int bus)
{
    HIDWrappedDeviceDetectorBlock block;

    block.name                  = name;
    block.vid                   = vid;
    block.pid                   = pid;
    block.function              = detector;
    block.interface             = interface;
    block.usage_page            = usage_page;
    block.usage                 = usage;
    block.bus                   = bus;
    block.enabled_by_default    = enabled_by_default;

    if(block.vid == HID_VID_ANY && block.pid == HID_PID_ANY)
    {
        hid_wrapped_generic_detectors.push_back(block);
    }
    else
    {
        hid_wrapped_specific_detectors.push_back(block);
    }
}

void DetectionManager::RegisterI2CDeviceDetector(std::string name, I2CDeviceDetectorFunction detector, bool enabled_by_default)
{
    i2c_device_detector_strings.push_back(name);
    i2c_device_detectors.push_back(detector);
    i2c_device_detector_default_enabled.push_back(enabled_by_default);
}

void DetectionManager::RegisterI2CDRAMDeviceDetector(std::string name, I2CDRAMDeviceDetectorFunction detector, uint16_t jedec_id, uint8_t dram_type, bool enabled_by_default)
{
    I2CDRAMDeviceDetectorBlock block;

    block.name                  = name;
    block.function              = detector;
    block.jedec_id              = jedec_id;
    block.dram_type             = dram_type;
    block.enabled_by_default    = enabled_by_default;

    i2c_dram_device_detectors.push_back(block);
}

void DetectionManager::RegisterI2CPCIDeviceDetector(std::string name, I2CPCIDeviceDetectorFunction detector, uint16_t ven_id, uint16_t dev_id, uint16_t subven_id, uint16_t subdev_id, uint8_t i2c_addr, bool enabled_by_default)
{
    I2CPCIDeviceDetectorBlock block;

    block.name                  = name;
    block.function              = detector;
    block.ven_id                = ven_id;
    block.dev_id                = dev_id;
    block.subven_id             = subven_id;
    block.subdev_id             = subdev_id;
    block.i2c_addr              = i2c_addr;
    block.enabled_by_default    = enabled_by_default;

    i2c_pci_device_detectors.push_back(block);
}

void DetectionManager::RegisterUSBSerialDeviceDetector(std::string name, USBSerialDeviceDetectorFunction detector, int vid, int pid, bool enabled_by_default)
{
    USBSerialDeviceDetectorBlock block;

    block.name                  = name;
    block.function              = detector;
    block.vid                   = vid;
    block.pid                   = pid;
    block.enabled_by_default    = enabled_by_default;

    usb_serial_detectors.push_back(block);
}

/*---------------------------------------------------------*\
| Pre-Detection Hook Function Registration Function         |
\*---------------------------------------------------------*/
void DetectionManager::RegisterPreDetectionHook(PreDetectionHookFunction hook)
{
    pre_detection_hooks.push_back(hook);
}

/*---------------------------------------------------------*\
| HID Device Releaser Registration Function                 |
\*---------------------------------------------------------*/
void DetectionManager::RegisterHIDDeviceReleaser(HIDDeviceDetectorPointer detector, HIDDeviceReleaseFunction releaser)
{
    hid_device_releasers.push_back(std::make_pair(detector, releaser));
}

void DetectionManager::RegisterExitReleaseHook(ExitReleaseHookFunction hook)
{
    std::lock_guard<std::mutex> hooks_lock(ExitReleaseHooksMutex);

    exit_release_hooks.push_back(hook);
}

#ifdef __linux__
/*---------------------------------------------------------*\
| Custom Udev Rules Registration Function                   |
\*---------------------------------------------------------*/
void DetectionManager::RegisterCustomUdevRule(std::string name, std::string rule)
{
    CustomUdevRuleBlock block;

    block.name = name;
    block.rule = rule;

    custom_udev_rules.push_back(block);
}
#endif

/*---------------------------------------------------------*\
| Detection Callback Registration Functions                 |
\*---------------------------------------------------------*/
void DetectionManager::RegisterDetectionCallback(DetectionCallback new_callback, void * new_callback_arg)
{
    DetectionCallbackMutex.lock();

    for(std::size_t idx = 0; idx < DetectionCallbacks.size(); idx++)
    {
        if(DetectionCallbacks[idx] == new_callback && DetectionCallbackArgs[idx] == new_callback_arg)
        {
            DetectionCallbackMutex.unlock();

            LOG_TRACE("[%s] Tried to register an already registered detection callback, skipping.  Total callbacks registered: %d", DETECTIONMANAGER, DetectionCallbacks.size());

            return;
        }
    }

    DetectionCallbacks.push_back(new_callback);
    DetectionCallbackArgs.push_back(new_callback_arg);

    DetectionCallbackMutex.unlock();

    LOG_TRACE("[%s] Registered detection callback.  Total callbacks registered: %d", DETECTIONMANAGER, DetectionCallbacks.size());
}

void DetectionManager::UnregisterDetectionCallback(DetectionCallback callback, void *callback_arg)
{
    DetectionCallbackMutex.lock();

    for(std::size_t idx = 0; idx < DetectionCallbacks.size(); idx++)
    {
        if(DetectionCallbacks[idx] == callback && DetectionCallbackArgs[idx] == callback_arg)
        {
            DetectionCallbacks.erase(DetectionCallbacks.begin() + idx);
            DetectionCallbackArgs.erase(DetectionCallbackArgs.begin() + idx);
        }
    }

    DetectionCallbackMutex.unlock();

    LOG_TRACE("[%s] Unregistered detection callback.  Total callbacks registered: %d", DETECTIONMANAGER, DetectionCallbacks.size());
}

/*---------------------------------------------------------*\
| Functions for registering I2C buses from within detectors |
\*---------------------------------------------------------*/
void DetectionManager::RegisterI2CBus(i2c_smbus_interface *bus)
{
    LOG_INFO("[%s] Registering I2C interface: %s Device %04X:%04X Subsystem: %04X:%04X", DETECTIONMANAGER, bus->info.device_name, bus->info.pci_vendor, bus->info.pci_device, bus->info.pci_subsystem_vendor, bus->info.pci_subsystem_device);

    /*-----------------------------------------------------*\
    | Add the new bus to the list                           |
    \*-----------------------------------------------------*/
    i2c_buses.push_back(bus);

    /*-----------------------------------------------------*\
    | Signal I2C Bus List Update                            |
    \*-----------------------------------------------------*/
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_I2C_BUS_REGISTERED);
}

/*---------------------------------------------------------*\
| Functions for registering RGBControllers from within      |
| detectors                                                 |
\*---------------------------------------------------------*/
void DetectionManager::RegisterRGBController(RGBController *rgb_controller, const std::string& detection_path)
{
    /*-----------------------------------------------------*\
    | Once the exit release started, a controller built     |
    | late (a receiver watcher, a detector still running)   |
    | is deleted at once so its destructor hands the device |
    | back instead of taking it again                       |
    \*-----------------------------------------------------*/
    /*-----------------------------------------------------*\
    | releasing_for_exit is stored after releasing_all, so  |
    | it is read first: seeing it set guarantees the scope  |
    \*-----------------------------------------------------*/
    const bool exiting      = releasing_for_exit.load();
    const bool exiting_all  = releasing_all_for_exit.load();

    if(NexusShouldReleaseLateController(exiting, exiting_all, rgb_controller->ReleaseOnDrainExit()))
    {
        LOG_INFO("[%s] Releasing %s instead of registering it, the daemon is exiting", DETECTIONMANAGER, rgb_controller->GetName().c_str());

        std::string path = detection_path.empty() ? rgb_controller->detection_path : detection_path;

        delete rgb_controller;

        ForgetHeldDevice(path);
        return;
    }

    /*-----------------------------------------------------*\
    | A device the client released on its own is deleted at |
    | once, so its destructor hands it back to its firmware |
    | while the rest of its detector's devices stay. Its    |
    | held entry stays: other controllers may hold the same |
    | path, and a releaser reads the mode before it writes  |
    \*-----------------------------------------------------*/
    bool released;

    {
        std::lock_guard<std::mutex> released_lock(ReleasedDevicesMutex);

        released = (released_devices.count(NexusReleasedDeviceKey(rgb_controller->GetLocation(), rgb_controller->GetName(), rgb_controller->GetSerial())) > 0);
    }

    if(released)
    {
        LOG_INFO("[%s] Releasing %s at %s instead of registering it, the client released it from control", DETECTIONMANAGER, rgb_controller->GetName().c_str(), rgb_controller->GetLocation().c_str());

        delete rgb_controller;
        return;
    }

    registration_count++;

    LOG_INFO("[%s] Registering RGB controller %s", DETECTIONMANAGER, rgb_controller->GetName().c_str());

    /*-----------------------------------------------------*\
    | Late registrants (hotplug) pass their node path here; |
    | detector loops set it directly                        |
    \*-----------------------------------------------------*/
    if(!detection_path.empty())
    {
        rgb_controller->detection_path = detection_path;
    }

    /*-----------------------------------------------------*\
    | Detectors that register from inside their own body    |
    | never pass through TagDetector's return value, so     |
    | fall back to the detector being run                   |
    \*-----------------------------------------------------*/
    if(rgb_controller->detector_name.empty())
    {
        rgb_controller->detector_name = detection_string;
    }

    /*-----------------------------------------------------*\
    | Mark this controller as locally owned                 |
    \*-----------------------------------------------------*/
    rgb_controller->flags &= ~CONTROLLER_FLAG_REMOTE;
    rgb_controller->flags |= CONTROLLER_FLAG_LOCAL;

    /*-----------------------------------------------------*\
    | Load manual configuration for the new controller      |
    \*-----------------------------------------------------*/
    ResourceManager::get()->GetProfileManager()->LoadControllerConfiguration(rgb_controller);

    /*-----------------------------------------------------*\
    | Load active profile for the new controller            |
    \*-----------------------------------------------------*/
    ResourceManager::get()->GetProfileManager()->LoadControllerActiveProfile(rgb_controller);

    /*-----------------------------------------------------*\
    | Add the new controller to the list                    |
    \*-----------------------------------------------------*/
    RGBControllersMutex.lock();
    rgb_controllers.push_back(rgb_controller);
    RGBControllersMutex.unlock();

    /*-----------------------------------------------------*\
    | Signal Device List Update                             |
    \*-----------------------------------------------------*/
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_REGISTERED);
}

void DetectionManager::UnregisterRGBController(RGBController* rgb_controller)
{
    LOG_INFO("[%s] Unregistering RGB controller %s", DETECTIONMANAGER, rgb_controller->GetName().c_str());

    /*-----------------------------------------------------*\
    | Clear callbacks from the controller before removal    |
    \*-----------------------------------------------------*/
    rgb_controller->ClearCallbacks();

    /*-----------------------------------------------------*\
    | Find the controller to remove and remove it from the  |
    | master list                                           |
    \*-----------------------------------------------------*/
    RGBControllersMutex.lock();

    std::vector<RGBController*>::iterator rgb_it = std::find(rgb_controllers.begin(), rgb_controllers.end(), rgb_controller);

    if(rgb_it != rgb_controllers.end())
    {
        rgb_controllers.erase(rgb_it);
    }

    RGBControllersMutex.unlock();

    /*-----------------------------------------------------*\
    | Signal Device List Update                             |
    \*-----------------------------------------------------*/
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_UNREGISTERED);
}

/*---------------------------------------------------------*\
| Detection state functions                                 |
\*---------------------------------------------------------*/
void DetectionManager::AbortDetection()
{
    LOG_INFO("[%s] Detection abort requested", DETECTIONMANAGER);

    detection_in_progress   = false;
    detection_percent       = 100;
    detection_string        = "Stopping";
}

void DetectionManager::BeginDetection()
{
    /*-----------------------------------------------------*\
    | Perform pre-detection setup                           |
    \*-----------------------------------------------------*/
    bool detection_ready = ProcessPreDetection();

    /*-----------------------------------------------------*\
    | Run DetectDevices function in background thread if    |
    | ready to run detection                                |
    \*-----------------------------------------------------*/
    if(detection_ready)
    {
        /*-------------------------------------------------*\
        | Flag detection as in progress here rather than in |
        | the background thread.  WaitForDetection() must   |
        | not be able to return between this call and the   |
        | thread actually starting, or a caller that only   |
        | wants the finished device list, such as the CLI,  |
        | gets an empty one.                                |
        \*-------------------------------------------------*/
        detection_in_progress = true;

        RunInBackgroundThread(std::bind(&DetectionManager::BackgroundDetectDevices, this));
    }
}

unsigned int DetectionManager::GetDetectionPercent()
{
    return(detection_percent.load());
}

std::string DetectionManager::GetDetectionString()
{
    return(detection_string);
}

void DetectionManager::WaitForDetection()
{
    /*-----------------------------------------------------*\
    | Taking the mutex is not enough on its own: detection  |
    | runs in a background thread and there is a window     |
    | between BeginDetection() and that thread taking the   |
    | mutex where it would be free.  Wait for the in        |
    | progress flag to clear first, then take the mutex to  |
    | make sure the detection thread is done.               |
    \*-----------------------------------------------------*/
    /*-----------------------------------------------------*\
    | Bounded, so that a detection that never starts cannot |
    | hang the caller forever: waiting too long is a bug,   |
    | but blocking startup indefinitely would be worse      |
    \*-----------------------------------------------------*/
    unsigned int waited_ms = 0;

    while(detection_in_progress.load() && waited_ms < DETECTION_WAIT_TIMEOUT_MS)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        waited_ms += 10;
    }

    if(detection_in_progress.load())
    {
        LOG_WARNING("[%s] Gave up waiting for detection after %u ms", DETECTIONMANAGER, waited_ms);
    }

    DetectDevicesMutex.lock();
    DetectDevicesMutex.unlock();
}

struct DetectorDumpEntry
{
    std::string kind;
    std::string name;
    int         ids[6];
    bool        enabled_by_default;
    std::string json_line;
};

static bool CompareDetectorDumpEntry(const DetectorDumpEntry& a, const DetectorDumpEntry& b)
{
    if(a.kind != b.kind)
    {
        return(a.kind < b.kind);
    }
    if(a.name != b.name)
    {
        return(a.name < b.name);
    }
    for(int idx = 0; idx < 6; idx++)
    {
        if(a.ids[idx] != b.ids[idx])
        {
            return(a.ids[idx] < b.ids[idx]);
        }
    }
    if(a.enabled_by_default != b.enabled_by_default)
    {
        return(a.enabled_by_default < b.enabled_by_default);
    }
    return(a.json_line < b.json_line);
}

static void AppendHIDDumpEntries(std::vector<DetectorDumpEntry>& entries, const char* kind, const BasicHIDBlock& block)
{
    json obj;
    obj["kind"]                 = kind;
    obj["name"]                 = block.name;
    obj["vid"]                  = block.vid;
    obj["pid"]                  = block.pid;
    obj["interface"]            = block.interface;
    obj["usage_page"]           = block.usage_page;
    obj["usage"]                = block.usage;
    obj["bus"]                  = block.bus;
    obj["enabled_by_default"]   = block.enabled_by_default;

    DetectorDumpEntry entry;
    entry.kind                  = kind;
    entry.name                  = block.name;
    entry.ids[0]                = block.vid;
    entry.ids[1]                = block.pid;
    entry.ids[2]                = block.interface;
    entry.ids[3]                = block.usage_page;
    entry.ids[4]                = block.usage;
    entry.ids[5]                = block.bus;
    entry.enabled_by_default    = block.enabled_by_default;
    entry.json_line             = obj.dump();
    entries.push_back(entry);
}

void DetectionManager::DumpDetectors()
{
    std::vector<DetectorDumpEntry> entries;

    for(std::size_t idx = 0; idx < hid_specific_detectors.size(); idx++)
    {
        AppendHIDDumpEntries(entries, "hid", hid_specific_detectors[idx]);
    }

    for(std::size_t idx = 0; idx < hid_generic_detectors.size(); idx++)
    {
        AppendHIDDumpEntries(entries, "hid", hid_generic_detectors[idx]);
    }

    for(std::size_t idx = 0; idx < hid_wrapped_specific_detectors.size(); idx++)
    {
        AppendHIDDumpEntries(entries, "hid_wrapped", hid_wrapped_specific_detectors[idx]);
    }

    for(std::size_t idx = 0; idx < hid_wrapped_generic_detectors.size(); idx++)
    {
        AppendHIDDumpEntries(entries, "hid_wrapped", hid_wrapped_generic_detectors[idx]);
    }

    for(std::size_t idx = 0; idx < i2c_pci_device_detectors.size(); idx++)
    {
        const I2CPCIDeviceDetectorBlock& block = i2c_pci_device_detectors[idx];

        json obj;
        obj["kind"]                 = "i2c_pci";
        obj["name"]                 = block.name;
        obj["ven_id"]               = (int)block.ven_id;
        obj["dev_id"]               = (int)block.dev_id;
        obj["subven_id"]            = (int)block.subven_id;
        obj["subdev_id"]            = (int)block.subdev_id;
        obj["i2c_addr"]             = (int)block.i2c_addr;
        obj["enabled_by_default"]   = block.enabled_by_default;

        DetectorDumpEntry entry;
        entry.kind                  = "i2c_pci";
        entry.name                  = block.name;
        entry.ids[0]                = (int)block.ven_id;
        entry.ids[1]                = (int)block.dev_id;
        entry.ids[2]                = (int)block.subven_id;
        entry.ids[3]                = (int)block.subdev_id;
        entry.ids[4]                = (int)block.i2c_addr;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = block.enabled_by_default;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    for(std::size_t idx = 0; idx < i2c_dram_device_detectors.size(); idx++)
    {
        const I2CDRAMDeviceDetectorBlock& block = i2c_dram_device_detectors[idx];

        json obj;
        obj["kind"]                 = "i2c_dram";
        obj["name"]                 = block.name;
        obj["jedec_id"]             = (int)block.jedec_id;
        obj["dram_type"]            = (int)block.dram_type;
        obj["enabled_by_default"]   = block.enabled_by_default;

        DetectorDumpEntry entry;
        entry.kind                  = "i2c_dram";
        entry.name                  = block.name;
        entry.ids[0]                = (int)block.jedec_id;
        entry.ids[1]                = (int)block.dram_type;
        entry.ids[2]                = 0;
        entry.ids[3]                = 0;
        entry.ids[4]                = 0;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = block.enabled_by_default;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    for(std::size_t idx = 0; idx < i2c_device_detector_strings.size(); idx++)
    {
        bool enabled                = (idx < i2c_device_detector_default_enabled.size()) ? i2c_device_detector_default_enabled[idx] : true;

        json obj;
        obj["kind"]                 = "i2c";
        obj["name"]                 = i2c_device_detector_strings[idx];
        obj["enabled_by_default"]   = enabled;

        DetectorDumpEntry entry;
        entry.kind                  = "i2c";
        entry.name                  = i2c_device_detector_strings[idx];
        entry.ids[0]                = 0;
        entry.ids[1]                = 0;
        entry.ids[2]                = 0;
        entry.ids[3]                = 0;
        entry.ids[4]                = 0;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = enabled;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    for(std::size_t idx = 0; idx < usb_serial_detectors.size(); idx++)
    {
        const USBSerialDeviceDetectorBlock& block = usb_serial_detectors[idx];

        json obj;
        obj["kind"]                 = "usb_serial";
        obj["name"]                 = block.name;
        obj["vid"]                  = (int)block.vid;
        obj["pid"]                  = (int)block.pid;
        obj["enabled_by_default"]   = block.enabled_by_default;

        DetectorDumpEntry entry;
        entry.kind                  = "usb_serial";
        entry.name                  = block.name;
        entry.ids[0]                = (int)block.vid;
        entry.ids[1]                = (int)block.pid;
        entry.ids[2]                = 0;
        entry.ids[3]                = 0;
        entry.ids[4]                = 0;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = block.enabled_by_default;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    for(std::size_t idx = 0; idx < device_detector_strings.size(); idx++)
    {
        bool enabled                = (idx < device_detector_default_enabled.size()) ? device_detector_default_enabled[idx] : true;

        json obj;
        obj["kind"]                 = "generic";
        obj["name"]                 = device_detector_strings[idx];
        obj["enabled_by_default"]   = enabled;

        DetectorDumpEntry entry;
        entry.kind                  = "generic";
        entry.name                  = device_detector_strings[idx];
        entry.ids[0]                = 0;
        entry.ids[1]                = 0;
        entry.ids[2]                = 0;
        entry.ids[3]                = 0;
        entry.ids[4]                = 0;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = enabled;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    for(std::size_t idx = 0; idx < dynamic_detector_strings.size(); idx++)
    {
        json obj;
        obj["kind"]                 = "dynamic";
        obj["name"]                 = dynamic_detector_strings[idx];

        DetectorDumpEntry entry;
        entry.kind                  = "dynamic";
        entry.name                  = dynamic_detector_strings[idx];
        entry.ids[0]                = 0;
        entry.ids[1]                = 0;
        entry.ids[2]                = 0;
        entry.ids[3]                = 0;
        entry.ids[4]                = 0;
        entry.ids[5]                = 0;
        entry.enabled_by_default    = true;
        entry.json_line             = obj.dump();
        entries.push_back(entry);
    }

    std::sort(entries.begin(), entries.end(), CompareDetectorDumpEntry);

    for(std::size_t idx = 0; idx < entries.size(); idx++)
    {
        fputs(entries[idx].json_line.c_str(), stdout);
        fputc('\n', stdout);
    }

    fflush(stdout);
}

/*---------------------------------------------------------*\
| DetectionManager Background Thread Functions              |
\*---------------------------------------------------------*/
void DetectionManager::BackgroundThreadFunction()
{
    /*-----------------------------------------------------*\
    | The background thread that runs scheduled coroutines  |
    | when applicable                                       |
    | Stays asleep if nothing is scheduled                  |
    | NOTE: this thread owns the HIDAPI library internal    |
    | objects on MacOS                                      |
    | hid_init and hid_exit may not be called outside of    |
    | this thread.  Calling hid_exit outside of this thread |
    | WILL cause an immediate CRASH on MacOS.               |
    | BackgroundThreadStateMutex will be UNLOCKED as long   |
    | as the thread is suspended.  It locks automatically   |
    | when any coroutine is running.  However, it seems to  |
    | be necessary to be separate from the                  |
    | DeviceDetectionMutex, even though their states are    |
    | nearly identical.                                     |
    \*-----------------------------------------------------*/
    std::unique_lock lock(BackgroundThreadStateMutex);

    while(background_thread_running)
    {
        if(BackgroundThreadScheduledFunction)
        {
            std::function<void()> coroutine = nullptr;
            std::swap(BackgroundThreadScheduledFunction, coroutine);

            try
            {
                coroutine();
            }
            catch(std::exception& e)
            {
                LOG_ERROR("[%s] Unhandled exception in coroutine; e.what(): %s", DETECTIONMANAGER, e.what());
            }
            catch(...)
            {
                LOG_ERROR("[%s] Unhandled exception in coroutine", DETECTIONMANAGER);
            }
        }

        /*-------------------------------------------------*\
        | This line will cause the thread to suspend until  |
        | the condition variable is triggered               |
        | NOTE: it may be subject to "spurious wakeups"     |
        \*-------------------------------------------------*/
        BackgroundThreadScheduledFunctionStart.wait(lock);
    }
}

void DetectionManager::RunInBackgroundThread(std::function<void()> coroutine)
{
    if(std::this_thread::get_id() == BackgroundThread->get_id())
    {
        /*-------------------------------------------------*\
        | We are already in the background thread - don't   |
        | schedule the call, run it immediately             |
        \*-------------------------------------------------*/
        coroutine();
    }
    else
    {
        /*-------------------------------------------------*\
        | Lock the background thread state mutex and assign |
        | the new function to the background thread, then   |
        | trigger the background thread to start it         |
        \*-------------------------------------------------*/
        BackgroundThreadStateMutex.lock();

        if(BackgroundThreadScheduledFunction != nullptr)
        {
            LOG_WARNING("[%s] Detection coroutine: assigned a new coroutine when one was already scheduled - probably two rescan events sent at once", DETECTIONMANAGER);
        }

        BackgroundThreadScheduledFunction = coroutine;
        BackgroundThreadStateMutex.unlock();
        BackgroundThreadScheduledFunctionStart.notify_one();
    }
}

/*---------------------------------------------------------*\
| Functions that must be run in the background thread       |
\*---------------------------------------------------------*/
void DetectionManager::BackgroundDetectDevices()
{
    /*-----------------------------------------------------*\
    | Lock detection mutex                                  |
    \*-----------------------------------------------------*/
    DetectDevicesMutex.lock();

    /*-----------------------------------------------------*\
    | Set detection in progress flag                        |
    \*-----------------------------------------------------*/
    detection_in_progress = true;

    /*-----------------------------------------------------*\
    | Initialize local variables                            |
    \*-----------------------------------------------------*/
    hid_device_info*    current_hid_device;
    json                detector_settings;
    hid_device_info*    hid_devices                 = NULL;

    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|               Start device detection               |");
    LOG_INFO("------------------------------------------------------");

    /*-----------------------------------------------------*\
    | Start at 0% detection progress                        |
    \*-----------------------------------------------------*/
    detection_percent   = 0;
    detection_string    = "";

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    /*-----------------------------------------------------*\
    | Open device disable list and read in disabled         |
    | device strings                                        |
    \*-----------------------------------------------------*/
    detector_settings = ResourceManager::get()->GetSettingsManager()->GetSettings("Detectors");

    {
        std::lock_guard<std::mutex> released_lock(ReleasedDevicesMutex);

        released_devices = NexusReleasedDevices(detector_settings);
    }

    /*-----------------------------------------------------*\
    | Check HID safe mode setting                           |
    \*-----------------------------------------------------*/
    bool                hid_safe_mode               = JsonUtils::JsonGetBool(detector_settings, "hid_safe_mode");

    /*-----------------------------------------------------*\
    | Check initial detection delay setting                 |
    \*-----------------------------------------------------*/
    unsigned int        initial_detection_delay_ms  = JsonUtils::JsonGetInt(detector_settings, "initial_detection_delay_ms");

    /*-----------------------------------------------------*\
    | If configured, delay detection for the configured     |
    | time only on first detection                          |
    \*-----------------------------------------------------*/
    if(initial_detection)
    {
        if(initial_detection_delay_ms > 0)
        {
            detection_string = "Waiting for detection delay";
            SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

            LOG_INFO("[%s] Delaying detection for %d ms", DETECTIONMANAGER, initial_detection_delay_ms);
            std::this_thread::sleep_for(initial_detection_delay_ms * 1ms);
        }

        /*-------------------------------------------------*\
        | Also initialize HID on first detection, as this   |
        | must be called from the background thread         |
        \*-------------------------------------------------*/
        BackgroundHIDInit();

        initial_detection = false;
    }

    /*-----------------------------------------------------*\
    | Enumerate HID devices unless using HID safe mode      |
    \*-----------------------------------------------------*/
    if(!hid_safe_mode)
    {
        hid_devices = hid_enumerate(0, 0);
    }

    /*-----------------------------------------------------*\
    | Calculate the percentage denominator by adding the    |
    | number of I2C and miscellaneous detectors and the     |
    | number of enumerated HID devices                      |
    |                                                       |
    | Start by iterating through all HID devices in list to |
    | get a total count                                     |
    \*-----------------------------------------------------*/
    detection_percent_i2c_count         = (unsigned int)i2c_device_detectors.size();
    detection_percent_i2c_dram_count    = (unsigned int)i2c_dram_device_detectors.size();
    detection_percent_i2c_pci_count     = (unsigned int)i2c_pci_device_detectors.size();

    if(hid_safe_mode)
    {
        detection_percent_hid_count     = (unsigned int)hid_generic_detectors.size() + (unsigned int)hid_specific_detectors.size();
    }
    else
    {
        current_hid_device              = hid_devices;
        detection_percent_hid_count     = 0;

        while(current_hid_device)
        {
            detection_percent_hid_count++;

            current_hid_device          = current_hid_device->next;
        }
    }

    detection_percent_usb_serial_count  = (unsigned int)usb_serial_detectors.size();
    detection_percent_other_count       = (unsigned int)device_detectors.size();

    detection_percent_denominator       = detection_percent_i2c_count
                                        + detection_percent_i2c_dram_count
                                        + detection_percent_i2c_pci_count
                                        + detection_percent_other_count
                                        + detection_percent_hid_count
                                        + detection_percent_usb_serial_count;

    /*-----------------------------------------------------*\
    | Detect I2C interfaces                                 |
    \*-----------------------------------------------------*/
    BackgroundDetectI2CBuses();

    /*-----------------------------------------------------*\
    | Detect I2C devices                                    |
    \*-----------------------------------------------------*/
    BackgroundDetectI2CDevices(detector_settings);

    /*-----------------------------------------------------*\
    | Detect I2C DRAM devices                               |
    \*-----------------------------------------------------*/
    BackgroundDetectI2CDRAMDevices(detector_settings);

    /*-----------------------------------------------------*\
    | Detect I2C PCI devices                                |
    \*-----------------------------------------------------*/
    BackgroundDetectI2CPCIDevices(detector_settings);

    /*-----------------------------------------------------*\
    | Detect HID devices                                    |
    \*-----------------------------------------------------*/
    if(hid_safe_mode)
    {
        BackgroundDetectHIDDevicesSafe(detector_settings);
    }
    else
    {
#if(HID_HOTPLUG_ENABLED)
        StopHIDHotplug();
        StartHIDHotplug();
#else
        BackgroundDetectHIDDevices(hid_devices, detector_settings);
#endif
    }

    /*-----------------------------------------------------*\
    | Detect Wrapped HID devices (GLIBC Linux only)         |
    \*-----------------------------------------------------*/
#ifdef __linux__
#ifdef __GLIBC__
    BackgroundDetectHIDDevicesWrapped(hid_devices, detector_settings);
#endif
#endif

    /*-----------------------------------------------------*\
    | Detect USB Serial devices                             |
    \*-----------------------------------------------------*/
    BackgroundDetectUSBSerialDevices(detector_settings);

    /*-----------------------------------------------------*\
    | Detect other devices                                  |
    \*-----------------------------------------------------*/
    BackgroundDetectOtherDevices(detector_settings);

    /*-----------------------------------------------------*\
    | Signal that detection progress reached 100%           |
    \*-----------------------------------------------------*/
    detection_percent     = 100;
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    /*-----------------------------------------------------*\
    | Publish the device name -> detector name map before   |
    | announcing completion, so a client that reacts to the |
    | signal reads a map covering this run's devices        |
    \*-----------------------------------------------------*/
    WriteDetectorMap();

    /*-----------------------------------------------------*\
    | Signal that detection is complete                     |
    \*-----------------------------------------------------*/
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_COMPLETE);

    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|                Detection completed                 |");
    LOG_INFO("------------------------------------------------------");

    /*-----------------------------------------------------*\
    | Clear detection in progress flag                      |
    \*-----------------------------------------------------*/
    detection_in_progress = false;

    /*-----------------------------------------------------*\
    | Unlock detection mutex                                |
    \*-----------------------------------------------------*/
    DetectDevicesMutex.unlock();

#ifdef __linux__
    /*-----------------------------------------------------*\
    | Check if the udev rules exist                         |
    \*-----------------------------------------------------*/
    bool udev_not_exist     = false;
    bool udev_multiple      = false;

    /*-----------------------------------------------------*\
    | Track if rules exist in any /etc location             |
    | Note: Flatpak mounts this at /run/host/etc            |
    \*-----------------------------------------------------*/
    bool in_etc             = (access("/etc/udev/rules.d/60-openrgb.rules", F_OK) == 0) ||
                              (access("/run/host/etc/udev/rules.d/60-openrgb.rules", F_OK) == 0);

    /*-----------------------------------------------------*\
    | Track if rules exist in any /usr/lib location         |
    | Note: Flatpak mounts this at /run/host/usr            |
    \*-----------------------------------------------------*/
    bool in_usr_lib         = (access("/usr/lib/udev/rules.d/60-openrgb.rules", F_OK) == 0) ||
                              (access("/run/host/usr/lib/udev/rules.d/60-openrgb.rules", F_OK) == 0);

    /*-----------------------------------------------------*\
    | Evaluate final state flags                            |
    \*-----------------------------------------------------*/
    if(!in_etc && !in_usr_lib)
    {
        udev_not_exist  = true;
    }
    else if(in_etc && in_usr_lib)
    {
        udev_multiple   = true;
    }

    /*-----------------------------------------------------*\
    | If the udev rules file is not installed, show a       |
    | dialog                                                |
    \*-----------------------------------------------------*/
    if(udev_not_exist)
    {
        LOG_DIALOG("%s", UDEV_MISSING);

        udev_multiple       = false;
        i2c_interface_fail  = false;
    }

    /*-----------------------------------------------------*\
    | If multiple udev rules files are installed, show a    |
    | dialog                                                |
    \*-----------------------------------------------------*/
    if(udev_multiple)
    {
        LOG_DIALOG("%s", UDEV_MUTLI);

        i2c_interface_fail  = false;
    }

#endif

    /*-----------------------------------------------------*\
    | If any i2c interfaces failed to detect due to an      |
    | error condition, show a dialog                        |
    \*-----------------------------------------------------*/
    if(i2c_interface_fail)
    {
#ifdef _WIN32
        LOG_DIALOG("%s", I2C_ERR_WIN);
#endif
#ifdef __linux__
        LOG_DIALOG("%s", I2C_ERR_LINUX);
#endif
    }
}

void DetectionManager::BackgroundDetectI2CBuses()
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|             Detecting I2C interfaces               |");
    LOG_INFO("------------------------------------------------------");

    detection_percent   = 0;
    detection_string    = "Detecting I2C interfaces";

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    i2c_interface_fail = false;

    for(std::size_t i2c_bus_detector_idx = 0; i2c_bus_detector_idx < i2c_bus_detectors.size(); i2c_bus_detector_idx++)
    {
        if(i2c_bus_detectors[i2c_bus_detector_idx]() == false)
        {
            i2c_interface_fail = true;
        }
    }
}

/*-------------------------------------------------------------------------*\
| Tags every controller a detector produced with the detector's name, for   |
| the detector map. The detector itself is called directly, as upstream     |
| does.                                                                     |
\*-------------------------------------------------------------------------*/
DetectedControllers DetectionManager::TagDetector(DetectedControllers result, std::string name)
{
    for(RGBController* controller : result)
    {
        controller->detector_name = name;
    }

    return(result);
}

void DetectionManager::BackgroundDetectI2CDevices(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|               Detecting I2C devices                |");
    LOG_INFO("------------------------------------------------------");

    for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_device_detectors.size(); i2c_detector_idx++)
    {
        /*-------------------------------------------------*\
        | Update detection string                           |
        \*-------------------------------------------------*/
        detection_string = i2c_device_detector_strings[i2c_detector_idx].c_str();

        /*-------------------------------------------------*\
        | Check if this detector is enabled                 |
        \*-------------------------------------------------*/
        bool this_device_enabled = true;

        if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
        {
            this_device_enabled = detector_settings["detectors"][detection_string];
        }

        LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

        /*-------------------------------------------------*\
        | If enabled, signal progress changed and call the  |
        | detector                                          |
        \*-------------------------------------------------*/
        if(this_device_enabled)
        {
            SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

            DetectedControllers detected_controllers = TagDetector(i2c_device_detectors[i2c_detector_idx](i2c_buses), i2c_device_detector_strings[i2c_detector_idx]);

            for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
            {
                RegisterRGBController(detected_controllers[detected_controller_idx]);
            }
        }

        LOG_TRACE("[%s] %s detection end", DETECTIONMANAGER, detection_string.c_str());

        /*-------------------------------------------------*\
        | Update detection percent                          |
        \*-------------------------------------------------*/
        unsigned int detection_percent_numerator = (unsigned int)i2c_detector_idx;

        detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));
    }
}

void DetectionManager::BackgroundDetectI2CDRAMDevices(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|            Detecting I2C DRAM modules              |");
    LOG_INFO("------------------------------------------------------");

    detection_string = "Reading DRAM SPD Information";

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    for(std::size_t bus = 0; bus < i2c_buses.size() && IsAnyDimmDetectorEnabled(detector_settings); bus++)
    {
        IF_DRAM_SMBUS(i2c_buses[bus]->info.pci_vendor, i2c_buses[bus]->info.pci_device)
        {
            std::vector<SPDWrapper> slots;
            SPDMemoryType dram_type = SPD_RESERVED;

            for(uint8_t spd_addr = 0x50; spd_addr < 0x58; spd_addr++)
            {
                SPDDetector spd(i2c_buses[bus], spd_addr, dram_type);
                if(spd.is_valid())
                {
                    SPDWrapper accessor(spd);
                    dram_type = spd.memory_type();
                    LOG_INFO("[%s] Detected occupied slot %d, bus %d, type %s", DETECTIONMANAGER, spd_addr - 0x50 + 1, bus, spd_memory_type_name[dram_type]);
                    LOG_DEBUG("[%s] JEDEC ID: 0x%04x", DETECTIONMANAGER, accessor.jedec_id());
                    slots.push_back(accessor);
                }
            }

            for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_dram_device_detectors.size(); i2c_detector_idx++)
            {
                if((i2c_dram_device_detectors[i2c_detector_idx].dram_type == dram_type) && is_jedec_in_slots(slots, i2c_dram_device_detectors[i2c_detector_idx].jedec_id))
                {
                    detection_string = i2c_dram_device_detectors[i2c_detector_idx].name.c_str();

                    /*-------------------------------------*\
                    | Check if this detector is enabled     |
                    \*-------------------------------------*/
                    bool this_device_enabled = true;

                    if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
                    {
                        this_device_enabled = detector_settings["detectors"][detection_string];
                    }

                    LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

                    if(this_device_enabled)
                    {
                        SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

                        std::vector<SPDWrapper*> matching_slots = slots_with_jedec(slots, i2c_dram_device_detectors[i2c_detector_idx].jedec_id);

                        DetectedControllers detected_controllers = TagDetector(i2c_dram_device_detectors[i2c_detector_idx].function(i2c_buses[bus], matching_slots, i2c_dram_device_detectors[i2c_detector_idx].name), i2c_dram_device_detectors[i2c_detector_idx].name);

                        for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                        {
                            RegisterRGBController(detected_controllers[detected_controller_idx]);
                        }
                    }

                    LOG_TRACE("[%s] %s detection end", DETECTIONMANAGER, detection_string.c_str());
                }

                /*-----------------------------------------*\
                | Update detection percent                  |
                \*-----------------------------------------*/
                unsigned int detection_percent_numerator = detection_percent_i2c_count
                                                         + (unsigned int)i2c_detector_idx;

                detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));
            }
        }
    }
}

void DetectionManager::BackgroundDetectI2CPCIDevices(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|               Detecting I2C PCI devices            |");
    LOG_INFO("------------------------------------------------------");

    for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_pci_device_detectors.size(); i2c_detector_idx++)
    {
        detection_string = i2c_pci_device_detectors[i2c_detector_idx].name.c_str();

        /*-------------------------------------------------*\
        | Check if this detector is enabled                 |
        \*-------------------------------------------------*/
        bool this_device_enabled = true;

        if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
        {
            this_device_enabled = detector_settings["detectors"][detection_string];
        }

        LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

        if(this_device_enabled)
        {
            SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

            for(std::size_t bus = 0; bus < i2c_buses.size(); bus++)
            {
                if(i2c_buses[bus]->info.pci_vendor           == i2c_pci_device_detectors[i2c_detector_idx].ven_id    &&
                   i2c_buses[bus]->info.pci_device           == i2c_pci_device_detectors[i2c_detector_idx].dev_id    &&
                   i2c_buses[bus]->info.pci_subsystem_vendor == i2c_pci_device_detectors[i2c_detector_idx].subven_id &&
                   i2c_buses[bus]->info.pci_subsystem_device == i2c_pci_device_detectors[i2c_detector_idx].subdev_id)
                {
                    DetectedControllers detected_controllers = TagDetector(i2c_pci_device_detectors[i2c_detector_idx].function(i2c_buses[bus], i2c_pci_device_detectors[i2c_detector_idx].i2c_addr, i2c_pci_device_detectors[i2c_detector_idx].name), i2c_pci_device_detectors[i2c_detector_idx].name);

                    for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                    {
                        RegisterRGBController(detected_controllers[detected_controller_idx]);
                    }
                }
            }
        }

        LOG_TRACE("[%s] %s detection end", DETECTIONMANAGER, detection_string.c_str());

        /*-------------------------------------------------*\
        | Update detection percent                          |
        \*-------------------------------------------------*/
        unsigned int detection_percent_numerator = detection_percent_i2c_count
                                                 + detection_percent_i2c_dram_count
                                                 + (unsigned int)i2c_detector_idx;

        detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));
    }
}

void DetectionManager::BackgroundDetectHIDDevices(hid_device_info* hid_devices, json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|               Detecting HID devices                |");
    LOG_INFO("------------------------------------------------------");

    hid_device_info* current_hid_device = hid_devices;

    /*-----------------------------------------------------*\
    | Iterate through all devices in list and run detectors |
    \*-----------------------------------------------------*/
    unsigned int hid_device_count = 0;

    while(current_hid_device)
    {
        RunHIDDetector(current_hid_device, detector_settings);
        RunHIDWrappedDetector(&default_hidapi_wrapper, current_hid_device, detector_settings);

        /*-------------------------------------------------*\
        | Update detection percent                          |
        \*-------------------------------------------------*/
        hid_device_count++;

        unsigned int detection_percent_numerator = detection_percent_i2c_count
                                                 + detection_percent_i2c_dram_count
                                                 + detection_percent_i2c_pci_count
                                                 + hid_device_count;

        detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));

        /*-------------------------------------------------*\
        | Move on to the next HID device                    |
        \*-------------------------------------------------*/
        current_hid_device = current_hid_device->next;
    }

    /*-----------------------------------------------------*\
    | Done using the device list, free it                   |
    \*-----------------------------------------------------*/
    hid_free_enumeration(hid_devices);
}

void DetectionManager::BackgroundDetectHIDDevicesSafe(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|               Detecting HID devices                |");
    LOG_INFO("|                  with safe mode                    |");
    LOG_INFO("------------------------------------------------------");

    /*-----------------------------------------------------*\
    | Loop through all available detectors.  If all         |
    | required information matches, run the detector        |
    \*-----------------------------------------------------*/
    for(std::size_t hid_detector_idx = 0; hid_detector_idx < hid_specific_detectors.size(); hid_detector_idx++)
    {
        HIDDeviceDetectorBlock & detector = hid_specific_detectors[hid_detector_idx];

        LOG_VERBOSE("[%s] Trying to run detector for [%s] (for %04x:%04x)", DETECTIONMANAGER, detector.name.c_str(), detector.vid, detector.pid);

        unsigned short enumerate_vid = (detector.vid == HID_VID_ANY) ? 0 : detector.vid;
        unsigned short enumerate_pid = (detector.pid == HID_PID_ANY) ? 0 : detector.pid;
        hid_device_info* current_hid_device = hid_enumerate(enumerate_vid, enumerate_pid);

        while(current_hid_device)
        {
            if(detector.compare(current_hid_device))
            {
                detection_string = detector.name.c_str();

                /*-----------------------------------------*\
                | Check if this detector is enabled or      |
                | needs to be added to the settings list    |
                \*-----------------------------------------*/
                bool this_device_enabled = true;

                if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
                {
                    this_device_enabled = detector_settings["detectors"][detection_string];
                }

                LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

                if(this_device_enabled)
                {
                    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

                    DetectedControllers detected_controllers = TagDetector(detector.function(current_hid_device, hid_specific_detectors[hid_detector_idx].name), detector.name);

                    for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                    {
                        RegisterRGBController(detected_controllers[detected_controller_idx]);
                    }
                }

                LOG_TRACE("[%s] %s detection end", DETECTIONMANAGER, detection_string.c_str());
            }

            current_hid_device = current_hid_device->next;

            /*---------------------------------------------*\
            | Update detection percent                      |
            \*---------------------------------------------*/
            unsigned int detection_percent_numerator = detection_percent_i2c_count
                                                     + detection_percent_i2c_dram_count
                                                     + detection_percent_i2c_pci_count
                                                     + (unsigned int)hid_detector_idx;

            detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));
        }

        hid_free_enumeration(current_hid_device);
    }
}

#ifdef __linux__
#ifdef __GLIBC__
void DetectionManager::BackgroundDetectHIDDevicesWrapped(hid_device_info* hid_devices, json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|            Detecting libusb HID devices            |");
    LOG_INFO("------------------------------------------------------");

    /*-----------------------------------------------------*\
    | Load the libhidapi-libusb library                     |
    \*-----------------------------------------------------*/
    if(hidapi_libusb_handle)
    {
        hid_devices                         = hidapi_libusb_wrapper.hid_enumerate(0, 0);

        hid_device_info* current_hid_device = hid_devices;

        /*-------------------------------------------------*\
        | Iterate through all devices in list and run       |
        | detectors                                         |
        \*-------------------------------------------------*/
        unsigned int hid_device_count       = 0;

        while(current_hid_device)
        {
            RunHIDWrappedDetector(&hidapi_libusb_wrapper, current_hid_device, detector_settings);

            /*---------------------------------------------*\
            | Update detection percent                      |
            \*---------------------------------------------*/
            hid_device_count++;

            detection_percent = (unsigned int)(100.0f * ((i2c_device_detectors.size() + i2c_dram_device_detectors.size() + i2c_pci_device_detectors.size() + hid_device_count) / detection_percent_denominator));

            /*---------------------------------------------*\
            | Move on to the next HID device                |
            \*---------------------------------------------*/
            current_hid_device = current_hid_device->next;
        }

        /*-------------------------------------------------*\
        | Done using the device list, free it               |
        \*-------------------------------------------------*/
        hidapi_libusb_wrapper.hid_free_enumeration(hid_devices);
    }
}
#endif
#endif

void DetectionManager::BackgroundDetectUSBSerialDevices(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|           Detecting USB Serial devices             |");
    LOG_INFO("------------------------------------------------------");

    std::vector<SerialDeviceInfo> serial_devices = find_usb_serial_ports();

    for(std::size_t detector_idx = 0; detector_idx < usb_serial_detectors.size(); detector_idx++)
    {
        detection_string = usb_serial_detectors[detector_idx].name.c_str();

        /*-------------------------------------------------*\
        | Check if this detector is enabled                 |
        \*-------------------------------------------------*/
        bool this_device_enabled = true;

        if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
        {
            this_device_enabled = detector_settings["detectors"][detection_string];
        }

        LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

        if(this_device_enabled)
        {
            SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

            for(std::size_t serial_device_idx = 0; serial_device_idx < serial_devices.size(); serial_device_idx++)
            {
                if((usb_serial_detectors[detector_idx].vid == serial_devices[serial_device_idx].vendor_id)
                && (usb_serial_detectors[detector_idx].pid == serial_devices[serial_device_idx].product_id))
                {
                    DetectedControllers detected_controllers = TagDetector(usb_serial_detectors[detector_idx].function(&serial_devices[serial_device_idx], detection_string), usb_serial_detectors[detector_idx].name);

                    for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                    {
                        RegisterRGBController(detected_controllers[detected_controller_idx]);
                    }
                }
            }
        }
    }
}

void DetectionManager::BackgroundDetectOtherDevices(json& detector_settings)
{
    LOG_INFO("------------------------------------------------------");
    LOG_INFO("|              Detecting other devices               |");
    LOG_INFO("------------------------------------------------------");

    for(std::size_t detector_idx = 0; detector_idx < device_detectors.size(); detector_idx++)
    {
        detection_string = device_detector_strings[detector_idx].c_str();

        /*-------------------------------------------------*\
        | Check if this detector is enabled                 |
        \*-------------------------------------------------*/
        bool this_device_enabled = true;

        if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
        {
            this_device_enabled = detector_settings["detectors"][detection_string];
        }

        LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

        if(this_device_enabled)
        {
            SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

            DetectedControllers detected_controllers = TagDetector(device_detectors[detector_idx](), device_detector_strings[detector_idx]);

            for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
            {
                RegisterRGBController(detected_controllers[detected_controller_idx]);
            }
        }

        LOG_TRACE("[%s] %s detection end", DETECTIONMANAGER, detection_string.c_str());

        /*-------------------------------------------------*\
        | Update detection percent                          |
        \*-------------------------------------------------*/
        unsigned int detection_percent_numerator = detection_percent_i2c_count
                                                 + detection_percent_i2c_dram_count
                                                 + detection_percent_i2c_pci_count
                                                 + detection_percent_hid_count
                                                 + detection_percent_usb_serial_count
                                                 + (unsigned int)detector_idx;

        detection_percent = (unsigned int)(100.0f * (detection_percent_numerator / detection_percent_denominator));
    }
}

void DetectionManager::BackgroundHIDExit()
{
    /*-----------------------------------------------------*\
    | Exit HID interface                                    |
    \*-----------------------------------------------------*/
    int hid_status = hid_exit();

    LOG_DEBUG("[%s] Exiting HID interface: %s", DETECTIONMANAGER, ((hid_status == 0) ? "Success" : "Failed"));
}

void DetectionManager::BackgroundHIDInit()
{
    /*-----------------------------------------------------*\
    | Initialize HID interface                              |
    \*-----------------------------------------------------*/
    int hid_status = hid_init();

    LOG_DEBUG("[%s] Initializing HID interfaces: %s", DETECTIONMANAGER, ((hid_status == 0) ? "Success" : "Failed"));

#ifdef __APPLE__
    /*-----------------------------------------------------*\
    | hidapi defaults macOS opens to exclusive (seize)      |
    | mode: privileged, and a second open of a held device  |
    | fails. Shared matches Linux and Windows.              |
    \*-----------------------------------------------------*/
    hid_darwin_set_open_exclusive(0);
#endif

#ifdef __linux__
#ifdef __GLIBC__
    /*-----------------------------------------------------*\
    | Load the libhidapi-libusb library. The unversioned    |
    | .so symlink ships only in -devel packages, so fall    |
    | back to the versioned soname a desktop install has.   |
    \*-----------------------------------------------------*/
#if(HID_HOTPLUG_ENABLED)
    const char* hidapi_libusb_names[] = { "libhidapi-hotplug-libusb.so", "libhidapi-hotplug-libusb.so.0" };
#else
    const char* hidapi_libusb_names[] = { "libhidapi-libusb.so", "libhidapi-libusb.so.0" };
#endif
    const char* hidapi_libusb_name = hidapi_libusb_names[0];

    for(const char* name : hidapi_libusb_names)
    {
        hidapi_libusb_handle = dlopen(name, RTLD_NOW | RTLD_NODELETE | RTLD_DEEPBIND);

        if(hidapi_libusb_handle)
        {
            hidapi_libusb_name = name;
            break;
        }
    }

    if(hidapi_libusb_handle)
    {
        LOG_INFO("[%s] Loaded libusb HID library %s", DETECTIONMANAGER, hidapi_libusb_name);

        /*-------------------------------------------------*\
        | Create a wrapper with the libusb functions        |
        \*-------------------------------------------------*/
        hidapi_libusb_wrapper =
        {
            .dyn_handle                         = hidapi_libusb_handle,
            .hid_send_feature_report            = (hidapi_wrapper_send_feature_report)          dlsym(hidapi_libusb_handle,"hid_send_feature_report"),
            .hid_get_feature_report             = (hidapi_wrapper_get_feature_report)           dlsym(hidapi_libusb_handle,"hid_get_feature_report"),
            .hid_write                          = (hidapi_wrapper_write)                        dlsym(hidapi_libusb_handle,"hid_write"),
            .hid_get_input_report               = (hidapi_wrapper_get_input_report)             dlsym(hidapi_libusb_handle,"hid_get_input_report"),
            .hid_get_serial_number_string       = (hidapi_wrapper_get_serial_number_string)     dlsym(hidapi_libusb_handle,"hid_get_serial_number_string"),
            .hid_open_path                      = (hidapi_wrapper_open_path)                    dlsym(hidapi_libusb_handle,"hid_open_path"),
            .hid_enumerate                      = (hidapi_wrapper_enumerate)                    dlsym(hidapi_libusb_handle,"hid_enumerate"),
            .hid_free_enumeration               = (hidapi_wrapper_free_enumeration)             dlsym(hidapi_libusb_handle,"hid_free_enumeration"),
            .hid_close                          = (hidapi_wrapper_close)                        dlsym(hidapi_libusb_handle,"hid_close"),
            .hid_error                          = (hidapi_wrapper_error)                        dlsym(hidapi_libusb_handle,"hid_error"),
#if(HID_HOTPLUG_ENABLED)
            .hid_hotplug_register_callback      = (hidapi_wrapper_hotplug_register_callback)    dlsym(hidapi_libusb_handle,"hid_hotplug_register_callback"),
            .hid_hotplug_deregister_callback    = (hidapi_wrapper_hotplug_deregister_callback)  dlsym(hidapi_libusb_handle,"hid_hotplug_deregister_callback"),
#endif
        };
    }
    else
    {
        LOG_WARNING("[%s] Failed to load libusb HID library (%s): %s", DETECTIONMANAGER, hidapi_libusb_names[1], dlerror());
    }
#endif
#endif
}

/*---------------------------------------------------------*\
| Functions to run detectors                                |
\*---------------------------------------------------------*/
void DetectionManager::RunHIDDetector(hid_device_info* current_hid_device, json& detector_settings)
{
    if(LogManager::get()->GetLogLevel() >= LL_DEBUG)
    {
        const char* manu_name = StringUtils::wchar_to_char(current_hid_device->manufacturer_string);
        const char* prod_name = StringUtils::wchar_to_char(current_hid_device->product_string);

        LOG_DEBUG("[%s] %04X:%04X U=%04X P=0x%04X I=%d B=%d - %-25s - %s", DETECTIONMANAGER, current_hid_device->vendor_id, current_hid_device->product_id, current_hid_device->usage, current_hid_device->usage_page, current_hid_device->interface_number, (int)current_hid_device->bus_type, manu_name, prod_name);
    }

    detection_string = "";

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    /*-----------------------------------------------------*\
    | Loop through all available detectors.  If all         |
    | required information matches, run the detector.       |
    \*-----------------------------------------------------*/
    bool skip_generic_detectors = false;

    for(std::size_t hid_detector_idx = 0; hid_detector_idx < (hid_specific_detectors.size() + hid_generic_detectors.size()); hid_detector_idx++)
    {
        /*-------------------------------------------------*\
        | Loop through all specific detectors (those with   |
        | VID/PID matching) first, then generic detectors   |
        | (those that only check IPU values) second.        |
        \*-------------------------------------------------*/
        bool generic_detector = false;
        if(hid_detector_idx >= hid_specific_detectors.size())
        {
            generic_detector = true;
        }

        /*-------------------------------------------------*\
        | Get a pointer to the current detector             |
        \*-------------------------------------------------*/
        HIDDeviceDetectorBlock* detector;

        if(generic_detector)
        {
            detector = &hid_generic_detectors[hid_detector_idx - hid_specific_detectors.size()];
        }
        else
        {
            detector = &hid_specific_detectors[hid_detector_idx];
        }

        /*-------------------------------------------------*\
        | Try to use this detector if its VID/PID matches   |
        | or if it is a generic detector and generic        |
        | detectors are not skipped.                        |
        \*-------------------------------------------------*/
        if((detector->matching_id(current_hid_device))
        || (generic_detector && !skip_generic_detectors))
        {
            /*---------------------------------------------*\
            | Check if this detector is enabled or needs to |
            | be added to the settings list                 |
            \*---------------------------------------------*/
            bool this_device_enabled = true;

            detection_string = detector->name.c_str();

            if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
            {
                this_device_enabled = detector_settings["detectors"][detection_string];
            }

            LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

            if(this_device_enabled)
            {
                /*-----------------------------------------*\
                | If this was a specific detector, this     |
                | device VID/PID has at least one specific  |
                | detector available, so ignore generic     |
                | detectors.                                |
                \*-----------------------------------------*/
                if(!generic_detector)
                {
                    skip_generic_detectors = true;
                }

                /*-----------------------------------------*\
                | Now compare the detector to see if it     |
                | should run.                               |
                \*-----------------------------------------*/
                if(detector->compare(current_hid_device))
                {
                    detection_string = detector->name.c_str();

                    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

                    /*-------------------------------------*\
                    | Recorded before the detector runs: a  |
                    | driver with a hand-back takes control |
                    | in its constructor, and a kill can    |
                    | land before the detector returns      |
                    \*-------------------------------------*/
                    bool            releasable      = (FindHIDDeviceReleaser(detector) != nullptr);
                    unsigned int    registered      = registration_count.load();

                    if(releasable)
                    {
                        MarkDeviceHeld(current_hid_device->path, detector->name);
                    }

                    DetectedControllers detected_controllers = TagDetector(detector->function(current_hid_device, detector->name), detector->name);

                    /*-------------------------------------*\
                    | A detector that kept nothing, neither |
                    | returned nor registered from inside   |
                    | its body, deleted what it built,      |
                    | which handed the device back          |
                    \*-------------------------------------*/
                    if(releasable && detected_controllers.empty() && registration_count.load() == registered)
                    {
                        ForgetHeldDevice(current_hid_device->path);
                    }

                    for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                    {
                        /*---------------------------------*\
                        | detection_path is how the unplug  |
                        | callback finds this controller    |
                        \*---------------------------------*/
                        detected_controllers[detected_controller_idx]->detection_path = std::string(current_hid_device->path);

                        RegisterRGBController(detected_controllers[detected_controller_idx]);
                    }

                    if(detected_controllers.size() > 0)
                    {
                        break;
                    }
                }
            }
            /*---------------------------------------------*\
            | A device excluded from control may still be   |
            | in software mode from a daemon that was       |
            | killed while holding it                       |
            \*---------------------------------------------*/
            else if(!generic_detector && detector->compare(current_hid_device))
            {
                ReleaseDisabledDevice(detector, current_hid_device);
            }
        }
    }
}

void DetectionManager::RunHIDWrappedDetector(const hidapi_wrapper* wrapper, hid_device_info* current_hid_device, json& detector_settings)
{
    if(LogManager::get()->GetLogLevel() >= LL_DEBUG)
    {
        const char* manu_name = StringUtils::wchar_to_char(current_hid_device->manufacturer_string);
        const char* prod_name = StringUtils::wchar_to_char(current_hid_device->product_string);

        LOG_DEBUG("[%s] %04X:%04X U=%04X P=0x%04X I=%d B=%d - %-25s - %s", DETECTIONMANAGER, current_hid_device->vendor_id, current_hid_device->product_id, current_hid_device->usage, current_hid_device->usage_page, current_hid_device->interface_number, (int)current_hid_device->bus_type, manu_name, prod_name);
    }

    detection_string = "";

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

    /*-----------------------------------------------------*\
    | Loop through all available wrapped HID detectors.  If |
    | all required information matches, run the detector.   |
    \*-----------------------------------------------------*/
    bool skip_generic_detectors = false;

    for(std::size_t hid_detector_idx = 0; hid_detector_idx < (hid_wrapped_specific_detectors.size() + hid_wrapped_generic_detectors.size()); hid_detector_idx++)
    {
        /*-------------------------------------------------*\
        | Loop through all specific detectors (those with   |
        | VID/PID matching) first, then generic detectors   |
        | (those that only check IPU values) second.        |
        \*-------------------------------------------------*/
        bool generic_detector = false;
        if(hid_detector_idx >= hid_wrapped_specific_detectors.size())
        {
            generic_detector = true;
        }

        /*-------------------------------------------------*\
        | Get a pointer to the current detector             |
        \*-------------------------------------------------*/
        HIDWrappedDeviceDetectorBlock* detector;

        if(generic_detector)
        {
            detector = &hid_wrapped_generic_detectors[hid_detector_idx - hid_wrapped_specific_detectors.size()];
        }
        else
        {
            detector = &hid_wrapped_specific_detectors[hid_detector_idx];
        }

        /*-------------------------------------------------*\
        | Try to use this detector if its VID/PID matches   |
        | or if it is a generic detector and generic        |
        | detectors are not skipped.                        |
        \*-------------------------------------------------*/
        if((detector->matching_id(current_hid_device))
        || (generic_detector && !skip_generic_detectors))
        {
            /*---------------------------------------------*\
            | Check if this detector is enabled or needs to |
            | be added to the settings list                 |
            \*---------------------------------------------*/
            bool this_device_enabled = true;

            detection_string = detector->name.c_str();

            if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string))
            {
                this_device_enabled = detector_settings["detectors"][detection_string];
            }

            LOG_DEBUG("[%s] %s is %s", DETECTIONMANAGER, detection_string.c_str(), ((this_device_enabled == true) ? "enabled" : "disabled"));

            if(this_device_enabled)
            {
                /*-----------------------------------------*\
                | If this was a specific detector, this     |
                | device VID/PID has at least one specific  |
                | detector available, so ignore generic     |
                | detectors.                                |
                \*-----------------------------------------*/
                if(!generic_detector)
                {
                    skip_generic_detectors = true;
                }

                /*-----------------------------------------*\
                | Now compare the detector to see if it     |
                | should run.                               |
                \*-----------------------------------------*/
                if(detector->compare(current_hid_device))
                {
                    detection_string = detector->name.c_str();

                    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_PROGRESS_CHANGED);

                    DetectedControllers detected_controllers = TagDetector(detector->function(*wrapper, current_hid_device, detector->name), detector->name);

                    for(std::size_t detected_controller_idx = 0; detected_controller_idx < detected_controllers.size(); detected_controller_idx++)
                    {
                        detected_controllers[detected_controller_idx]->detection_path = std::string(current_hid_device->path);

                        RegisterRGBController(detected_controllers[detected_controller_idx]);
                    }

                    if(detected_controllers.size() > 0)
                    {
                        break;
                    }
                }
            }
        }
    }
}

/*---------------------------------------------------------*\
| Detection processing functions                            |
\*---------------------------------------------------------*/
void DetectionManager::ProcessCleanup()
{
    WaitForDetection();

#if(HID_HOTPLUG_ENABLED)
    StopHIDHotplug();
#endif

    /*-----------------------------------------------------*\
    | Make a copy of the list so that the controllers can   |
    | be deleted after the list is cleared                  |
    \*-----------------------------------------------------*/
    std::vector<RGBController *> rgb_controllers_copy;

    /*-----------------------------------------------------*\
    | Copy and clear atomically so a concurrent late        |
    | registration lands wholly before (deleted with this   |
    | pass) or wholly after the clear (survives it)         |
    \*-----------------------------------------------------*/
    RGBControllersMutex.lock();
    rgb_controllers_copy = rgb_controllers;
    rgb_controllers.clear();
    RGBControllersMutex.unlock();

    /*-----------------------------------------------------*\
    | Signal the list cleared callback                      |
    \*-----------------------------------------------------*/
    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_LIST_CLEARED);

    /*-----------------------------------------------------*\
    | Delete the controllers                                |
    \*-----------------------------------------------------*/
    for(RGBController* rgb_controller : rgb_controllers_copy)
    {
        std::string detection_path = rgb_controller->detection_path;

        delete rgb_controller;

        ForgetHeldDevice(detection_path);
    }

    /*-----------------------------------------------------*\
    | Make a copy of the list so that the I2C buses can be  |
    | deleted after the list is cleared                     |
    \*-----------------------------------------------------*/
    std::vector<i2c_smbus_interface *> i2c_buses_copy = i2c_buses;

    /*-----------------------------------------------------*\
    | Clear the I2C buses list                              |
    \*-----------------------------------------------------*/
    i2c_buses.clear();

    /*-----------------------------------------------------*\
    | Delete the I2C buses                                  |
    \*-----------------------------------------------------*/
    for(i2c_smbus_interface* bus : i2c_buses_copy)
    {
        delete bus;
    }
}

std::atomic<bool> DetectionManager::releasing_for_exit(false);
std::atomic<bool> DetectionManager::releasing_all_for_exit(false);

bool DetectionManager::IsReleasingForExit()
{
    return(releasing_for_exit.load());
}

std::shared_ptr<ControllerReleaseProgress> DetectionManager::ReleaseControllersForExit(std::chrono::steady_clock::time_point deadline, bool release_all)
{
    std::shared_ptr<ControllerReleaseProgress> progress = std::make_shared<ControllerReleaseProgress>();

    /*-----------------------------------------------------*\
    | Set release_all before releasing_for_exit: from here  |
    | a late controller is deleted on registration only     |
    | when full release is active or the controller         |
    | requires drain-exit hand-back (Corsair V2 mice).      |
    \*-----------------------------------------------------*/
    releasing_all_for_exit = release_all;
    releasing_for_exit = true;

    std::thread([this, progress, deadline, release_all]()
    {
        /*-------------------------------------------------*\
        | The same steps as ProcessCleanup up to the        |
        | deletes: no detection or hotplug arrival may      |
        | register a controller behind the cleared list.    |
        | I2C buses are left alone: the process exits.      |
        \*-------------------------------------------------*/
        WaitForDetection();

        /*-------------------------------------------------*\
        | Full release stops lazy watcher builds (e.g.      |
        | Logitech HID++). A selective drain-exit release   |
        | leaves unrelated hooks untouched.                 |
        \*-------------------------------------------------*/
        if(release_all)
        {
            std::vector<ExitReleaseHookFunction> hooks;

            {
                std::lock_guard<std::mutex> hooks_lock(ExitReleaseHooksMutex);
                hooks = exit_release_hooks;
            }

            for(ExitReleaseHookFunction& hook : hooks)
            {
                hook();
            }
        }

#if(HID_HOTPLUG_ENABLED)
        StopHIDHotplug();
#endif

        std::vector<RGBController *> rgb_controllers_copy;
        std::vector<RGBController *> remaining;
        std::set<std::string>        kept_paths;

        RGBControllersMutex.lock();
        NexusPartitionControllersForExit(
            rgb_controllers,
            release_all,
            [](RGBController* c) { return(c->ReleaseOnDrainExit()); },
            [](RGBController* c) { return(c->detection_path); },
            rgb_controllers_copy,
            remaining,
            kept_paths);
        rgb_controllers.swap(remaining);
        RGBControllersMutex.unlock();

        /*-------------------------------------------------*\
        | Always notify ResourceManager before deleting so  |
        |   ResourceManager::UpdateDeviceList and           |
        |   NetworkServer::SetControllers drop the removed  |
        |   pointers and take the exclusive                 |
        |   controller_ids_mutex lock to drain in-flight    |
        |   client handlers. SignalDeviceListUpdated        |
        |   returns early under exit_release_started.       |
        \*-------------------------------------------------*/
        if(release_all || !rgb_controllers_copy.empty())
        {
            SignalUpdate(release_all
                ? DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_LIST_CLEARED
                : DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_UNREGISTERED);
        }

        std::map<std::string, std::vector<RGBController *>> groups;

        {
            std::lock_guard<std::mutex> progress_lock(progress->mutex);

            for(RGBController* rgb_controller : rgb_controllers_copy)
            {
                char unique_key[32];

                snprintf(unique_key, sizeof(unique_key), "%p", (void*)rgb_controller);

                groups[ExitReleaseGroupKey(rgb_controller->detection_path, rgb_controller->location, unique_key)].push_back(rgb_controller);
                progress->waiting[rgb_controller] = rgb_controller->name;
            }

            progress->total     = rgb_controllers_copy.size();
            progress->groups    = groups.size();
            progress->listed    = true;
        }

        progress->done_cv.notify_all();

        for(std::pair<const std::string, std::vector<RGBController *>>& group : groups)
        {
            std::vector<RGBController*> group_list = group.second;

            std::thread([this, progress, deadline, group_list, kept_paths]()
            {
                for(RGBController* rgb_controller : group_list)
                {
                    const void*     key     = rgb_controller;
                    std::string     path    = rgb_controller->detection_path;

                    /*-------------------------------------*\
                    | No release starts past the budget: a  |
                    | delete not started cannot be cut      |
                    \*-------------------------------------*/
                    {
                        std::lock_guard<std::mutex> progress_lock(progress->mutex);

                        progress->waiting.erase(key);

                        if(std::chrono::steady_clock::now() >= deadline)
                        {
                            progress->skipped++;
                            continue;
                        }

                        progress->in_flight[key] = rgb_controller->name;
                    }

                    delete rgb_controller;

                    /*-------------------------------------*\
                    | A cut release leaves the entry for    |
                    | the next daemon; a path still shared  |
                    | by a kept controller also stays       |
                    \*-------------------------------------*/
                    if(kept_paths.find(path) == kept_paths.end())
                    {
                        ForgetHeldDevice(path);
                    }

                    std::lock_guard<std::mutex> progress_lock(progress->mutex);
                    progress->in_flight.erase(key);
                    progress->released++;
                }

                progress->done_cv.notify_all();
            }).detach();
        }
    }).detach();

    return(progress);
}

bool ControllerReleaseProgress::WaitUntil(std::chrono::steady_clock::time_point deadline)
{
    std::unique_lock<std::mutex> wait_lock(mutex);

    return(done_cv.wait_until(wait_lock, deadline, [this]{ return(listed && waiting.empty() && in_flight.empty()); }));
}

std::string ControllerReleaseProgress::InFlightNames()
{
    std::lock_guard<std::mutex> names_lock(mutex);
    std::string                 names;

    for(const std::pair<const void* const, std::string>& entry : in_flight)
    {
        names += (names.empty() ? "" : ", ") + entry.second;
    }

    return(names);
}

/*---------------------------------------------------------*\
| Held device functions                                     |
\*---------------------------------------------------------*/
const HIDDeviceReleaseFunction* DetectionManager::FindHIDDeviceReleaser(HIDDeviceDetectorBlock* detector)
{
    /*-----------------------------------------------------*\
    | The REGISTER_HID_DETECTOR macros store the detector   |
    | function itself, so the pointer identifies it         |
    \*-----------------------------------------------------*/
    const HIDDeviceDetectorPointer* function = detector->function.target<HIDDeviceDetectorPointer>();

    if(function == nullptr)
    {
        return(nullptr);
    }

    for(const std::pair<HIDDeviceDetectorPointer, HIDDeviceReleaseFunction>& releaser : hid_device_releasers)
    {
        if(releaser.first == *function)
        {
            return(&releaser.second);
        }
    }

    return(nullptr);
}

void DetectionManager::CheckHIDDeviceReleasers()
{
    /*-----------------------------------------------------*\
    | A releaser whose detector is stored in a form other   |
    | than the plain function would silently never run      |
    \*-----------------------------------------------------*/
    for(const std::pair<HIDDeviceDetectorPointer, HIDDeviceReleaseFunction>& releaser : hid_device_releasers)
    {
        bool matched = false;

        for(HIDDeviceDetectorBlock& detector : hid_specific_detectors)
        {
            const HIDDeviceDetectorPointer* function = detector.function.target<HIDDeviceDetectorPointer>();

            if(function != nullptr && *function == releaser.first)
            {
                matched = true;
                break;
            }
        }

        if(!matched)
        {
            LOG_WARNING("[%s] A registered HID releaser matches no HID detector and will never run", DETECTIONMANAGER);
        }
    }
}

static int64_t HeldDevicesNow()
{
    return((int64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

void DetectionManager::LoadHeldDevices()
{
    if(held_devices_loaded)
    {
        return;
    }

    held_devices_loaded = true;

    CheckHIDDeviceReleasers();

    const filesystem::path  config_dir  = ResourceManager::get()->GetConfigurationDirectory();
    const filesystem::path  held_path   = config_dir / "held-devices.json";
    json                    document;
    bool                    parsed      = false;

    std::ifstream held_file(held_path, std::ios::in | std::ios::binary);

    if(held_file)
    {
        try
        {
            held_file >> document;
            parsed = true;
        }
        catch(...)
        {
            LOG_WARNING("[%s] Cannot parse %s, no device is released from it", DETECTIONMANAGER, held_path.string().c_str());
        }
    }

    held_devices.SetSaver([config_dir](const json& held_json) -> bool
    {
        return(SaveHeldDevices(config_dir, held_json));
    });

    held_devices.Load(parsed ? &document : nullptr, HeldDevicesNow());
}

bool DetectionManager::SaveHeldDevices(const filesystem::path& config_dir, const json& held_json)
{
    try
    {
        const filesystem::path held_path    = config_dir / "held-devices.json";
        const filesystem::path tmp_path     = config_dir / "held-devices.json.tmp";

        /*-------------------------------------------------*\
        | Renamed over the real file: an exit can cut a     |
        | write short, and a torn list would lose entries   |
        \*-------------------------------------------------*/
        std::ofstream held_file(tmp_path, std::ios::out | std::ios::binary);

        if(!held_file)
        {
            LOG_WARNING("[%s] Cannot open %s for writing", DETECTIONMANAGER, tmp_path.string().c_str());
            return(false);
        }

        held_file << held_json.dump(4, ' ', false, json::error_handler_t::replace);
        held_file.close();

        if(!held_file)
        {
            LOG_WARNING("[%s] Cannot write %s", DETECTIONMANAGER, tmp_path.string().c_str());
            return(false);
        }

        std::error_code rename_error;
        filesystem::rename(tmp_path, held_path, rename_error);

        if(rename_error)
        {
            LOG_WARNING("[%s] Cannot replace held device list: %s", DETECTIONMANAGER, rename_error.message().c_str());
            filesystem::remove(tmp_path, rename_error);
            return(false);
        }

        return(true);
    }
    catch(...)
    {
        LOG_WARNING("[%s] Held device list write failed", DETECTIONMANAGER);
        return(false);
    }
}

void DetectionManager::MarkDeviceHeld(const std::string& path, const std::string& detector_name)
{
    std::lock_guard<std::mutex> held_lock(HeldDevicesMutex);

    LoadHeldDevices();

    held_devices.Mark(path, detector_name, HeldDevicesNow());
}

void DetectionManager::ForgetHeldDevice(const std::string& path)
{
    if(path.empty())
    {
        return;
    }

    std::lock_guard<std::mutex> held_lock(HeldDevicesMutex);

    LoadHeldDevices();

    held_devices.Forget(path);
}

void DetectionManager::ReleaseDisabledDevice(HIDDeviceDetectorBlock* detector, hid_device_info* current_hid_device)
{
    const HIDDeviceReleaseFunction* releaser = FindHIDDeviceReleaser(detector);

    if(releaser == nullptr)
    {
        return;
    }

    bool release;

    {
        std::lock_guard<std::mutex> held_lock(HeldDevicesMutex);

        LoadHeldDevices();

        release = held_devices.TakeForRelease(current_hid_device->path);
    }

    if(release)
    {
        LOG_INFO("[%s] %s is disabled and a previous daemon held this device, handing it back to its firmware", DETECTIONMANAGER, detector->name.c_str());

        (*releaser)(current_hid_device, detector->name);
    }
}

void DetectionManager::ProcessDynamicDetectors()
{
    for(std::size_t detector_idx = 0; detector_idx < dynamic_detectors.size(); detector_idx++)
    {
        dynamic_detectors[detector_idx]();
    }

    dynamic_detectors_processed = true;
}

bool DetectionManager::ProcessPreDetection()
{
    /*-----------------------------------------------------*\
    | Check if detection is already in progress before      |
    | continuing                                            |
    \*-----------------------------------------------------*/
    if(detection_in_progress.load())
    {
        return false;
    }

    /*-----------------------------------------------------*\
    | Process pre-detection hooks                           |
    \*-----------------------------------------------------*/
    ProcessPreDetectionHooks();

    /*-----------------------------------------------------*\
    | Process Dynamic Detectors                             |
    \*-----------------------------------------------------*/
    if(!dynamic_detectors_processed)
    {
        ProcessDynamicDetectors();
    }

    /*-----------------------------------------------------*\
    | Call detection start callbacks                        |
    \*-----------------------------------------------------*/
    LOG_TRACE("[%s] Signaling detection start", DETECTIONMANAGER);

    SignalUpdate(DETECTIONMANAGER_UPDATE_REASON_DETECTION_STARTED);

    /*-----------------------------------------------------*\
    | Update the detector settings                          |
    \*-----------------------------------------------------*/
    UpdateDetectorSettings();

    /*-----------------------------------------------------*\
    | Clean up any existing detected devices                |
    \*-----------------------------------------------------*/
    ProcessCleanup();

    return true;
}

void DetectionManager::ProcessPreDetectionHooks()
{
    for(std::size_t hook_idx = 0; hook_idx < pre_detection_hooks.size(); hook_idx++)
    {
        pre_detection_hooks[hook_idx]();
    }
}

void DetectionManager::UpdateDetectorSettings()
{
    json                detector_settings;
    bool                save_settings       = false;

    /*-----------------------------------------------------*\
    | Open device disable list and read in disabled device  |
    | strings                                               |
    \*-----------------------------------------------------*/
    detector_settings = ResourceManager::get()->GetSettingsManager()->GetSettings("Detectors");

    /*-----------------------------------------------------*\
    | Loop through all I2C detectors and see if any need to |
    | be saved to the settings                              |
    \*-----------------------------------------------------*/
    for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_device_detectors.size(); i2c_detector_idx++)
    {
        detection_string = i2c_device_detector_strings[i2c_detector_idx].c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = i2c_device_detector_default_enabled[i2c_detector_idx];
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all I2C DRAM detectors and see if any    |
    | need to be saved to the settings                      |
    \*-----------------------------------------------------*/
    for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_dram_device_detectors.size(); i2c_detector_idx++)
    {
        detection_string = i2c_dram_device_detectors[i2c_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = i2c_dram_device_detectors[i2c_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all I2C PCI detectors and see if any     |
    | need to be saved to the settings                      |
    \*-----------------------------------------------------*/
    for(std::size_t i2c_pci_detector_idx = 0; i2c_pci_detector_idx < i2c_pci_device_detectors.size(); i2c_pci_detector_idx++)
    {
        detection_string = i2c_pci_device_detectors[i2c_pci_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = i2c_pci_device_detectors[i2c_pci_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all generic HID detectors and see if any |
    | need to be saved to the settings                      |
    \*-----------------------------------------------------*/
    for(std::size_t hid_detector_idx = 0; hid_detector_idx < hid_generic_detectors.size(); hid_detector_idx++)
    {
        detection_string = hid_generic_detectors[hid_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = hid_generic_detectors[hid_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all specific HID detectors and see if    |
    | any need to be saved to the settings                  |
    \*-----------------------------------------------------*/
    for(std::size_t hid_detector_idx = 0; hid_detector_idx < hid_specific_detectors.size(); hid_detector_idx++)
    {
        detection_string = hid_specific_detectors[hid_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = hid_specific_detectors[hid_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all generic HID wrapped detectors and    |
    | see if any need to be saved to the settings           |
    \*-----------------------------------------------------*/
    for(std::size_t hid_wrapped_detector_idx = 0; hid_wrapped_detector_idx < hid_wrapped_generic_detectors.size(); hid_wrapped_detector_idx++)
    {
        detection_string = hid_wrapped_generic_detectors[hid_wrapped_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = hid_wrapped_generic_detectors[hid_wrapped_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all specific HID wrapped detectors and   |
    | see if any need to be saved to the settings           |
    \*-----------------------------------------------------*/
    for(std::size_t hid_wrapped_detector_idx = 0; hid_wrapped_detector_idx < hid_wrapped_specific_detectors.size(); hid_wrapped_detector_idx++)
    {
        detection_string = hid_wrapped_specific_detectors[hid_wrapped_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = hid_wrapped_specific_detectors[hid_wrapped_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through all the USB Serial detectors and see if  |
    | any need to be saved to the settings                  |
    \*-----------------------------------------------------*/
    for(std::size_t usb_serial_detector_idx = 0; usb_serial_detector_idx < usb_serial_detectors.size(); usb_serial_detector_idx++)
    {
        detection_string = usb_serial_detectors[usb_serial_detector_idx].name.c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = usb_serial_detectors[usb_serial_detector_idx].enabled_by_default;
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through remaining detectors and see if any need  |
    | to be saved to the settings                           |
    \*-----------------------------------------------------*/
    for(std::size_t detector_idx = 0; detector_idx < device_detectors.size(); detector_idx++)
    {
        detection_string = device_detector_strings[detector_idx].c_str();

        if(!(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detection_string)))
        {
            detector_settings["detectors"][detection_string] = device_detector_default_enabled[detector_idx];
            save_settings = true;
        }
    }

    /*-----------------------------------------------------*\
    | Loop through the existing detector settings and       |
    | remove any detectors that no longer exist in the      |
    | registered detector lists.                            |
    \------------------------------------------------------*/
    if(detector_settings.contains("detectors") && detector_settings["detectors"].is_object())
    {
        std::set<std::string> active_detector_names;

        /*-------------------------------------------------*\
        | Collect all currently registered detector names   |
        \--------------------------------------------------*/
        for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_device_detector_strings.size(); i2c_detector_idx++)
        {
            active_detector_names.insert(i2c_device_detector_strings[i2c_detector_idx]);
        }

        for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_dram_device_detectors.size(); i2c_detector_idx++)
        {
            active_detector_names.insert(i2c_dram_device_detectors[i2c_detector_idx].name);
        }

        for(std::size_t i2c_pci_detector_idx = 0; i2c_pci_detector_idx < i2c_pci_device_detectors.size(); i2c_pci_detector_idx++)
        {
            active_detector_names.insert(i2c_pci_device_detectors[i2c_pci_detector_idx].name);
        }

        for(std::size_t hid_detector_idx = 0; hid_detector_idx < hid_generic_detectors.size(); hid_detector_idx++)
        {
            active_detector_names.insert(hid_generic_detectors[hid_detector_idx].name);
        }

        for(std::size_t hid_detector_idx = 0; hid_detector_idx < hid_specific_detectors.size(); hid_detector_idx++)
        {
            active_detector_names.insert(hid_specific_detectors[hid_detector_idx].name);
        }

        for(std::size_t hid_wrapped_detector_idx = 0; hid_wrapped_detector_idx < hid_wrapped_generic_detectors.size(); hid_wrapped_detector_idx++)
        {
            active_detector_names.insert(hid_wrapped_generic_detectors[hid_wrapped_detector_idx].name);
        }

        for(std::size_t hid_wrapped_detector_idx = 0; hid_wrapped_detector_idx < hid_wrapped_specific_detectors.size(); hid_wrapped_detector_idx++)
        {
            active_detector_names.insert(hid_wrapped_specific_detectors[hid_wrapped_detector_idx].name);
        }

        for(std::size_t usb_serial_detector_idx = 0; usb_serial_detector_idx < usb_serial_detectors.size(); usb_serial_detector_idx++)
        {
            active_detector_names.insert(usb_serial_detectors[usb_serial_detector_idx].name);
        }

        for(std::size_t detector_idx = 0; detector_idx < device_detector_strings.size(); detector_idx++)
        {
            active_detector_names.insert(device_detector_strings[detector_idx]);
        }

        /*-------------------------------------------------*\
        | Remove stale detector entries                     |
        \--------------------------------------------------*/
        json active_detectors;
        for(const nlohmann::detail::iteration_proxy_value<nlohmann::json::iterator>& element : detector_settings["detectors"].items())
        {
            if(active_detector_names.count(element.key()) > 0)
            {
                active_detectors[element.key()] = element.value();
            }
            else
            {
                LOG_INFO("[%s] Removing stale detector \"%s\" from settings", DETECTIONMANAGER, element.key().c_str());
                save_settings = true;
            }
        }

        detector_settings["detectors"] = active_detectors;
    }

    /*-----------------------------------------------------*\
    | If there were any setting changes that need to be     |
    | saved, set the settings in the settings manager and   |
    | save them.                                            |
    \*-----------------------------------------------------*/
    if(save_settings)
    {
        LOG_INFO("[%s] Saving detector settings", DETECTIONMANAGER);

        ResourceManager::get()->GetSettingsManager()->SetSettings("Detectors", detector_settings);

        ResourceManager::get()->GetSettingsManager()->SaveSettings();
    }
}

#if(HID_HOTPLUG_ENABLED)
/*---------------------------------------------------------*\
| HID hotplug management functions                          |
\*---------------------------------------------------------*/
void DetectionManager::StartHIDHotplug()
{
    /*-----------------------------------------------------*\
    | One global callback per event and stack. DEVICE_LEFT  |
    | resolves controllers by detection_path at event time, |
    | not a stored pointer for a rescan to invalidate.      |
    \*-----------------------------------------------------*/
    hid_hotplug_register_callback(0, 0, HID_API_HOTPLUG_EVENT_DEVICE_ARRIVED, HID_API_HOTPLUG_ENUMERATE, &DetectionManager::HotplugCallbackFunction, nullptr, &hotplug_callback_handle);
    hid_hotplug_register_callback(0, 0, HID_API_HOTPLUG_EVENT_DEVICE_LEFT,    0,                         &DetectionManager::UnplugCallbackFunction,  nullptr, &unplug_callback_handle);

#ifdef __linux__
#ifdef __GLIBC__
    if(hidapi_libusb_handle != nullptr)
    {
        hidapi_libusb_wrapper.hid_hotplug_register_callback(0, 0, HID_API_HOTPLUG_EVENT_DEVICE_ARRIVED, HID_API_HOTPLUG_ENUMERATE, &DetectionManager::WrappedHotplugCallbackFunction, nullptr, &libusb_hotplug_callback_handle);
        hidapi_libusb_wrapper.hid_hotplug_register_callback(0, 0, HID_API_HOTPLUG_EVENT_DEVICE_LEFT,    0,                         &DetectionManager::UnplugCallbackFunction,         nullptr, &libusb_unplug_callback_handle);
    }
#endif
#endif
}

void DetectionManager::StopHIDHotplug()
{
    hid_hotplug_deregister_callback(hotplug_callback_handle);
    hid_hotplug_deregister_callback(unplug_callback_handle);

#ifdef __linux__
#ifdef __GLIBC__
    if(hidapi_libusb_handle != nullptr)
    {
        hidapi_libusb_wrapper.hid_hotplug_deregister_callback(libusb_hotplug_callback_handle);
        hidapi_libusb_wrapper.hid_hotplug_deregister_callback(libusb_unplug_callback_handle);
    }
#endif
#endif
}

/*---------------------------------------------------------*\
| HID hotplug callback functions                            |
\*---------------------------------------------------------*/
int DetectionManager::HotplugCallbackFunction(hid_hotplug_callback_handle /*callback_handle*/, hid_device_info *device, hid_hotplug_event event, void * /*user_data*/)
{
    if(event == HID_API_HOTPLUG_EVENT_DEVICE_ARRIVED)
    {
        /*-------------------------------------------------*\
        | Open device disable list and read in disabled     |
        | device strings                                    |
        \*-------------------------------------------------*/
        json                detector_settings   = ResourceManager::get()->GetSettingsManager()->GetSettings("Detectors");
        DetectionManager*   dm                  = DetectionManager::get();

        LOG_INFO("[%s] HID device connected: [%04x:%04x - %s]", DETECTIONMANAGER, device->vendor_id, device->product_id, device->path);

        dm->RunHIDDetector(device, detector_settings);
        dm->RunHIDWrappedDetector(&default_hidapi_wrapper, device, detector_settings);
    }

    return 0;
}

int DetectionManager::UnplugCallbackFunction(hid_hotplug_callback_handle /*callback_handle*/, hid_device_info *device, hid_hotplug_event event, void * /*user_data*/)
{
    DetectionManager* dm = DetectionManager::get();

    if(event == HID_API_HOTPLUG_EVENT_DEVICE_LEFT)
    {
        LOG_INFO("[%s] HID device disconnected: [%04x:%04x - %s]", DETECTIONMANAGER, device->vendor_id, device->product_id, device->path);

        std::string path = std::string(device->path);

        /*-------------------------------------------------*\
        | Resolve controllers on this node now; no pointer  |
        | was stored, so a rescan cannot invalidate one.    |
        \*-------------------------------------------------*/
        std::vector<RGBController*> on_path;

        dm->RGBControllersMutex.lock();

        for(RGBController* controller : dm->rgb_controllers)
        {
            if(controller->detection_path == path)
            {
                on_path.push_back(controller);
            }
        }

        dm->RGBControllersMutex.unlock();

        for(RGBController* controller : on_path)
        {
            dm->UnregisterRGBController(controller);
            delete controller;
        }

        dm->ForgetHeldDevice(path);
    }
    return 0;
}

#ifdef __linux__
#ifdef __GLIBC__
int DetectionManager::WrappedHotplugCallbackFunction(hid_hotplug_callback_handle /*callback_handle*/, hid_device_info *device, hid_hotplug_event event, void * /*user_data*/)
{
    if(event == HID_API_HOTPLUG_EVENT_DEVICE_ARRIVED)
    {
        /*-------------------------------------------------*\
        | Open device disable list and read in disabled     |
        | device strings                                    |
        \*-------------------------------------------------*/
        json                detector_settings   = ResourceManager::get()->GetSettingsManager()->GetSettings("Detectors");
        DetectionManager*   dm                  = DetectionManager::get();

        LOG_INFO("[%s] libusb HID device connected: [%04x:%04x - %s]", DETECTIONMANAGER, device->vendor_id, device->product_id, device->path);

        dm->RunHIDDetector(device, detector_settings);
        dm->RunHIDWrappedDetector(&DetectionManager::get()->hidapi_libusb_wrapper, device, detector_settings);
    }

    return 0;
}
#endif
#endif
#endif

/*---------------------------------------------------------*\
| Function for signalling DetectionManager updates to       |
| registered callbacks                                      |
\*---------------------------------------------------------*/
void DetectionManager::SignalUpdate(unsigned int update_reason)
{
    if(update_reason == DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_REGISTERED
    || update_reason == DETECTIONMANAGER_UPDATE_REASON_RGBCONTROLLER_UNREGISTERED)
    {
        WriteDetectorMap();
    }

    DetectionCallbackMutex.lock();

    for(std::size_t callback_idx = 0; callback_idx < DetectionCallbacks.size(); callback_idx++)
    {
        DetectionCallbacks[callback_idx](DetectionCallbackArgs[callback_idx], update_reason);
    }

    DetectionCallbackMutex.unlock();

    LOG_TRACE("[%s] Update signalled: %d.", DETECTIONMANAGER, update_reason);
}

/*---------------------------------------------------------*\
| Writes detector-map.json: every known controller's device |
| name mapped to the detector that produced it. The SDK     |
| device description carries no detector name, so a client  |
| that wants a device left alone cannot name the key it has |
| to write into the "Detectors" denylist, which is keyed by |
| detector. Table-driven detectors are where the two names  |
| diverge. See the README for the schema.                   |
|                                                           |
| Called on every controller list change, not just at the   |
| end of detection: on hotplug builds HID detection runs on |
| hidapi's event thread and lands after DetectDevices has   |
| already returned.                                         |
|                                                           |
| First writer wins on a duplicate device name. Nothing     |
| orders the writers, so a model reachable through two      |
| detectors can map to either one. Best-effort throughout:  |
| a failure here costs a client the mapping, never          |
| detection.                                                |
\*---------------------------------------------------------*/
void DetectionManager::WriteDetectorMap()
{
    /*-----------------------------------------------------*\
    | Runs on the detection thread for every registration,  |
    | so nothing it does may escape into the detector loop  |
    \*-----------------------------------------------------*/
    try
    {
        WriteDetectorMapUnguarded();
    }
    catch(const std::exception& e)
    {
        LOG_WARNING("[%s] Detector map write failed: %s", DETECTIONMANAGER, e.what());
    }
    catch(...)
    {
        LOG_WARNING("[%s] Detector map write failed", DETECTIONMANAGER);
    }
}

void DetectionManager::WriteDetectorMapUnguarded()
{
    json map_json;
    map_json["version"] = 1;
    map_json["devices"] = json::object();

    {
        std::lock_guard<std::mutex> lock(RGBControllersMutex);

        for(RGBController* controller : rgb_controllers)
        {
            if(controller->detector_name.empty() || controller->name.empty())
            {
                continue;
            }

            if(map_json["devices"].contains(controller->name))
            {
                continue;
            }

            map_json["devices"][controller->name] = controller->detector_name;
        }
    }

    const filesystem::path map_path = ResourceManager::get()->GetConfigurationDirectory() / "detector-map.json";
    const filesystem::path tmp_path = ResourceManager::get()->GetConfigurationDirectory() / "detector-map.json.tmp";

    /*-----------------------------------------------------*\
    | Written to a temp file and renamed over the real one: |
    | the reader is another process polling it, and a       |
    | truncating write in place hands it an empty document  |
    \*-----------------------------------------------------*/
    std::ofstream map_file(tmp_path, std::ios::out | std::ios::binary);

    if(!map_file)
    {
        LOG_WARNING("[%s] Cannot open %s for writing", DETECTIONMANAGER, tmp_path.string().c_str());
        return;
    }

    /*-----------------------------------------------------*\
    | Device names come from the hardware, and              |
    | wchar_to_char truncates each wchar_t to one byte, so  |
    | a non-ASCII USB product string is not valid UTF-8.    |
    | Strict dump() would throw on it and lose the whole    |
    | map                                                   |
    \*-----------------------------------------------------*/
    map_file << map_json.dump(4, ' ', false, json::error_handler_t::replace);
    map_file.close();

    if(!map_file)
    {
        LOG_WARNING("[%s] Cannot write detector map to %s", DETECTIONMANAGER, tmp_path.string().c_str());
        filesystem::remove(tmp_path);
        return;
    }

    std::error_code rename_error;
    filesystem::rename(tmp_path, map_path, rename_error);

    if(rename_error)
    {
        LOG_WARNING("[%s] Cannot replace detector map: %s", DETECTIONMANAGER, rename_error.message().c_str());
        filesystem::remove(tmp_path);
        return;
    }

    LOG_TRACE("[%s] Wrote detector map for %u device(s)", DETECTIONMANAGER, (unsigned int)map_json["devices"].size());
}

bool DetectionManager::IsAnyDimmDetectorEnabled(json &detector_settings)
{
    for(std::size_t i2c_detector_idx = 0; i2c_detector_idx < i2c_dram_device_detectors.size(); i2c_detector_idx++)
    {
        std::string detector_name_string = i2c_dram_device_detectors[i2c_detector_idx].name.c_str();
        /*-------------------------------------------------*\
        | Check if this detector is enabled                 |
        \*-------------------------------------------------*/
        if(detector_settings.contains("detectors") && detector_settings["detectors"].contains(detector_name_string) &&
           detector_settings["detectors"][detector_name_string] == true)
        {
            return true;
        }
    }
    return false;
}

#ifdef __linux__
/*---------------------------------------------------------*\
| Convert a device name into a udev tag.                    |
|                                                           |
| Replace spaces with underscores and strip any character   |
| that is not alphanumeric, e.g.                            |
|   "MSI Mystic Light MS_7E12" -> "MSI_Mystic_Light_MS7E12" |
| This matches the name processing used by                  |
| build-udev-rules.sh so both generators produce the same   |
| device name tags.                                         |
\*---------------------------------------------------------*/
static std::string UdevDeviceNameToTag(std::string device_name)
{
    for(std::string::iterator character = device_name.begin(); character != device_name.end();)
    {
        if(*character == ' ')
        {
            *character = '_';
            ++character;
        }
        else if(!isalnum(*character))
        {
            character = device_name.erase(character);
        }
        else
        {
            ++character;
        }
    }

    return device_name;
}

/*---------------------------------------------------------*\
| Apply the processed device name tag to a registered custom|
| udev rule. Any device-name TAG value inside the rule is   |
| replaced with the normalized device name so that custom   |
| rules follow the same naming convention as the grouped    |
| HID rules. "uaccess" tags and tags that already match are |
| left untouched.                                           |
\*---------------------------------------------------------*/
static std::string UdevApplyDeviceNameTagToRule(const std::string& rule, const std::string& device_name_tag)
{
    std::string       processed_rule  = rule;
    const std::string tag_prefix      = "TAG+=\"";
    std::size_t       search_position = 0;

    while(search_position < processed_rule.length())
    {
        std::size_t tag_start = processed_rule.find(tag_prefix, search_position);
        if(tag_start == std::string::npos)
        {
            break;
        }

        std::size_t value_start = tag_start + tag_prefix.length();
        std::size_t value_end   = processed_rule.find('"', value_start);

        if(value_end == std::string::npos)
        {
            break;
        }

        std::string tag_value     = processed_rule.substr(value_start, value_end - value_start);
        std::string new_tag_value = tag_value;

        if(tag_value != "uaccess" && tag_value != device_name_tag)
        {
            new_tag_value = device_name_tag;
        }

        if(new_tag_value != tag_value)
        {
            processed_rule.replace(value_start, value_end - value_start, new_tag_value);
        }

        search_position = value_start + new_tag_value.length() + 1;
    }

    return processed_rule;
}

/*---------------------------------------------------------*\
| Udev rules generation function                            |
\*---------------------------------------------------------*/
bool DetectionManager::GenerateUdevRules(const std::string& filepath)
{
    LOG_INFO("[%s] Generating udev rules file: %s", DETECTIONMANAGER, filepath.c_str());

    FILE* output_file = fopen(filepath.c_str(), "w");
    if(!output_file)
    {
        LOG_ERROR("[%s] Failed to open output file: %s", DETECTIONMANAGER, filepath.c_str());
        return false;
    }

    bool result = WriteUdevRules(output_file);

    fclose(output_file);

    LOG_INFO("[%s] Successfully generated udev rules file: %s", DETECTIONMANAGER, filepath.c_str());
    return result;
}

bool DetectionManager::PrintUdevRules()
{
    return WriteUdevRules(stdout);
}

/*---------------------------------------------------------*\
| Write udev rules to the given output stream               |
\*---------------------------------------------------------*/
bool DetectionManager::WriteUdevRules(FILE* output_file)
{
    /*-----------------------------------------------------*\
    | Write udev rules header                               |
    \*-----------------------------------------------------*/
    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "#  OpenRGB udev rules                                           #\n");

    int written             = fprintf(output_file, "#  Generated by OpenRGB " VERSION_STRING);
    int total_line_width    = 64;

    if(written < total_line_width)
    {
        fprintf(output_file, "%*s#\n", total_line_width - written, "");
    }
    else
    {
        fprintf(output_file, " #\n");
    }

    written                 = fprintf(output_file, "#  Git commit: " GIT_COMMIT_ID);

    if(written < total_line_width)
    {
        fprintf(output_file, "%*s#\n", total_line_width - written, "");
    }
    else
    {
        fprintf(output_file, " #\n");
    }

    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "\n");
    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "#  User I2C/SMBus Access                                        #\n");
    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "KERNEL==\"i2c-[0-99]*\", TAG+=\"uaccess\"\n");
    fprintf(output_file, "\n");
    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "#  Super I/O Access                                             #\n");
    fprintf(output_file, "#---------------------------------------------------------------#\n");
    fprintf(output_file, "KERNEL==\"port\", TAG+=\"uaccess\"\n");
    fprintf(output_file, "\n");

    /*-----------------------------------------------------*\
    | Group detectors by name to avoid duplicate headers    |
    \*-----------------------------------------------------*/
    std::map<std::string, std::vector<std::pair<int, int>>> detector_groups;

    for(std::size_t detector_idx = 0; detector_idx < hid_specific_detectors.size(); detector_idx++)
    {
        HIDDeviceDetectorBlock& detector = hid_specific_detectors[detector_idx];

        if(detector.vid == HID_VID_ANY && detector.pid == HID_PID_ANY)
        {
            continue;
        }

        detector_groups[detector.name].push_back({detector.vid, detector.pid});
    }

    for(std::size_t detector_idx = 0; detector_idx < hid_wrapped_specific_detectors.size(); detector_idx++)
    {
        HIDWrappedDeviceDetectorBlock& detector = hid_wrapped_specific_detectors[detector_idx];

        if(detector.vid == HID_VID_ANY && detector.pid == HID_PID_ANY)
        {
            continue;
        }

        std::string group_name = detector.name;
        detector_groups[group_name].push_back({detector.vid, detector.pid});
    }

    /*-----------------------------------------------------*\
    | Write grouped HID device rules                        |
    \*-----------------------------------------------------*/
    for(const std::pair<const std::string, std::vector<std::pair<int, int>>>& group : detector_groups)
    {
        fprintf(output_file, "#---------------------------------------------------------------#\n");
        fprintf(output_file, "#  %s\n", group.first.c_str());
        fprintf(output_file, "#---------------------------------------------------------------#\n");

        std::string device_name_tag = UdevDeviceNameToTag(group.first);

        for(const std::pair<int, int>& vid_pid : group.second)
        {
            fprintf(output_file, "SUBSYSTEMS==\"usb|hidraw\", ");

            if(vid_pid.first >= 0)
            {
                fprintf(output_file, "ATTRS{idVendor}==\"%04x\", ", vid_pid.first);
            }

            if(vid_pid.second >= 0)
            {
                fprintf(output_file, "ATTRS{idProduct}==\"%04x\", ", vid_pid.second);
            }

            fprintf(output_file, "TAG+=\"uaccess\", TAG+=\"%s\"\n", device_name_tag.c_str());
        }
        fprintf(output_file, "\n");
    }

    /*-----------------------------------------------------*\
    | Write custom udev rules                               |
    \*-----------------------------------------------------*/
    for(const CustomUdevRuleBlock& custom_rule : custom_udev_rules)
    {
        fprintf(output_file, "#---------------------------------------------------------------#\n");
        fprintf(output_file, "#  %s\n", custom_rule.name.c_str());
        fprintf(output_file, "#---------------------------------------------------------------#\n");

        /*-----------------------------------------------------*\
        | Apply the shared device name processing to any        |
        | device-name tag embedded in the custom rule           |
        \*-----------------------------------------------------*/
        std::string device_name_tag = UdevDeviceNameToTag(custom_rule.name);
        fprintf(output_file, "%s\n", UdevApplyDeviceNameTagToRule(custom_rule.rule, device_name_tag).c_str());
        fprintf(output_file, "\n");
    }

    return true;
}
#endif
