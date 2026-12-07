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

#include <map>
#include <set>
#include <string>
#include <nlohmann/json.hpp>

class HeldDevices
{
public:
    /*-----------------------------------------------------*\
    | A missing file means no daemon of this version ran    |
    | before, so nothing records what the previous one      |
    | held: every matching device is released once in this  |
    | process instead. An unreadable file is treated the    |
    | same way.                                             |
    \*-----------------------------------------------------*/
    void            Load(const nlohmann::json* document);
    nlohmann::json  ToJson() const;

    /*-----------------------------------------------------*\
    | Each returns whether the persisted list changed       |
    \*-----------------------------------------------------*/
    bool            Mark(const std::string& path, const std::string& detector);
    bool            Forget(const std::string& path);

    /*-----------------------------------------------------*\
    | Whether a device whose detector is now disabled must  |
    | be handed back. A path is handed back at most once    |
    | per process, and its entry is consumed.               |
    \*-----------------------------------------------------*/
    bool            TakeForRelease(const std::string& path, bool* changed);

    bool            IsMigrating() const;

private:
    std::map<std::string, std::string>  held;
    std::set<std::string>               released;
    bool                                migrating   = false;
};
