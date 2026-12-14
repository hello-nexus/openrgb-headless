/*---------------------------------------------------------*\
| GigabyteRGBFusion2BlackwellGPUControllerDetect.cpp        |
|                                                           |
|   Detector for Gigabyte RGB Fusion 2 Blackwell GPU        |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include <stdio.h>
#include <string>
#include "DetectionManager.h"
#include "GigabyteRGBFusion2BlackwellGPUController.h"
#include "i2c_amd_gpu.h"
#include "i2c_smbus.h"
#include "LogManager.h"
#include "pci_ids.h"
#include "RGBController_GigabyteRGBFusion2BlackwellGPU.h"

#ifdef _WIN32
#include "i2c_smbus_nvapi.h"
#endif

#define GIGABYTEGPU_CONTROLLER_NAME3    "Gigabyte RGB Fusion2 Blackwell GPU"

bool TestForGigabyteRGBFusion2BlackwellGPUController(i2c_smbus_interface* bus, unsigned char address)
{
    if(bus->info.pci_vendor == AMD_GPU_VEN && !is_amd_gpu_i2c_bus(bus))
    {
        return false;
    }

    bool pass = false;
    int res, pktsz;
    const int read_sz = 4;
    const int write_sz = 64; //0x40
    uint8_t data_pkt[write_sz] = { 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint8_t data_readpkt[read_sz] = {};

    res = bus->i2c_write_block(address, write_sz, data_pkt);

    pass = true;

    pktsz = read_sz;
    res = bus->i2c_read_block(address, &pktsz, data_readpkt);

    //What we have seen returned so far...
    //GeForce RTX 5070 Ti Eagle OC 16G                          0x01 0x01 0x01 0x00
    //GeForce RTX 5070 Ti Gaming OC 16G                         0x01 0x01 0x01 0x00
    //GeForce RTX 5070 Gaming OC 12G                            0x01 0x01 0x01 0x00
    //GeForce RTX 5080 AORUS MASTER 16G                         0x01 0x01 0x01 0x10
    //Radeon RX 9070 XT GAMING OC 16G                           0x01 0x02 0x01 0x00

    if(res < 0 || data_readpkt[0] != 0x01 || (data_readpkt[1] != 0x01 && data_readpkt[1] != 0x02) || data_readpkt[2] != 0x01)
    {
        // Assemble C-string with respons for debugging
        std::string text = "";

        for(int idx = 0; idx < read_sz; ++idx)
        {
            char str[6];
            snprintf(str, 6, " 0x%02X", data_readpkt[idx]);
            text.append(str);
        }

        LOG_DEBUG("[%s] at address 0x%02X invalid. Expected 0x01 0x01/0x02 0x01 [0x*] but received:%s", GIGABYTEGPU_CONTROLLER_NAME3, address, text.c_str());
        pass = false;
    }

    return(pass);
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name, uint8_t led_zones)
{
    DetectedControllers detected_controllers;

    // Check for RGB Fusion2 controller
    if(TestForGigabyteRGBFusion2BlackwellGPUController(bus, i2c_addr))
    {
        RGBFusion2BlackwellGPUController*     controller     = new RGBFusion2BlackwellGPUController(bus, i2c_addr, name, led_zones);
        RGBController_RGBFusion2BlackwellGPU* rgb_controller = new RGBController_RGBFusion2BlackwellGPU(controller, led_zones);

        detected_controllers.push_back(rgb_controller);
    }

    return(detected_controllers);
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_SINGLE_ZONE));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_GAMING_LAYOUT));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellWaterforceLayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_WATERFORCE_LAYOUT));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusWaterforceLayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_WATERFORCE_LAYOUT));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusMaster5080LayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5080_LAYOUT));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusMaster5090DV2IceLayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5090D_V2_ICE_LAYOUT));
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusMaster5080IceLayoutGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5080_ICE_LAYOUT));
}

/*---------------------------------------------------------*\
| Diagnostic address scan, gated to the AORUS GeForce RTX   |
| 5070 MASTER 12G (10DE:2F04, 1458:4175). The card answers  |
| nothing at 0x75 on NvAPI port 1, so this walks every NvAPI|
| I2C port and every 7-bit address and logs what ACKs.      |
| Every log line starts with [gbt5070-scan].                |
|                                                           |
| Reads only, except the two detect probes (Blackwell and   |
| legacy RGB Fusion 2), which are sent only to ACKing       |
| addresses 0x70-0x77. Nothing else is ever written.        |
\*---------------------------------------------------------*/
#ifdef _WIN32

#define GBT5070_SCAN_TAG            "[gbt5070-scan]"
#define GBT5070_SCAN_FIRST_ADDR     0x08
#define GBT5070_SCAN_LAST_ADDR      0x77
#define GBT5070_SCAN_PORT_COUNT     8
#define GBT5070_SCAN_PORT_BUDGET_MS 20000
#define GBT5070_SCAN_PROBE_FIRST    0x70
#define GBT5070_SCAN_PROBE_LAST     0x77

static std::string GBT5070ScanHex(const uint8_t* data, int size)
{
    std::string text;

    for(int idx = 0; idx < size; ++idx)
    {
        char str[6];
        snprintf(str, 6, "%02X ", data[idx]);
        text.append(str);
    }

    return(text);
}

static bool GBT5070ScanBlackwellMatch(int res, const uint8_t* rd)
{
    return(res >= 0 && rd[0] == 0x01 && (rd[1] == 0x01 || rd[1] == 0x02) && rd[2] == 0x01);
}

static bool GBT5070ScanLegacyMatch(int res, const uint8_t* rd)
{
    return(res >= 0 && rd[0] == 0xAB && !(rd[1] == 0xAB && rd[2] == 0xAB && rd[3] == 0xAB));
}

static void GBT5070ScanDumpAck(i2c_smbus_nvapi* nv, uint8_t port, uint8_t addr, bool* blackwell_match, bool* legacy_match)
{
    uint8_t rd[4]       = {};
    uint8_t reg_val     = 0;
    std::string regs;
    int     res;

    *blackwell_match    = false;
    *legacy_match       = false;

    /*-----------------------------------------------------*\
    | Plain 4 byte read, the size the detect probes read    |
    \*-----------------------------------------------------*/
    res = nv->DiagRead(port, addr, -1, 4, rd);
    LOG_WARNING("%s port %d addr 0x%02X plain read(4) status %d: %s", GBT5070_SCAN_TAG, port, addr, res, GBT5070ScanHex(rd, 4).c_str());

    /*-----------------------------------------------------*\
    | Register bytes 0x00-0x1F, one read each               |
    \*-----------------------------------------------------*/
    for(int reg = 0; reg < 0x20; ++reg)
    {
        reg_val = 0;
        res     = nv->DiagRead(port, addr, reg, 1, &reg_val);

        if(res == 0)
        {
            char str[6];
            snprintf(str, 6, "%02X ", reg_val);
            regs.append(str);
        }
        else
        {
            regs.append("-- ");
        }
    }

    LOG_WARNING("%s port %d addr 0x%02X regs 00-1F: %s", GBT5070_SCAN_TAG, port, addr, regs.c_str());

    if(addr < GBT5070_SCAN_PROBE_FIRST || addr > GBT5070_SCAN_PROBE_LAST)
    {
        return;
    }

    /*-----------------------------------------------------*\
    | The two existing detect probes, same bytes the        |
    | Blackwell and legacy detectors already send           |
    \*-----------------------------------------------------*/
    i2c_smbus_interface* bus = nv;
    nv->SetPort(port);

    uint8_t bw_pkt[64]      = { 0x10, 0x01 };
    uint8_t bw_rd[4]        = {};
    int     bw_sz           = 4;
    int     bw_wres         = bus->i2c_write_block(addr, 64, bw_pkt);
    int     bw_rres         = bus->i2c_read_block(addr, &bw_sz, bw_rd);

    *blackwell_match = GBT5070ScanBlackwellMatch(bw_rres, bw_rd);
    LOG_WARNING("%s port %d addr 0x%02X blackwell probe write %d read %d: %s match=%d", GBT5070_SCAN_TAG, port, addr, bw_wres, bw_rres, GBT5070ScanHex(bw_rd, 4).c_str(), *blackwell_match ? 1 : 0);

    uint8_t lg_pkt[8]       = { 0xAB, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint8_t lg_rd[4]        = {};
    int     lg_sz           = 4;
    int     lg_wres         = bus->i2c_write_block(addr, 8, lg_pkt);
    int     lg_rres         = bus->i2c_read_block(addr, &lg_sz, lg_rd);

    *legacy_match = GBT5070ScanLegacyMatch(lg_rres, lg_rd);
    LOG_WARNING("%s port %d addr 0x%02X legacy 0xAB probe write %d read %d: %s match=%d", GBT5070_SCAN_TAG, port, addr, lg_wres, lg_rres, GBT5070ScanHex(lg_rd, 4).c_str(), *legacy_match ? 1 : 0);

    nv->SetPort(1);
}

struct GBT5070ScanResult
{
    bool    done        = false;
    bool    found       = false;
    uint8_t port        = 1;
    uint8_t addr        = 0x75;
};

static GBT5070ScanResult gbt5070_scan;

static void GBT5070RunScan(i2c_smbus_nvapi* nv)
{
    std::chrono::steady_clock::time_point total_start = std::chrono::steady_clock::now();
    int total_acks = 0;

    LOG_WARNING("%s start on %s, ports 0-%d, addresses 0x%02X-0x%02X", GBT5070_SCAN_TAG, nv->info.device_name, GBT5070_SCAN_PORT_COUNT - 1, GBT5070_SCAN_FIRST_ADDR, GBT5070_SCAN_LAST_ADDR);

    for(uint8_t port = 0; port < GBT5070_SCAN_PORT_COUNT; ++port)
    {
        std::chrono::steady_clock::time_point port_start = std::chrono::steady_clock::now();
        std::string acks;
        int ack_count = 0;
        int probed    = 0;

        for(int addr = GBT5070_SCAN_FIRST_ADDR; addr <= GBT5070_SCAN_LAST_ADDR; ++addr)
        {
            if(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - port_start).count() > GBT5070_SCAN_PORT_BUDGET_MS)
            {
                LOG_WARNING("%s port %d budget exceeded after %d addresses, skipping the rest", GBT5070_SCAN_TAG, port, probed);
                break;
            }

            uint8_t byte = 0;
            probed++;

            if(nv->DiagRead(port, (uint8_t)addr, -1, 1, &byte) == 0)
            {
                char str[8];
                snprintf(str, 8, "0x%02X ", addr);
                acks.append(str);
                ack_count++;
                LOG_WARNING("%s ACK port %d addr 0x%02X first byte 0x%02X", GBT5070_SCAN_TAG, port, addr, byte);

                bool bw = false;
                bool lg = false;
                GBT5070ScanDumpAck(nv, port, (uint8_t)addr, &bw, &lg);

                if(bw && !gbt5070_scan.found)
                {
                    gbt5070_scan.found = true;
                    gbt5070_scan.port  = port;
                    gbt5070_scan.addr  = (uint8_t)addr;
                }
            }
        }

        total_acks += ack_count;
        LOG_WARNING("%s port %d summary: %d ACK of %d probed in %lld ms: %s", GBT5070_SCAN_TAG, port, ack_count, probed, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - port_start).count(), acks.c_str());
    }

    nv->SetPort(1);

    LOG_WARNING("%s done, %d ACK total in %lld ms, blackwell match: %s", GBT5070_SCAN_TAG, total_acks, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - total_start).count(), gbt5070_scan.found ? "yes" : "no");

    gbt5070_scan.done = true;
}

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusMaster5070ScanGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    i2c_smbus_nvapi* nv = dynamic_cast<i2c_smbus_nvapi*>(bus);

    if(nv == NULL)
    {
        LOG_WARNING("%s bus %s is not an NvAPI bus, scan skipped", GBT5070_SCAN_TAG, bus->info.device_name);
        return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5080_LAYOUT));
    }

    if(!gbt5070_scan.done)
    {
        GBT5070RunScan(nv);
    }

    if(!gbt5070_scan.found)
    {
        return(DetectedControllers());
    }

    LOG_WARNING("%s using blackwell match at port %d addr 0x%02X with the 5080 MASTER layout", GBT5070_SCAN_TAG, gbt5070_scan.port, gbt5070_scan.addr);

    nv->SetPort(gbt5070_scan.port);

    DetectedControllers detected = DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, gbt5070_scan.addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5080_LAYOUT);

    if(detected.empty())
    {
        nv->SetPort(1);
    }

    return(detected);
}

#else

DetectedControllers DetectGigabyteRGBFusion2BlackwellAorusMaster5070ScanGPUControllers(i2c_smbus_interface* bus, uint8_t i2c_addr, const std::string& name)
{
    return(DetectGigabyteRGBFusion2BlackwellGPUControllers(bus, i2c_addr, name, RGB_FUSION2_BLACKWELL_GPU_AORUS_MASTER_5080_LAYOUT));
}

#endif

/*---------------------------------------------------------*\
|  Nvidia GPUs                                              |
\*---------------------------------------------------------*/
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5060 Ti Aero OC",                   DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5060TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5060TI_AERO_OC_16G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5060 Ti Gaming OC",                 DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5060TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5060TI_GAMING_OC_16G_SUB_DEV,                 0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Aero OC",                      DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5070_AERO_OC_12G_SUB_DEV,                     0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Eagle OC",                     DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5070_EAGLE_OC_12G_SUB_DEV,                    0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Eagle OC ICE",                 DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5070_EAGLE_OC_ICE_12G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Gaming OC",                    DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5070_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5070_GAMING_OC_12G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Ti Eagle OC",                  DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5070TI_EAGLE_OC_16G_SUB_DEV,                  0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Ti Eagle OC ICE",              DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5070TI_EAGLE_OC_ICE_16G_SUB_DEV,              0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Ti Aero OC",                   DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5070TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5070TI_AERO_OC_16G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5070 Ti Gaming OC",                 DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5070TI_DEV,       GIGABYTE_SUB_VEN, GIGABYTE_RTX5070TI_GAMING_OC_16G_SUB_DEV,                 0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5080 Aero OC",                      DetectGigabyteRGBFusion2BlackwellSingleZoneGPUControllers,                      NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5080_AERO_OC_16G_SUB_DEV,                     0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5080 Gaming OC",                    DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5080_GAMING_OC_16G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5070 MASTER",                 DetectGigabyteRGBFusion2BlackwellAorusMaster5070ScanGPUControllers,             NVIDIA_VEN,     NVIDIA_RTX5070_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5070_MASTER_12G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5080 MASTER",                 DetectGigabyteRGBFusion2BlackwellAorusMaster5080LayoutGPUControllers,           NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5080_MASTER_16G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5080 XTREME WATERFORCE",      DetectGigabyteRGBFusion2BlackwellAorusWaterforceLayoutGPUControllers,           NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5080_XTREME_WATERFORCE_16G_SUB_DEV,     0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5080 XTREME WATERFORCE",            DetectGigabyteRGBFusion2BlackwellWaterforceLayoutGPUControllers,                NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5080_XTREME_WATERFORCE_16G_SUB_DEV,           0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5080 MASTER ICE",             DetectGigabyteRGBFusion2BlackwellAorusMaster5080IceLayoutGPUControllers,        NVIDIA_VEN,     NVIDIA_RTX5080_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5080_MASTER_ICE_16G_SUB_DEV,            0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5090 Gaming OC",                    DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5090_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5090_GAMING_OC_32G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5090 XTREME WATERFORCE",            DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5090_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5090_XTREME_WATERFORCE_32G_SUB_DEV,           0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte GeForce RTX 5090 XTREME WATERFORCE WB",         DetectGigabyteRGBFusion2BlackwellWaterforceLayoutGPUControllers,                NVIDIA_VEN,     NVIDIA_RTX5090_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_RTX5090_XTREME_WATERFORCE_WB_32G_SUB_DEV,        0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5090 MASTER",                 DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5090_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5090_MASTER_32G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5090 MASTER ICE",             DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    NVIDIA_VEN,     NVIDIA_RTX5090_DEV,         GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5090_MASTER_ICE_32G_SUB_DEV,            0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS GeForce RTX 5090 D V2 MASTER ICE",        DetectGigabyteRGBFusion2BlackwellAorusMaster5090DV2IceLayoutGPUControllers,     NVIDIA_VEN,     NVIDIA_RTX5090D_V2_DEV,     GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RTX5090D_V2_MASTER_ICE_24G_SUB_DEV,        0x75);

/*---------------------------------------------------------*\
|  AMD GPUs                                                 |
\*---------------------------------------------------------*/
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9060 GAMING OC 8G",                   DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI44_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9060XT_GAMING_OC_8G_SUB_DEV,                   0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9060 XT GAMING",                      DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI44_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9060XT_GAMING_16G_SUB_DEV,                     0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9060 XT GAMING OC",                   DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI44_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9060XT_GAMING_OC_16G_SUB_DEV,                  0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9060 XT GAMING OC ICE 16G",           DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI44_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9060XT_GAMING_OC_ICE_16G_SUB_DEV,              0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9070 GRE GAMING OC 12G",              DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9070_GRE_GAMING_OC_12G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte AORUS Radeon RX 9070 XT Elite",                 DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_AORUS_RX9070XT_ELITE_16G_SUB_DEV,                0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9070 XT GAMING OC",                   DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9070XT_GAMING_OC_16G_SUB_DEV,                  0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9070 XT GAMING OC ICE",               DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9070XT_GAMING_OC_ICE_16G_SUB_DEV,              0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9070 XT GAMING",                      DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9070XT_GAMING_16G_SUB_DEV,                     0x75);
REGISTER_I2C_PCI_DETECTOR("Gigabyte Radeon RX 9070 GAMING OC",                      DetectGigabyteRGBFusion2BlackwellGamingLayoutGPUControllers,                    AMD_GPU_VEN,    AMD_NAVI48_DEV,             GIGABYTE_SUB_VEN, GIGABYTE_RX9070_GAMING_OC_16G_SUB_DEV,                    0x75);
