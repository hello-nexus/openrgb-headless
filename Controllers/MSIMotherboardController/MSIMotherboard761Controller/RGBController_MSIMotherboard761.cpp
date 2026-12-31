/*---------------------------------------------------------*\
| RGBController_MSIMotherboard761.cpp                       |
|                                                           |
|   RGBController for MSI Mystic Light 761-byte motherboard |
|                                                           |
|                                                           |
|   rom4ster                                    11 Jun 2025 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "RGBController_MSIMotherboard761.h"
#include "LogManager.h"

struct ZoneDescription
{
    std::string name;
    MSI_ZONE    zone_type;
};

#define NUMOF_ZONES     (sizeof(led_zones) / sizeof(ZoneDescription))

const ZoneDescription led_zones[] =
{
    ZoneDescription{ "JAF",         MSI_ZONE_JAF     },
    ZoneDescription{ "JARGB 1",     MSI_ZONE_JARGB_1 },
    ZoneDescription{ "JARGB 2",     MSI_ZONE_JARGB_2 },
    ZoneDescription{ "JARGB 3",     MSI_ZONE_JARGB_3 },
    ZoneDescription{ "IO Shield",   MSI_ZONE_J_PIPE_1 },
};

/*---------------------------------------------------------*\
| Board areas on boards that drive them through their setup |
| rows, named after the row because their place is unknown  |
\*---------------------------------------------------------*/
const ZoneDescription board_zones[] =
{
    ZoneDescription{ "JPIPE1",      MSI_ZONE_J_PIPE_1 },
    ZoneDescription{ "JPIPE3",      MSI_ZONE_J_PIPE_3 },
    ZoneDescription{ "JRGB1",       MSI_ZONE_J_RGB_1  },
};

static std::vector<const ZoneDescription*> zone_description;

static int IndexOfZoneForType(MSI_ZONE zone_type)
{
    for(std::size_t i = 0; i < zone_description.size(); ++i)
    {
        if(zone_description[i]->zone_type == zone_type)
        {
            return (int) i;
        }
    }

    return -1;
}

RGBController_MSIMotherboard761::RGBController_MSIMotherboard761
    (
    MSIMotherboard761Controller* controller_ptr
    )
{
    controller  = controller_ptr;

    name        = controller->GetDeviceName();
    vendor      = "MSI";
    type        = DEVICE_TYPE_MOTHERBOARD;
    description = "MSI Mystic Light Device (761-byte)";
    version     = controller->GetFWVersion();
    location    = controller->GetDeviceLocation();
    serial      = controller->GetSerial();

    zone_description.clear();

    const std::vector<MSI_ZONE>* supported_zones = controller->GetSupportedZones();

    for(std::size_t i = 0; i < supported_zones->size(); ++i)
    {
        for(std::size_t j = 0; j < NUMOF_ZONES; ++j)
        {
            if(led_zones[j].zone_type == (*supported_zones)[i])
            {
                zone_description.push_back(&led_zones[j]);
                break;
            }
        }
    }

    const std::vector<MSI_ZONE>& controller_board_zones = controller->GetBoardZones();

    for(std::size_t i = 0; i < controller_board_zones.size(); ++i)
    {
        for(std::size_t j = 0; j < sizeof(board_zones) / sizeof(board_zones[0]); ++j)
        {
            if(board_zones[j].zone_type == controller_board_zones[i])
            {
                zone_description.push_back(&board_zones[j]);
                break;
            }
        }
    }

    last_resizable_zone = MSI_ZONE_NONE;
    SetupModes();
    SetupZones();
    active_mode         = GetDeviceMode();
    GetDeviceConfig();
}

RGBController_MSIMotherboard761::~RGBController_MSIMotherboard761()
{
    Shutdown();

    zone_description.clear();
    delete controller;
}

int RGBController_MSIMotherboard761::GetDeviceMode()
{
    MSI_761_MODE mode = controller->GetMode();

    for(std::size_t i = 0; i < modes.size(); ++i)
    {
        if((unsigned int)mode == (unsigned int)modes[i].value)
        {
            return (int)i;
        }
    }

    return -1;
}

void RGBController_MSIMotherboard761::SetupZones()
{
    /*-----------------------------------------------------*\
    | Only set LED count on the first run                   |
    \*-----------------------------------------------------*/
    bool first_run = false;

    if(zones.size() == 0)
    {
        first_run = true;
    }

    /*-----------------------------------------------------*\
    | Clear any existing color/LED configuration            |
    \*-----------------------------------------------------*/
    leds.clear();
    colors.clear();
    zones.resize(zone_description.size());

    /*-----------------------------------------------------*\
    | Set up zones                                          |
    \*-----------------------------------------------------*/
    for(std::size_t zone_idx = 0; zone_idx < zones.size(); zone_idx++)
    {
        const ZoneDescription*  zd                      = zone_description[zone_idx];
        unsigned int            maxLeds                 = (unsigned int)controller->GetMaxDirectLeds(zd->zone_type);

        /*-------------------------------------------------*\
        | This is a fixed size zone                         |
        \*-------------------------------------------------*/
        if(((zd->zone_type != MSI_ZONE_JAF)
         && (zd->zone_type != MSI_ZONE_JARGB_1)
         && (zd->zone_type != MSI_ZONE_JARGB_2)
         && (zd->zone_type != MSI_ZONE_JARGB_3)))
        {
            zones[zone_idx].name                        = zd->name;
            zones[zone_idx].type                        = ZONE_TYPE_SINGLE;
            zones[zone_idx].flags                       = 0;
            zones[zone_idx].leds_min                    = maxLeds;
            zones[zone_idx].leds_max                    = maxLeds;
            zones[zone_idx].leds_count                  = maxLeds;
        }
        /*--------------------------------------------------\
        | This is a resizable zone on a board that does not |
        | support per-LED direct mode                       |
        \*-------------------------------------------------*/
        else if(controller->GetSupportedDirectMode() == MSIMotherboard761Controller::DIRECT_MODE_ZONE_BASED)
        {
            zones[zone_idx].name                        = zd->name;
            zones[zone_idx].type                        = ZONE_TYPE_SINGLE;
            zones[zone_idx].leds_min                    = 0;
            zones[zone_idx].leds_max                    = 30;//maxLeds;

            if(first_run)
            {
                zones[zone_idx].flags                   = ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE_EFFECTS_ONLY;
            }

            if(!(zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURED_SIZE))
            {
                zones[zone_idx].leds_count              = 0;
            }

            last_resizable_zone                         = zd->zone_type;
        }
        /*--------------------------------------------------\
        | This is a resizable zone on a board that does     |
        | support per-LED direct mode                       |
        \*-------------------------------------------------*/
        else
        {
            zones[zone_idx].leds_min                    = 0;
            zones[zone_idx].leds_max                    = maxLeds;

            if(first_run)
            {
                zones[zone_idx].flags                   = ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE
                                                        | ZONE_FLAG_MANUALLY_CONFIGURABLE_NAME
                                                        | ZONE_FLAG_MANUALLY_CONFIGURABLE_TYPE
                                                        | ZONE_FLAG_MANUALLY_CONFIGURABLE_MATRIX_MAP
                                                        | ZONE_FLAG_MANUALLY_CONFIGURABLE_SEGMENTS;
            }

            if(!(zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURED_NAME))
            {
                zones[zone_idx].name                    = zd->name;
            }

            if(!(zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURED_SIZE))
            {
                zones[zone_idx].leds_count              = 0;
            }

            if(!(zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURED_TYPE))
            {
                zones[zone_idx].type                    = ZONE_TYPE_LINEAR;
            }

            if(!(zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURED_MATRIX_MAP))
            {
                zones[zone_idx].matrix_map.width        = 0;
                zones[zone_idx].matrix_map.height       = 0;
                zones[zone_idx].matrix_map.map.resize(0);
            }

            last_resizable_zone                         = zd->zone_type;
        }

        controller->SetZoneLEDCount(zone_description[zone_idx]->zone_type, zones[zone_idx].leds_count);

        if((zones[zone_idx].flags & ZONE_FLAG_MANUALLY_CONFIGURABLE_SIZE_EFFECTS_ONLY) == 0)
        {
            for(std::size_t led_idx = 0; led_idx < zones[zone_idx].leds_count; led_idx++)
            {
                led new_led;
                new_led.name                            = zones[zone_idx].name + ", LED " + std::to_string(led_idx + 1);
                new_led.value                           = zone_description[zone_idx]->zone_type;
                leds.push_back(new_led);
            }
        }
        else if(zones[zone_idx].leds_count > 0)
        {
            led new_led;
            new_led.name                                = zones[zone_idx].name;
            new_led.value                               = zone_description[zone_idx]->zone_type;
            leds.push_back(new_led);
        }
    }

    controller->SendConfiguration();

    SetupColors();
}


void RGBController_MSIMotherboard761::DeviceConfigureZone(int zone_idx)
{
    if((std::size_t)zone_idx < zones.size())
    {
        SetupZones();

        if(zone_description[zone_idx]->zone_type == last_resizable_zone)
        {
            GetDeviceConfig();
            last_resizable_zone = MSI_ZONE_NONE;
        }
    }
}

void RGBController_MSIMotherboard761::DeviceUpdateLEDs()
{
    if(!controller->IsDirectModeActive())
    {
        return;
    }

    /*-----------------------------------------------------*\
    | An effects-only zone holds one LED in leds/colors     |
    | whatever its leds_count, so walk LEDsInZone()         |
    \*-----------------------------------------------------*/
    for(std::size_t zone_idx = 0; zone_idx < zones.size(); ++zone_idx)
    {
        for(int led_idx = (int)LEDsInZone((unsigned int)zone_idx) - 1; led_idx >= 0; led_idx--)
        {
            UpdateLed((int)zone_idx, led_idx);
        }
    }
    controller->Update(false);
}

void RGBController_MSIMotherboard761::DeviceUpdateZoneLEDs(int zone)
{
    if(!controller->IsDirectModeActive())
    {
        return;
    }

    for(int led_idx = (int)LEDsInZone((unsigned int)zone) - 1; led_idx >= 0; led_idx--)
    {
        UpdateLed(zone, led_idx);
    }
    controller->Update(false);
}

void RGBController_MSIMotherboard761::DeviceUpdateSingleLED
    (
        int led
        )
{
    if(!controller->IsDirectModeActive())
    {
        return;
    }

    int zone_index = IndexOfZoneForType((MSI_ZONE)leds[led].value);

    if(zone_index == -1)
    {
        LOG_DEBUG("[%s]: could not find zone for type %d", controller->GetDeviceName().c_str(), leds[led].value);
        return;
    }

    int led_index = led - zones[zone_index].start_idx;
    UpdateLed(zone_index, led_index);
    controller->Update(false);
}

void RGBController_MSIMotherboard761::ApplyActiveHardwareMode()
{
    if((active_mode < 0) || ((std::size_t)active_mode >= modes.size()))
    {
        return;
    }

    const mode& active = modes[active_mode];

    MSI_761_MODE  hw_mode    = (MSI_761_MODE)active.value;
    unsigned char speed      = (active.flags & MODE_FLAG_HAS_SPEED) ? (unsigned char)active.speed : 1;
    unsigned char brightness = (active.flags & MODE_FLAG_HAS_BRIGHTNESS) ? (unsigned char)active.brightness : 5;
    bool          rainbow    = (active.color_mode == MODE_COLORS_RANDOM);
    bool          direction  = (active.flags & MODE_FLAG_HAS_DIRECTION_LR) && (active.direction == MODE_DIRECTION_RIGHT);

    std::vector<Color> palette;
    palette.reserve(active.colors.size());
    for(RGBColor c : active.colors)
    {
        Color mc;
        mc.R = RGBGetRValue(c);
        mc.G = RGBGetGValue(c);
        mc.B = RGBGetBValue(c);
        palette.push_back(mc);
    }

    controller->SetBoardMode(hw_mode, speed, brightness, rainbow, direction, palette);
}

void RGBController_MSIMotherboard761::DeviceUpdateMode()
{
    if((active_mode < 0) || ((std::size_t)active_mode >= modes.size()))
    {
        return;
    }

    if(modes[active_mode].value == MSI_761_MODE_DIRECT)
    {
        controller->SetDirectMode(true);
    }
    else
    {
        controller->SetDirectMode(false);
        ApplyActiveHardwareMode();
        controller->CommitSetup(false);
    }
}

void RGBController_MSIMotherboard761::DeviceSaveMode()
{
    /*-----------------------------------------------------*\
    | Direct is never saved: the board would boot into a    |
    | mode that shows nothing until a client streams        |
    \*-----------------------------------------------------*/
    if((active_mode < 0) || ((std::size_t)active_mode >= modes.size())
    || (modes[active_mode].value == MSI_761_MODE_DIRECT))
    {
        save_mode_failed = true;
        return;
    }

    controller->SetDirectMode(false);
    ApplyActiveHardwareMode();

    if(!controller->CommitSetup(true))
    {
        save_mode_failed = true;
    }
}

unsigned int RGBController_MSIMotherboard761::GetSlowUpdateThresholdMs()
{
    return(controller->GetSlowUpdateBudgetMs());
}

void RGBController_MSIMotherboard761::SetupModes()
{
    const std::vector<RGBColor> red_default =
    {
        ToRGBColor(255, 0, 0),
    };

    const std::vector<RGBColor> flame_defaults =
    {
        ToRGBColor(255, 0,   0),
        ToRGBColor(255, 100, 0),
    };

    const std::vector<RGBColor> blue_default =
    {
        ToRGBColor(0, 0, 255),
    };

    if(controller->GetSupportedDirectMode() != MSIMotherboard761Controller::DIRECT_MODE_DISABLED)
    {
        SetupMode("Direct",
                  MSI_761_MODE_DIRECT,
                  MODE_FLAG_HAS_PER_LED_COLOR);
    }

    SetupMode("Off",
              MSI_761_MODE_OFF,
              MODE_FLAG_MANUAL_SAVE);

    SetupMode("Wave",
              MSI_761_MODE_WAVE,
              MODE_FLAG_HAS_SPEED | MODE_FLAG_HAS_BRIGHTNESS | MODE_FLAG_HAS_RANDOM_COLOR | MODE_FLAG_MANUAL_SAVE);

    SetupMode("Steady",
              MSI_761_MODE_STEADY,
              MODE_FLAG_HAS_MODE_SPECIFIC_COLOR | MODE_FLAG_HAS_BRIGHTNESS | MODE_FLAG_MANUAL_SAVE,
              1, 1, red_default);

    SetupMode("Flame",
              MSI_761_MODE_FLAME,
              MODE_FLAG_HAS_MODE_SPECIFIC_COLOR | MODE_FLAG_HAS_SPEED | MODE_FLAG_HAS_BRIGHTNESS | MODE_FLAG_MANUAL_SAVE,
              2, 2, flame_defaults);

    SetupMode("Lightning",
              MSI_761_MODE_LIGHTNING,
              MODE_FLAG_HAS_MODE_SPECIFIC_COLOR | MODE_FLAG_HAS_SPEED | MODE_FLAG_HAS_BRIGHTNESS | MODE_FLAG_MANUAL_SAVE,
              1, 1, blue_default);

    SetupMode("Meteor",
              MSI_761_MODE_METEOR,
              MODE_FLAG_HAS_MODE_SPECIFIC_COLOR | MODE_FLAG_HAS_RANDOM_COLOR | MODE_FLAG_HAS_SPEED | MODE_FLAG_HAS_BRIGHTNESS | MODE_FLAG_HAS_DIRECTION_LR | MODE_FLAG_MANUAL_SAVE,
              1, 1, red_default);
}

void RGBController_MSIMotherboard761::UpdateLed
    (
    int zone,
    int led
    )
{
    if(!controller->IsDirectModeActive())
    {
        return;
    }

    unsigned char red = RGBGetRValue(zones[zone].colors[led]);
    unsigned char grn = RGBGetGValue(zones[zone].colors[led]);
    unsigned char blu = RGBGetBValue(zones[zone].colors[led]);

    controller->SetLedColor((MSI_ZONE)(zones[zone].leds[led].value), led, red, grn, blu);
}

void RGBController_MSIMotherboard761::SetupMode
    (
    const char*                     name,
    MSI_761_MODE                    mod,
    unsigned int                    flags,
    unsigned int                    colors_min,
    unsigned int                    colors_max,
    const std::vector<RGBColor>&    default_colors
    )
{
    mode Mode;
    Mode.name       = name;
    Mode.value      = mod;
    Mode.flags      = flags;
    Mode.colors_min = colors_min;
    Mode.colors_max = colors_max;

    if(flags & MODE_FLAG_HAS_PER_LED_COLOR)
    {
        Mode.color_mode = MODE_COLORS_PER_LED;
    }
    else if(flags & MODE_FLAG_HAS_MODE_SPECIFIC_COLOR)
    {
        Mode.color_mode = MODE_COLORS_MODE_SPECIFIC;
    }
    else if(flags & MODE_FLAG_HAS_RANDOM_COLOR)
    {
        Mode.color_mode = MODE_COLORS_RANDOM;
    }
    else
    {
        Mode.color_mode = MODE_COLORS_NONE;
    }

    if(flags & MODE_FLAG_HAS_MODE_SPECIFIC_COLOR)
    {
        Mode.colors = default_colors;
        if(Mode.colors.size() < colors_min)
        {
            Mode.colors.resize(colors_min, ToRGBColor(255, 0, 0));
        }
    }

    if(flags & MODE_FLAG_HAS_DIRECTION_LR)
    {
        Mode.direction = MODE_DIRECTION_LEFT;
    }

    if(flags & MODE_FLAG_HAS_SPEED)
    {
        Mode.speed      = 1;
        Mode.speed_max  = 2;
        Mode.speed_min  = 0;
    }
    else
    {
        /*---------------------------------------------------------*\
        | For modes without speed this needs to be set to avoid     |
        | bad values in the saved profile which in turn corrupts    |
        | the brightness calculation when loading the profile       |
        \*---------------------------------------------------------*/
        Mode.speed      = 0;
        Mode.speed_max  = 0;
        Mode.speed_min  = 0;
    }

    if(flags & MODE_FLAG_HAS_BRIGHTNESS)
    {
        Mode.brightness      = 5;
        Mode.brightness_max  = 5;
        Mode.brightness_min  = 1;
    }
    else
    {
        Mode.brightness      = 5;
        Mode.brightness_max  = 5;
        Mode.brightness_min  = 5;
    }

    modes.push_back(Mode);
}

void RGBController_MSIMotherboard761::GetDeviceConfig()
{
    if(zone_description.empty())
    {
        return;
    }

    MSI_761_MODE          mode       = MSI_761_MODE_DIRECT;
    unsigned char         speed      = 1;
    unsigned char         brightness = 5;
    bool                  rainbow    = false;
    bool                  direction  = false;
    std::vector<RGBColor> row_colors;

    controller->GetMode(zone_description[0]->zone_type, mode, speed, brightness, rainbow, direction, row_colors);

    if(mode == MSI_761_MODE_DIRECT)
    {
        return;
    }

    for(std::size_t i = 0; i < modes.size(); ++i)
    {
        if((unsigned int)mode == (unsigned int)modes[i].value)
        {
            if(modes[i].flags & MODE_FLAG_HAS_SPEED)
            {
                modes[i].speed = speed;
            }
            if(modes[i].flags & MODE_FLAG_HAS_BRIGHTNESS)
            {
                modes[i].brightness = brightness;
            }
            if(modes[i].flags & MODE_FLAG_HAS_DIRECTION_LR)
            {
                modes[i].direction = direction ? MODE_DIRECTION_RIGHT : MODE_DIRECTION_LEFT;
            }
            if((modes[i].flags & MODE_FLAG_HAS_MODE_SPECIFIC_COLOR) && (modes[i].flags & MODE_FLAG_HAS_RANDOM_COLOR))
            {
                modes[i].color_mode = rainbow ? MODE_COLORS_RANDOM : MODE_COLORS_MODE_SPECIFIC;
            }
            if(modes[i].flags & MODE_FLAG_HAS_MODE_SPECIFIC_COLOR)
            {
                for(std::size_t c = 0; (c < modes[i].colors.size()) && (c < row_colors.size()); ++c)
                {
                    modes[i].colors[c] = row_colors[c];
                }
            }
            break;
        }
    }
}
