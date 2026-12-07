/*---------------------------------------------------------*\
| HeldDevices.cpp                                           |
|                                                           |
|   The HID devices this daemon took into software control  |
|   through a driver that can hand them back                |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <algorithm>
#include <vector>
#include "HeldDevices.h"

using json = nlohmann::json;

void HeldDevices::SetSaver(HeldDevicesSaver new_saver)
{
    saver = new_saver;
}

void HeldDevices::Load(const json* document, int64_t now_s)
{
    held.clear();
    released.clear();

    if(document == nullptr || !document->is_object() || !document->contains("devices") || !(*document)["devices"].is_object())
    {
        return;
    }

    for(json::const_iterator item = (*document)["devices"].begin(); item != (*document)["devices"].end(); item++)
    {
        const json& value = item.value();

        if(value.is_object() && value.contains("detector") && value["detector"].is_string()
                             && value.contains("seen") && value["seen"].is_number_integer())
        {
            entry held_entry;

            held_entry.detector = value["detector"].get<std::string>();
            held_entry.seen_s   = value["seen"].get<int64_t>();

            held[item.key()]    = held_entry;
        }
    }

    std::size_t loaded = held.size();

    Prune(now_s);

    if(held.size() != loaded)
    {
        Save();
    }
}

json HeldDevices::ToJson() const
{
    json document;

    document["version"] = 2;
    document["devices"] = json::object();

    for(const std::pair<const std::string, entry>& item : held)
    {
        document["devices"][item.first]["detector"] = item.second.detector;
        document["devices"][item.first]["seen"]     = item.second.seen_s;
    }

    return(document);
}

void HeldDevices::Mark(const std::string& path, const std::string& detector, int64_t now_s)
{
    std::map<std::string, entry>::iterator item = held.find(path);

    if(item != held.end() && item->second.detector == detector && (now_s - item->second.seen_s) < HELD_DEVICES_SEEN_REFRESH_S)
    {
        return;
    }

    entry held_entry;

    held_entry.detector = detector;
    held_entry.seen_s   = now_s;

    held[path]          = held_entry;

    Prune(now_s);
    Save();
}

void HeldDevices::Forget(const std::string& path)
{
    if(held.erase(path) > 0)
    {
        Save();
    }
}

bool HeldDevices::TakeForRelease(const std::string& path)
{
    std::map<std::string, entry>::iterator item = held.find(path);

    if(released.count(path) > 0 || item == held.end())
    {
        return(false);
    }

    entry taken = item->second;

    held.erase(item);
    released.insert(path);

    /*-----------------------------------------------------*\
    | Put back when the removal is not saved, so a later    |
    | save cannot drop an entry whose device was never      |
    | released                                              |
    \*-----------------------------------------------------*/
    if(!Save())
    {
        held[path] = taken;
        return(false);
    }

    return(true);
}

std::size_t HeldDevices::Size() const
{
    return(held.size());
}

bool HeldDevices::Save()
{
    if(!saver)
    {
        return(true);
    }

    return(saver(ToJson()));
}

void HeldDevices::Prune(int64_t now_s)
{
    for(std::map<std::string, entry>::iterator item = held.begin(); item != held.end();)
    {
        if((now_s - item->second.seen_s) > HELD_DEVICES_MAX_AGE_S)
        {
            item = held.erase(item);
        }
        else
        {
            item++;
        }
    }

    while(held.size() > HELD_DEVICES_MAX_ENTRIES)
    {
        std::map<std::string, entry>::iterator oldest = std::min_element(held.begin(), held.end(),
            [](const std::pair<const std::string, entry>& a, const std::pair<const std::string, entry>& b)
            {
                return(a.second.seen_s < b.second.seen_s);
            });

        held.erase(oldest);
    }
}
