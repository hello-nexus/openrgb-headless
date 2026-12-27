/*---------------------------------------------------------*\
| CorsairPeripheralV2Controller.h                           |
|                                                           |
|   Driver for Corsair V2 peripherals                       |
|                                                           |
|   Chris M (Dr_No)                             07 Aug 2022 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <hidapi.h>
#include "LogManager.h"
#include "RGBController.h"
#include "CorsairPeripheralV2Devices.h"
#include "CorsairPeripheralV2Dpi.h"

#define NA                              0xFFFFFFFF
#define HID_MAX_STR                     255

#define CORSAIR_V2_TIMEOUT              50
#define CORSAIR_V2_TIMEOUT_SHORT        3
#define CORSAIR_V2_VALUE_MODE           3
#define CORSAIR_V2_WRITE_WIRED_ID       8
#define CORSAIR_V2_WRITE_WIRELESS_ID    9
#define CORSAIR_V2_WRITE_SIZE           65
#define CORSAIR_V2_PACKET_SIZE          1025

#define CORSAIR_V2_LIGHT_CTRL1          1
#define CORSAIR_V2_LIGHT_CTRL2          34          /* 0x22                             */
#define CORSAIR_V2_UPDATE_PERIOD        30000
#define CORSAIR_V2_SLEEP_PERIOD         12500ms
#define CORSAIR_V2_WRITE_PACE           2

#define CORSAIR_V2_BRIGHTNESS_MIN       0
#define CORSAIR_V2_BRIGHTNESS_MAX       0xFF

/*---------------------------------------------------------*\
| A device that has just enumerated does not answer the PID |
|   query straight away, so retry before giving up on it.   |
\*---------------------------------------------------------*/
#define CORSAIR_V2_PID_RETRIES          8
#define CORSAIR_V2_PID_RETRY_DELAY      120
#define CORSAIR_V2_PROBE_RETRIES        4
#define CORSAIR_V2_PROBE_RETRY_DELAY    25

/*---------------------------------------------------------*\
| device_index when the PID is not in the device list.      |
|   Never index the device list with it.                    |
\*---------------------------------------------------------*/
#define CORSAIR_V2_DEVICE_NOT_FOUND     0xFFFF

/*---------------------------------------------------------*\
| Checked hand-back to hardware mode: tries, pause between  |
|   them, the time limit for all of them together, well     |
|   below the release share of a normal graceful exit, and  |
|   the longest one write may block on Windows (hidapi's    |
|   default is a second)                                    |
\*---------------------------------------------------------*/
#define CORSAIR_V2_HAND_BACK_TRIES      5
#define CORSAIR_V2_HAND_BACK_PAUSE      40
#define CORSAIR_V2_HAND_BACK_LIMIT      500
#define CORSAIR_V2_HAND_BACK_WRITE      100

/*---------------------------------------------------------*\
| Host DPI: button report read timeout, so the reader       |
|   thread sees a stop request, and most pending replies    |
|   dropped before a property read                          |
\*---------------------------------------------------------*/
#define CORSAIR_V2_DPI_READ_TIMEOUT     100
#define CORSAIR_V2_DPI_DRAIN_MAX        16

enum corsair_v2_cmd
{
    CORSAIR_V2_CMD_SET                  = 0x01,     /* Command for setting values       */
    CORSAIR_V2_CMD_GET                  = 0x02,     /* Command for getting values       */
    CORSAIR_V2_CMD_STOP_TX              = 0x05,     /* Finish Transaction               */
    CORSAIR_V2_CMD_BLK_W1               = 0x06,     /* Block write packet 1             */
    CORSAIR_V2_CMD_BLK_WN               = 0x07,     /* Block write remaining packets    */
    CORSAIR_V2_CMD_START_TX             = 0x0D,     /* Start Transaction                */
};

enum corsair_v2_mode
{
    CORSAIR_V2_MODE_DIRECT              = 0x0012,
    CORSAIR_V2_MODE_STATIC              = 0x207E,
    CORSAIR_V2_MODE_FLASHING            = 0xAD4F,
    CORSAIR_V2_MODE_BREATHING           = 0xA5FA,
    CORSAIR_V2_MODE_SPECTRUM            = 0x7BFF,
    CORSAIR_V2_MODE_RAINBOW             = 0xB94C,
    CORSAIR_V2_MODE_RAIN                = 0xA07E,
    CORSAIR_V2_MODE_SPIRAL              = 0xAB87,
    CORSAIR_V2_MODE_WATERCOLOR          = 0x0022,
    CORSAIR_V2_MODE_REACTIVE            = 0xB1F9,
    CORSAIR_V2_MODE_RIPPLE              = 0x09A2,
    CORSAIR_V2_MODE_VISOR               = 0x90C0
};

enum corsair_v2_color
{
    CORSAIR_V2_COLOR_NONE               = 0x00,
    CORSAIR_V2_COLOR_SPECIFIC           = 0x01,
    CORSAIR_V2_COLOR_RANDOM             = 0x02,
    CORSAIR_V2_COLOR_UNKNOWN            = 0x03
};


class CorsairPeripheralV2Controller
{
public:
    CorsairPeripheralV2Controller(hid_device* dev_handle, const char* path, std::string name, uint16_t vid, uint16_t pid);
    virtual ~CorsairPeripheralV2Controller();

    std::string                     GetDeviceLocation();
    std::string                     GetErrorString(uint8_t err);
    std::string                     GetFirmwareString();
    std::string                     GetName();
    std::string                     GetSerialString();
    const corsair_v2_device*        GetDeviceData();
    bool                            IsDeviceSupported();
    bool                            ReleaseOnDrainExit();
    unsigned int                    GetKeyboardLayout();

    void                            SetRenderMode(corsair_v2_device_mode mode);
    void                            LightingControl(uint8_t opt1);
    void                            SetLEDs(uint8_t *data, uint16_t data_size);
    void                            UpdateHWMode(uint16_t mode, corsair_v2_color color_mode, uint8_t speed,
                                                 uint8_t direction, uint8_t brightness, std::vector<RGBColor> colors);

    void                            SetLedsDirect(std::vector<RGBColor *> colors);

    const corsair_v2_dpi_device*    GetDpiDevice();
    void                            StartHostDpi(const char* event_path);
    void                            StopHostDpi();

    bool                            NexusDpiAvailable();
    bool                            NexusDpiGetInfo(std::vector<unsigned char>& payload);
    bool                            NexusDpiSetStages(const unsigned char* payload, unsigned int size);

protected:
    virtual void                    WriteFrame(std::vector<RGBColor>& values)                       = 0;

    uint16_t                        device_index;
    std::string                     device_name;
    uint8_t                         light_ctrl          = CORSAIR_V2_LIGHT_CTRL2;
    uint8_t                         light_ctrl_reg      = 0x5F;
    uint16_t                        pkt_size            = CORSAIR_V2_WRITE_SIZE;
    unsigned int                    hand_back_limit     = CORSAIR_V2_HAND_BACK_LIMIT;

private:
    void                            ClearPacketBuffer();
    unsigned int                    GetAddress(uint8_t address);
    unsigned int                    GetAddressRetry(uint8_t address);
    bool                            SetAddress(uint8_t address, unsigned int value);
    int                             StartTransaction(uint8_t opt1);
    void                            StopTransaction(uint8_t opt1);
    int                             HandBackExchange(uint8_t cmd, uint8_t value, uint8_t* answer,
                                                     std::chrono::steady_clock::time_point deadline);
    void                            HandBackChecked();

    unsigned int                    ReadDpiProperty(uint8_t prop, bool* mismatch);
    void                            ReadDpiTable(corsair_v2_dpi_table* table);
    void                            ApplyHostDpiStage();
    void                            RedrawDpiIndicator();
    void                            ApplyDpiIndicator(std::vector<RGBColor>& values);
    void                            DpiThread();
    void                            StepDpi(int direction);

    hid_device*                     dev;

    /*---------------------------------------------------------*\
    | Held for every command transaction and for a whole frame  |
    |   write.  Recursive: a frame write and a DPI step run     |
    |   transactions that take it again.                        |
    \*---------------------------------------------------------*/
    std::recursive_mutex            cmd_mutex;

    /*---------------------------------------------------------*\
    | Host DPI state, guarded by cmd_mutex                      |
    \*---------------------------------------------------------*/
    const corsair_v2_dpi_device*    dpi_device          = nullptr;
    hid_device*                     dpi_dev             = nullptr;
    std::thread*                    dpi_thread          = nullptr;
    std::atomic<bool>               dpi_thread_run;
    int                             dpi_stage           = -1;
    unsigned int                    dpi_mask            = 0;
    unsigned int                    dpi_values[CORSAIR_V2_DPI_STAGES_MAX];
    RGBColor                        dpi_colors[CORSAIR_V2_DPI_STAGES_MAX];
    bool                            dpi_host_stages     = false;
    bool                            dpi_stages_set      = false;
    corsair_v2_dpi_table            dpi_hw_table;
    std::vector<RGBColor>           last_frame;

    uint8_t                         write_cmd           = CORSAIR_V2_WRITE_WIRED_ID;
    bool                            skip_reads          = false;
    std::string                     firmware_version;
    std::string                     location;
};
