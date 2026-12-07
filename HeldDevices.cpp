/*---------------------------------------------------------*\
| HeldDevices.cpp                                           |
|                                                           |
|   The HID devices this daemon took into software control  |
|   through a driver that can hand them back                |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "HeldDevices.h"

using json = nlohmann::json;

void HeldDevices::Load(const json* document)
{
    held.clear();
    released.clear();

    if(document == nullptr || !document->is_object() || !document->contains("devices") || !(*document)["devices"].is_object())
    {
        migrating = true;
        return;
    }

    migrating = false;

    for(json::const_iterator entry = (*document)["devices"].begin(); entry != (*document)["devices"].end(); entry++)
    {
        if(entry.value().is_string())
        {
            held[entry.key()] = entry.value().get<std::string>();
        }
    }
}

json HeldDevices::ToJson() const
{
    json document;

    document["version"] = 1;
    document["devices"] = json::object();

    for(const std::pair<const std::string, std::string>& entry : held)
    {
        document["devices"][entry.first] = entry.second;
    }

    return(document);
}

bool HeldDevices::Mark(const std::string& path, const std::string& detector)
{
    std::map<std::string, std::string>::iterator entry = held.find(path);

    if(entry != held.end() && entry->second == detector)
    {
        return(false);
    }

    held[path] = detector;

    return(true);
}

bool HeldDevices::Forget(const std::string& path)
{
    return(held.erase(path) > 0);
}

bool HeldDevices::TakeForRelease(const std::string& path, bool* changed)
{
    *changed = false;

    if(released.count(path) > 0)
    {
        return(false);
    }

    bool listed = (held.erase(path) > 0);

    *changed = listed;

    if(!listed && !migrating)
    {
        return(false);
    }

    released.insert(path);

    return(true);
}

bool HeldDevices::IsMigrating() const
{
    return(migrating);
}
