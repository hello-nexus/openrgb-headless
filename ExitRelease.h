/*---------------------------------------------------------*\
| ExitRelease.h                                             |
|                                                           |
|   Pure helpers of the Nexus graceful exit: parsing the    |
|   request body, splitting its budget between the drain    |
|   and the controller release, and grouping controllers    |
|   for the release workers                                 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

/*---------------------------------------------------------*\
| Bits of the request's flags field                         |
\*---------------------------------------------------------*/
#define NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS    0x00000001u

/*---------------------------------------------------------*\
| Exit codes of a graceful exit asked to release: 4 when a  |
| release was still running at the deadline, 5 when one     |
| was left unreleased without cutting a call                |
\*---------------------------------------------------------*/
#define NEXUS_GRACEFUL_EXIT_CODE_RELEASE_CUT        4
#define NEXUS_GRACEFUL_EXIT_CODE_RELEASE_SKIPPED    5

typedef struct
{
    unsigned int                        budget_ms;
    uint32_t                            flags;
} nexus_graceful_exit_request;

static inline uint32_t NexusReadLE32(const unsigned char* data)
{
    return((uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24));
}

/*---------------------------------------------------------*\
| Body: an optional budget, then optional flags, both       |
|   little-endian uint32. A body without the flags field    |
|   asks for the drain only.                                |
\*---------------------------------------------------------*/
static inline nexus_graceful_exit_request NexusParseGracefulExitRequest(const unsigned char* data, unsigned int data_size, unsigned int default_ms, unsigned int min_ms, unsigned int max_ms)
{
    nexus_graceful_exit_request request;

    request.budget_ms   = default_ms;
    request.flags       = 0;

    if(data != nullptr && data_size >= sizeof(uint32_t))
    {
        unsigned int budget_ms = NexusReadLE32(data);

        request.budget_ms = (budget_ms < min_ms) ? min_ms : ((budget_ms > max_ms) ? max_ms : budget_ms);
    }

    if(data != nullptr && data_size >= (2 * sizeof(uint32_t)))
    {
        request.flags = NexusReadLE32(data + sizeof(uint32_t));
    }

    return(request);
}

/*---------------------------------------------------------*\
| Share of the budget kept back from the drain for the      |
|   release: none without a release, so a drain-only        |
|   request drains as before; half when either the full     |
|   release flag is set or a controller requires hand-back  |
|   on drain exit (Corsair V2 mice).                        |
\*---------------------------------------------------------*/
static inline unsigned int NexusGracefulExitReleaseReserveMs(const nexus_graceful_exit_request& request, bool has_drain_exit_release = false)
{
    if((request.flags & NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS) == 0 && !has_drain_exit_release)
    {
        return(0);
    }

    return(request.budget_ms / 2);
}

/*---------------------------------------------------------*\
| Whether a graceful exit enters controller release: either |
|   full release was requested or a controller with         |
|   ReleaseOnDrainExit() (Corsair V2 mouse) is registered.  |
\*---------------------------------------------------------*/
static inline bool NexusNeedsExitRelease(bool release_all, bool has_drain_exit_release)
{
    return(release_all || has_drain_exit_release);
}

/*---------------------------------------------------------*\
| Whether a controller is deleted during graceful exit:     |
|   every controller on a full release, or only controllers |
|   that must hand back hardware mode on every exit.        |
\*---------------------------------------------------------*/
static inline bool NexusShouldReleaseControllerOnExit(bool release_all, bool controller_release_on_drain_exit)
{
    return(release_all || controller_release_on_drain_exit);
}

/*---------------------------------------------------------*\
| Whether a controller arriving late during an exit release |
|   is deleted on registration instead of being registered. |
|   On a selective drain exit only controllers that must    |
|   hand back on drain exit are released; non-mouse devices |
|   are left untouched as before this branch.               |
\*---------------------------------------------------------*/
static inline bool NexusShouldReleaseLateController(bool releasing_for_exit, bool releasing_all_for_exit, bool controller_release_on_drain_exit)
{
    return(releasing_for_exit && NexusShouldReleaseControllerOnExit(releasing_all_for_exit, controller_release_on_drain_exit));
}

/*---------------------------------------------------------*\
| Partitions controllers into those to delete on exit and   |
|   those kept untouched, plus kept_paths: non-empty HID    |
|   detection paths still owned by a kept controller so a   |
|   released device on the same path does not drop it from  |
|   held-devices.json.                                      |
\*---------------------------------------------------------*/
template<typename T, typename ShouldReleaseFn, typename GetPathFn>
static inline void NexusPartitionControllersForExit(
    const std::vector<T>&   controllers,
    bool                    release_all,
    ShouldReleaseFn         should_release,
    GetPathFn               get_path,
    std::vector<T>&         to_release,
    std::vector<T>&         remaining,
    std::set<std::string>&  kept_paths)
{
    to_release.clear();
    remaining.clear();
    kept_paths.clear();

    for(const T& controller : controllers)
    {
        if(NexusShouldReleaseControllerOnExit(release_all, should_release(controller)))
        {
            to_release.push_back(controller);
        }
        else
        {
            remaining.push_back(controller);

            std::string path = get_path(controller);

            if(!path.empty())
            {
                kept_paths.insert(path);
            }
        }
    }
}

/*---------------------------------------------------------*\
| Release worker for a controller. Controllers in one group |
|   are deleted in order, groups in parallel: one HID path, |
|   one I2C bus (the location up to the address), or one    |
|   network or serial location. A controller with neither   |
|   gets a group of its own (unique_key).                   |
\*---------------------------------------------------------*/
static inline std::string ExitReleaseGroupKey(const std::string& detection_path, const std::string& location, const std::string& unique_key)
{
    if(!detection_path.empty())
    {
        return("hid:" + detection_path);
    }

    if(location.compare(0, 3, "I2C") == 0)
    {
        return("i2c:" + location.substr(0, location.find(',')));
    }

    if(!location.empty())
    {
        return("loc:" + location);
    }

    return("own:" + unique_key);
}

/*---------------------------------------------------------*\
| Exit code once a release was attempted: a cut release     |
|   wins over an incomplete one, which wins over the        |
|   drain's own code                                        |
\*---------------------------------------------------------*/
static inline int NexusReleaseExitCode(bool all_released, std::size_t not_started, std::size_t running, int drain_code)
{
    if(running > 0)
    {
        return(NEXUS_GRACEFUL_EXIT_CODE_RELEASE_CUT);
    }

    if(!all_released || not_started > 0)
    {
        return(NEXUS_GRACEFUL_EXIT_CODE_RELEASE_SKIPPED);
    }

    return(drain_code);
}

/*---------------------------------------------------------*\
| Detectors.released_devices: one key per object with a     |
|   non-empty location, built by NexusReleasedDeviceKey;    |
|   name and serial default to empty, anything else is      |
|   ignored                                                 |
\*---------------------------------------------------------*/
static inline std::string NexusReleasedDeviceKey(const std::string& location, const std::string& name, const std::string& serial)
{
    return(location + '\n' + name + '\n' + serial);
}

static inline std::set<std::string> NexusReleasedDevices(const nlohmann::json& detector_settings)
{
    std::set<std::string> keys;

    if(!detector_settings.is_object() || !detector_settings.contains("released_devices") || !detector_settings["released_devices"].is_array())
    {
        return(keys);
    }

    for(const nlohmann::json& device : detector_settings["released_devices"])
    {
        if(!device.is_object() || !device.contains("location") || !device["location"].is_string() || device["location"].get<std::string>().empty())
        {
            continue;
        }

        std::string name    = (device.contains("name") && device["name"].is_string()) ? device["name"].get<std::string>() : "";
        std::string serial  = (device.contains("serial") && device["serial"].is_string()) ? device["serial"].get<std::string>() : "";

        keys.insert(NexusReleasedDeviceKey(device["location"].get<std::string>(), name, serial));
    }

    return(keys);
}
