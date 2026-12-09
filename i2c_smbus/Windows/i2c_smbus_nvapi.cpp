/*---------------------------------------------------------*\
| i2c_smbus_nvapi.cpp                                       |
|                                                           |
|   Nvidia NvAPI I2C driver                                 |
|                                                           |
|   Adam Honse (CalcProgrammer1)                21 Feb 2020 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "i2c_smbus_nvapi.h"
#include "LogManager.h"

i2c_smbus_nvapi::i2c_smbus_nvapi(NV_PHYSICAL_GPU_HANDLE handle)
{
    this->handle = handle;
}

/*---------------------------------------------------------*\
| Callers hold i2c_smbus_xfer_mutex, which also guards the  |
| failure counters. The first failures are logged one by    |
| one, later ones as a count at most once per interval.     |
\*---------------------------------------------------------*/
#define NVAPI_I2C_FAILURES_LOGGED_INDIVIDUALLY  5
#define NVAPI_I2C_FAILURE_SUMMARY_INTERVAL      std::chrono::seconds(60)

void i2c_smbus_nvapi::LogFailure(NV_STATUS ret, char read_write, u8 addr, int reg)
{
    const char* op = (read_write == I2C_SMBUS_WRITE) ? "write" : "read";
    char        reg_str[8];

    if(reg < 0)
    {
        snprintf(reg_str, sizeof(reg_str), "none");
    }
    else
    {
        snprintf(reg_str, sizeof(reg_str), "0x%02X", reg);
    }

    failure_count++;

    if(failure_count <= NVAPI_I2C_FAILURES_LOGGED_INDIVIDUALLY)
    {
        LOG_WARNING("[%s] %s failed: NvAPI status %d, address 0x%02X, register %s", info.device_name, op, (int)ret, addr, reg_str);
        last_failure_report = std::chrono::steady_clock::now();
        return;
    }

    failures_suppressed++;

    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    if(now - last_failure_report >= NVAPI_I2C_FAILURE_SUMMARY_INTERVAL)
    {
        LOG_WARNING("[%s] %u more NvAPI I2C failures since last report, %u total (latest: %s status %d, address 0x%02X, register %s)", info.device_name, failures_suppressed, failure_count, op, (int)ret, addr, reg_str);
        failures_suppressed = 0;
        last_failure_report = now;
    }
}

void i2c_smbus_nvapi::SetPort(u8 new_port)
{
    port = new_port;
}

u8 i2c_smbus_nvapi::GetPort()
{
    return(port);
}

/*---------------------------------------------------------*\
| Read-only transfer on an explicit port, bypassing the     |
| failure log. reg < 0 does a plain read with no register   |
| pointer write. Returns the NvAPI status, 0 on ACK.        |
\*---------------------------------------------------------*/
s32 i2c_smbus_nvapi::DiagRead(u8 diag_port, u8 addr, int reg, int size, u8* data)
{
    unsigned int unknown = 0;
    NV_I2C_INFO_V3 i2c_data;
    uint8_t reg_byte = (uint8_t)reg;

    i2c_data.i2c_reg_address = (reg < 0) ? NULL : &reg_byte;
    i2c_data.reg_addr_size   = (reg < 0) ? 0 : 1;
    i2c_data.data            = data;
    i2c_data.size            = size;
    i2c_data.is_ddc_port     = 0;
    i2c_data.port_id         = diag_port;
    i2c_data.is_port_id_set  = 1;
    i2c_data.i2c_speed       = 0xFFFF;
    i2c_data.i2c_speed_khz   = NV_I2C_SPEED::NVAPI_I2C_SPEED_DEFAULT;
    i2c_data.i2c_dev_address = (addr << 1);

    return(NvAPI_I2CReadEx(handle, &i2c_data, &unknown));
}

s32 i2c_smbus_nvapi::i2c_smbus_xfer(u8 addr, char read_write, u8 command, int mode, i2c_smbus_data* data)
{
    NV_STATUS ret;
    unsigned int unknown = 0;
    NV_I2C_INFO_V3 i2c_data;
    uint8_t data_buf[I2C_SMBUS_BLOCK_MAX];
    uint8_t chip_addr;

    // Set up chip register address to command, one byte in length
    chip_addr = command;
    i2c_data.i2c_reg_address = &chip_addr;
    i2c_data.reg_addr_size = 1;

    // Set up data buffer, zero bytes in length
	i2c_data.data = data_buf;
	i2c_data.size = 0;

    // Always use GPU port 1 - this is where RGB controllers are attached
	i2c_data.is_ddc_port = 0;
    i2c_data.port_id = port;
	i2c_data.is_port_id_set = 1;

    // Use default speed
	i2c_data.i2c_speed = 0xFFFF;
	i2c_data.i2c_speed_khz = NV_I2C_SPEED::NVAPI_I2C_SPEED_DEFAULT;

    // Load device address
    i2c_data.i2c_dev_address = (addr << 1);

	switch (mode)
	{
    case I2C_SMBUS_BYTE:
        // One byte of data with no register address
        i2c_data.reg_addr_size = 0;
        data_buf[0] = command;
        i2c_data.size = 1;
        break;

    case I2C_SMBUS_BYTE_DATA:
        // One byte of data with one byte of register address
        data_buf[0] = data->byte;
        i2c_data.size = 1;
        break;

    case I2C_SMBUS_WORD_DATA:
        // One word of data with one byte of register address
        data_buf[0] = (data->word & 0x00ff);
        data_buf[1] = (data->word & 0xff00) >> 8;
        i2c_data.size = 2;
        break;

    case I2C_SMBUS_BLOCK_DATA:
        data_buf[0] = data->block[0];
        memcpy(&data_buf[1], &(data->block[1]), data->block[0]);
        i2c_data.size = data->block[0] + 1;
        break;

    case I2C_SMBUS_I2C_BLOCK_DATA:
        memcpy(&data_buf[0], &(data->block[1]), data->block[0]);
        i2c_data.size = data->block[0];
        break;

    // Not supported
    case I2C_SMBUS_QUICK:
        return -1;
        break;

	default:
        return -1;
    }

    // Perform read or write
    if(read_write == I2C_SMBUS_WRITE)
    {
        ret = NvAPI_I2CWriteEx(handle, &i2c_data, &unknown);
    }
    else
    {
        ret = NvAPI_I2CReadEx(handle, &i2c_data, &unknown);

        switch (mode)
        {
        case I2C_SMBUS_BYTE:
        case I2C_SMBUS_BYTE_DATA:
            data->byte = i2c_data.data[0];
            break;

        case I2C_SMBUS_WORD_DATA:
            data->word = (i2c_data.data[0] | (i2c_data.data[1] << 8));
            break;

        case I2C_SMBUS_BLOCK_DATA:
        case I2C_SMBUS_I2C_BLOCK_DATA:
            data->block[0] = i2c_data.size;
            memcpy( &(data->block[1]), i2c_data.data, i2c_data.size);
            break;

        default:
            break;
        }
    }

    if(ret != 0)
    {
        LogFailure(ret, read_write, addr, command);
    }

    return(ret);
}

s32 i2c_smbus_nvapi::i2c_xfer(u8 addr, char read_write, int* size, u8* data)
{
    NV_STATUS ret;
    unsigned int unknown = 0;
    NV_I2C_INFO_V3 i2c_data;

    i2c_data.i2c_reg_address = NULL;
    i2c_data.reg_addr_size = 0;

    // Set up data buffer, zero bytes in length
	i2c_data.data = data;
	i2c_data.size = *size;

    // Always use GPU port 1 - this is where RGB controllers are attached
	i2c_data.is_ddc_port = 0;
    i2c_data.port_id = port;
	i2c_data.is_port_id_set = 1;

    // Use default speed
	i2c_data.i2c_speed = 0xFFFF;
	i2c_data.i2c_speed_khz = NV_I2C_SPEED::NVAPI_I2C_SPEED_DEFAULT;

    // Load device address
    i2c_data.i2c_dev_address = (addr << 1);

    // Perform read or write
    if(read_write == I2C_SMBUS_WRITE)
    {
        ret = NvAPI_I2CWriteEx(handle, &i2c_data, &unknown);
    }
    else
    {
        ret = NvAPI_I2CReadEx(handle, &i2c_data, &unknown);

        *size = i2c_data.size;
        memcpy(data, i2c_data.data, i2c_data.size);
    }

    if(ret != 0)
    {
        LogFailure(ret, read_write, addr, -1);
    }

    return(ret);
}

#include "DetectionManager.h"

bool i2c_smbus_nvapi_detect()
{
    static NV_PHYSICAL_GPU_HANDLE   gpu_handles[64];
    static NV_S32                   gpu_count = 0;
    NV_U32                          device_id;
    NV_U32                          ext_device_id;
    NV_STATUS                       res;
    NV_U32                          revision_id;
    NV_U32                          sub_system_id;

    NvAPI_Initialize();

    NvAPI_EnumPhysicalGPUs(gpu_handles, &gpu_count);

    for(NV_S32 gpu_idx = 0; gpu_idx < gpu_count; gpu_idx++)
    {
        i2c_smbus_nvapi * nvapi_bus = new i2c_smbus_nvapi(gpu_handles[gpu_idx]);

        snprintf(nvapi_bus->info.device_name, 512, "Nvidia NvAPI I2C on GPU %d", gpu_idx);

        res = NvAPI_GPU_GetPCIIdentifiers(gpu_handles[gpu_idx], &device_id, &sub_system_id, &revision_id, &ext_device_id);

        if (res == 0)
        {
            nvapi_bus->info.pci_device           = device_id >> 16;
            nvapi_bus->info.pci_vendor           = device_id & 0xffff;
            nvapi_bus->info.pci_subsystem_device = sub_system_id >> 16;
            nvapi_bus->info.pci_subsystem_vendor = sub_system_id & 0xffff;
            nvapi_bus->info.port_id              = 1;
        }

        DetectionManager::get()->RegisterI2CBus(nvapi_bus);
    }

    return(true);
}   /* DetectNvAPII2CBuses() */

REGISTER_I2C_BUS_DETECTOR(i2c_smbus_nvapi_detect);
