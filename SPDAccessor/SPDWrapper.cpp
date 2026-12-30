/*---------------------------------------------------------*\
| SPDWrapper.cpp                                            |
|                                                           |
|   Wrapper for DRAM modules using SPD information          |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "SPDMutex.h"
#include "SPDWrapper.h"

/*---------------------------------------------------------*\
| Each read holds the bus and the global SMBus mutex for    |
| all of its bytes, so a busy mutex fails the whole read    |
| before any byte and never yields a partial ID. After one  |
| refused wait the module stays unreadable                  |
\*---------------------------------------------------------*/

SPDWrapper::SPDWrapper(const SPDWrapper &wrapper)
{
    if(wrapper.accessor != nullptr)
    {
        this->accessor = wrapper.accessor->copy();
    }
    this->bus = wrapper.bus;
    this->unreadable = wrapper.unreadable;
    this->addr = wrapper.addr;
    this->mem_type = wrapper.mem_type;

    /*-----------------------------------------------------*\
    | Keep the JEDEC ID already read, so a copy cannot      |
    | disagree with the original                            |
    \*-----------------------------------------------------*/
    this->jedec_id_val = wrapper.jedec_id_val;
}

SPDWrapper::SPDWrapper(const SPDDetector &detector)
{
    this->bus = detector.smbus();
    this->addr = detector.spd_address();
    this->mem_type = detector.memory_type();

    /*-----------------------------------------------------*\
    | Allocate a new accessor                               |
    \*-----------------------------------------------------*/
    this->accessor = SPDAccessor::for_memory_type(this->mem_type, detector.smbus(), this->addr);

    /*-----------------------------------------------------*\
    | Read the JEDEC ID and cache its value                 |
    | This saves a significant amount of time over reading  |
    | the JEDEC ID each time it is accessed                 |
    \*-----------------------------------------------------*/
    jedec_id_val = read_jedec_id();
}

uint16_t SPDWrapper::read_jedec_id()
{
    if(accessor == nullptr || unreadable)
    {
        return 0x0000;
    }

    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        unreadable = true;
        return 0x0000;
    }

    return accessor->jedec_id();
}

SPDWrapper::~SPDWrapper()
{
    delete accessor;
}

SPDMemoryType SPDWrapper::memory_type()
{
    if(mem_type <= SPD_UNKNOWN)
    {
        return(mem_type);
    }
    else
    {
        return(SPD_UNKNOWN);
    }
}

uint8_t SPDWrapper::address()
{
    return this->addr;
}

int SPDWrapper::index()
{
    return this->addr - 0x50;
}

uint16_t SPDWrapper::jedec_id()
{
    return jedec_id_val;
}

std::string SPDWrapper::part_number()
{
    if(accessor == nullptr || unreadable)
    {
        return std::string();
    }

    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        unreadable = true;
        return std::string();
    }

    return accessor->part_number();
}

uint8_t SPDWrapper::manufacturer_data(uint16_t index)
{
    if(accessor == nullptr)
    {
        return 0x00;
    }

    /*-----------------------------------------------------*\
    | 0xFF, as a failed byte read returns, matches no DRAM  |
    | detector's manufacturer bytes                         |
    \*-----------------------------------------------------*/
    if(unreadable)
    {
        return 0xFF;
    }

    ScopedTransferLock transfer_lock(bus);
    ScopedSmbusMutex guard;
    if(!guard.is_acquired())
    {
        unreadable = true;
        return 0xFF;
    }

    return accessor->manufacturer_data(index);
}

/*---------------------------------------------------------*\
| Helper functions for easier collection handling.          |
\*---------------------------------------------------------*/

bool is_jedec_in_slots(std::vector<SPDWrapper> &slots, uint16_t jedec_id)
{
    /*-----------------------------------------------------*\
    | Search through all SPD slots to see if any have the   |
    | desired JEDEC ID                                      |
    \*-----------------------------------------------------*/
    for(SPDWrapper &slot : slots)
    {
        if(slot.jedec_id() == jedec_id)
        {
            return true;
        }
    }
    return false;
}

std::vector<SPDWrapper*> slots_with_jedec(std::vector<SPDWrapper> &slots, uint16_t jedec_id)
{
    std::vector<SPDWrapper*> matching_slots;

    /*-----------------------------------------------------*\
    | Search through all SPD slots and build a list of all  |
    | slots matching the desired JEDEC ID                   |
    \*-----------------------------------------------------*/
    for(SPDWrapper &slot : slots)
    {
        if(slot.jedec_id() == jedec_id)
        {
            matching_slots.push_back(&slot);
        }
    }

    return matching_slots;
}
