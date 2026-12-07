/*---------------------------------------------------------*\
| HeldDevices.h                                             |
|                                                           |
|   The HID devices this daemon took into software control  |
|   through a driver that can hand them back, persisted so  |
|   that a later daemon can release one an earlier daemon   |
|   never released (killed before its destructors ran)      |
|   once its detector is disabled                           |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <nlohmann/json.hpp>

/*---------------------------------------------------------*\
| Bounds on the list: a path not seen for this long is      |
| dropped (paths can change between enumerations), the      |
| oldest go first past the entry cap, and a held device's   |
| last-seen time is rewritten at most this often            |
\*---------------------------------------------------------*/
#define HELD_DEVICES_MAX_AGE_S              (30 * 24 * 60 * 60)
#define HELD_DEVICES_MAX_ENTRIES            64
#define HELD_DEVICES_SEEN_REFRESH_S         (24 * 60 * 60)

typedef std::function<bool(const nlohmann::json&)> HeldDevicesSaver;

class HeldDevices
{
public:
    /*-----------------------------------------------------*\
    | Every change is written through the saver at once.    |
    | Without one, changes stay in memory.                  |
    \*-----------------------------------------------------*/
    void            SetSaver(HeldDevicesSaver new_saver);

    /*-----------------------------------------------------*\
    | A missing or unreadable list holds nothing: only a    |
    | device a daemon of ours recorded is ever released     |
    \*-----------------------------------------------------*/
    void            Load(const nlohmann::json* document, int64_t now_s);
    nlohmann::json  ToJson() const;

    void            Mark(const std::string& path, const std::string& detector, int64_t now_s);
    void            Forget(const std::string& path);

    /*-----------------------------------------------------*\
    | Whether a device whose detector is now disabled must  |
    | be handed back: only a listed one, at most once per   |
    | process, and only once its removal from the list is   |
    | saved, so a list that cannot be written never causes  |
    | a release in every later process                      |
    \*-----------------------------------------------------*/
    bool            TakeForRelease(const std::string& path);

    std::size_t     Size() const;

private:
    struct entry
    {
        std::string                     detector;
        int64_t                         seen_s;
    };

    bool            Save();
    void            Prune(int64_t now_s);

    std::map<std::string, entry>        held;
    std::set<std::string>               released;
    HeldDevicesSaver                    saver;
};
