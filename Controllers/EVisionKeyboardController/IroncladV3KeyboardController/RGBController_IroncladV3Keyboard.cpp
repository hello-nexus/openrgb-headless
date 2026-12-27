/*---------------------------------------------------------*\
| RGBController_IroncladV3Keyboard.cpp                      |
|                                                           |
|   RGBController for the Designed By GG Ironclad V3        |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "RGBControllerKeyNames.h"
#include "RGBController_IroncladV3Keyboard.h"

/*---------------------------------------------------------*\
| Slots the maker's app colors on the ISO model, counted    |
| row by row over the matrix                                |
\*---------------------------------------------------------*/
static const struct
{
    unsigned int    slot;
    const char*     name;
} ironclad_v3_keys[] =
{
    {   0, KEY_EN_ESCAPE                },
    {   2, KEY_EN_F1                    },
    {   3, KEY_EN_F2                    },
    {   4, KEY_EN_F3                    },
    {   5, KEY_EN_F4                    },
    {   6, KEY_EN_F5                    },
    {   7, KEY_EN_F6                    },
    {   8, KEY_EN_F7                    },
    {   9, KEY_EN_F8                    },
    {  10, KEY_EN_F9                    },
    {  11, KEY_EN_F10                   },
    {  12, KEY_EN_F11                   },
    {  13, KEY_EN_F12                   },
    {  14, KEY_EN_PRINT_SCREEN          },
    {  15, KEY_EN_SCROLL_LOCK           },
    {  16, KEY_EN_PAUSE_BREAK           },
    {  17, "Key: Calculator"            },
    {  18, KEY_EN_MEDIA_MUTE            },
    {  19, KEY_EN_MEDIA_VOLUME_DOWN     },
    {  20, KEY_EN_MEDIA_VOLUME_UP       },
    {  21, KEY_EN_BACK_TICK             },
    {  22, KEY_EN_1                     },
    {  23, KEY_EN_2                     },
    {  24, KEY_EN_3                     },
    {  25, KEY_EN_4                     },
    {  26, KEY_EN_5                     },
    {  27, KEY_EN_6                     },
    {  28, KEY_EN_7                     },
    {  29, KEY_EN_8                     },
    {  30, KEY_EN_9                     },
    {  31, KEY_EN_0                     },
    {  32, KEY_EN_MINUS                 },
    {  33, KEY_EN_EQUALS                },
    {  34, KEY_EN_BACKSPACE             },
    {  35, KEY_EN_INSERT                },
    {  36, KEY_EN_HOME                  },
    {  37, KEY_EN_PAGE_UP               },
    {  38, KEY_EN_NUMPAD_LOCK           },
    {  39, KEY_EN_NUMPAD_DIVIDE         },
    {  40, KEY_EN_NUMPAD_TIMES          },
    {  41, KEY_EN_NUMPAD_MINUS          },
    {  42, KEY_EN_TAB                   },
    {  43, KEY_EN_Q                     },
    {  44, KEY_EN_W                     },
    {  45, KEY_EN_E                     },
    {  46, KEY_EN_R                     },
    {  47, KEY_EN_T                     },
    {  48, KEY_EN_Y                     },
    {  49, KEY_EN_U                     },
    {  50, KEY_EN_I                     },
    {  51, KEY_EN_O                     },
    {  52, KEY_EN_P                     },
    {  53, KEY_EN_LEFT_BRACKET          },
    {  54, KEY_EN_RIGHT_BRACKET         },
    {  56, KEY_EN_DELETE                },
    {  57, KEY_EN_END                   },
    {  58, KEY_EN_PAGE_DOWN             },
    {  59, KEY_EN_NUMPAD_7              },
    {  60, KEY_EN_NUMPAD_8              },
    {  61, KEY_EN_NUMPAD_9              },
    {  62, KEY_EN_NUMPAD_PLUS           },
    {  63, KEY_EN_CAPS_LOCK             },
    {  64, KEY_EN_A                     },
    {  65, KEY_EN_S                     },
    {  66, KEY_EN_D                     },
    {  67, KEY_EN_F                     },
    {  68, KEY_EN_G                     },
    {  69, KEY_EN_H                     },
    {  70, KEY_EN_J                     },
    {  71, KEY_EN_K                     },
    {  72, KEY_EN_L                     },
    {  73, KEY_EN_SEMICOLON             },
    {  74, KEY_EN_QUOTE                 },
    {  75, KEY_EN_POUND                 },
    {  76, KEY_EN_ISO_ENTER             },
    {  80, KEY_EN_NUMPAD_4              },
    {  81, KEY_EN_NUMPAD_5              },
    {  82, KEY_EN_NUMPAD_6              },
    {  84, KEY_EN_LEFT_SHIFT            },
    {  85, KEY_EN_ISO_BACK_SLASH        },
    {  86, KEY_EN_Z                     },
    {  87, KEY_EN_X                     },
    {  88, KEY_EN_C                     },
    {  89, KEY_EN_V                     },
    {  90, KEY_EN_B                     },
    {  91, KEY_EN_N                     },
    {  92, KEY_EN_M                     },
    {  93, KEY_EN_COMMA                 },
    {  94, KEY_EN_PERIOD                },
    {  95, KEY_EN_FORWARD_SLASH         },
    {  97, KEY_EN_RIGHT_SHIFT           },
    {  99, KEY_EN_UP_ARROW              },
    { 101, KEY_EN_NUMPAD_1              },
    { 102, KEY_EN_NUMPAD_2              },
    { 103, KEY_EN_NUMPAD_3              },
    { 104, KEY_EN_NUMPAD_ENTER          },
    { 105, KEY_EN_LEFT_CONTROL          },
    { 106, KEY_EN_LEFT_WINDOWS          },
    { 107, KEY_EN_LEFT_ALT              },
    { 111, KEY_EN_SPACE                 },
    { 115, KEY_EN_RIGHT_ALT             },
    { 116, KEY_EN_RIGHT_WINDOWS         },
    { 117, KEY_EN_RIGHT_FUNCTION        },
    { 118, KEY_EN_RIGHT_CONTROL         },
    { 119, KEY_EN_LEFT_ARROW            },
    { 120, KEY_EN_DOWN_ARROW            },
    { 121, KEY_EN_RIGHT_ARROW           },
    { 123, KEY_EN_NUMPAD_0              },
    { 124, KEY_EN_NUMPAD_PERIOD         },
};

#define IRONCLAD_V3_KEY_COUNT   (sizeof(ironclad_v3_keys) / sizeof(ironclad_v3_keys[0]))

/**------------------------------------------------------------------*\
    @name Designed By GG Ironclad V3
    @category Keyboard
    @type USB
    @save :x:
    @direct :white_check_mark:
    @effects :x:
    @detectors DetectIroncladV3Keyboard
    @comment Live colors only. The keyboard's own settings and stored
      colors are never written.
\*-------------------------------------------------------------------*/

RGBController_IroncladV3Keyboard::RGBController_IroncladV3Keyboard(IroncladV3KeyboardController* controller_ptr)
{
    controller  = controller_ptr;

    name        = controller->GetName();
    vendor      = "Designed By GG";
    type        = DEVICE_TYPE_KEYBOARD;
    description = "Designed By GG Ironclad V3 Keyboard";
    location    = controller->GetLocation();

    mode Direct;
    Direct.name       = "Direct";
    Direct.value      = 0;
    Direct.flags      = MODE_FLAG_HAS_PER_LED_COLOR;
    Direct.color_mode = MODE_COLORS_PER_LED;
    modes.push_back(Direct);

    SetupZones();
}

RGBController_IroncladV3Keyboard::~RGBController_IroncladV3Keyboard()
{
    Shutdown();

    delete controller;
}

void RGBController_IroncladV3Keyboard::SetupZones()
{
    unsigned int matrix[IRONCLAD_V3_KEY_SLOTS];

    for(unsigned int slot = 0; slot < IRONCLAD_V3_KEY_SLOTS; slot++)
    {
        matrix[slot] = 0xFFFFFFFF;
    }

    for(unsigned int key = 0; key < IRONCLAD_V3_KEY_COUNT; key++)
    {
        led new_led;
        new_led.name    = ironclad_v3_keys[key].name;
        new_led.value   = ironclad_v3_keys[key].slot;
        leds.push_back(new_led);

        matrix[ironclad_v3_keys[key].slot] = key;
    }

    zone keyboard_zone;
    keyboard_zone.name          = ZONE_EN_KEYBOARD;
    keyboard_zone.type          = ZONE_TYPE_MATRIX;
    keyboard_zone.leds_count    = IRONCLAD_V3_KEY_COUNT;
    keyboard_zone.leds_min      = keyboard_zone.leds_count;
    keyboard_zone.leds_max      = keyboard_zone.leds_count;
    keyboard_zone.matrix_map.Set(IRONCLAD_V3_MATRIX_HEIGHT, IRONCLAD_V3_MATRIX_WIDTH, matrix);
    zones.push_back(keyboard_zone);

    SetupColors();
}

void RGBController_IroncladV3Keyboard::DeviceUpdateLEDs()
{
    std::vector<RGBColor> slot_colors(IRONCLAD_V3_KEY_SLOTS, 0);

    for(size_t led_idx = 0; led_idx < leds.size(); led_idx++)
    {
        slot_colors[leds[led_idx].value] = colors[led_idx];
    }

    controller->SetColors(slot_colors);
}

void RGBController_IroncladV3Keyboard::DeviceUpdateZoneLEDs(int /*zone*/)
{
    DeviceUpdateLEDs();
}

void RGBController_IroncladV3Keyboard::DeviceUpdateSingleLED(int /*led*/)
{
    DeviceUpdateLEDs();
}

void RGBController_IroncladV3Keyboard::DeviceUpdateMode()
{
    /*-----------------------------------------------------*\
    | Direct is the only mode and needs no packet           |
    \*-----------------------------------------------------*/
}

void RGBController_IroncladV3Keyboard::DeviceSaveMode()
{
    /*-----------------------------------------------------*\
    | Nothing is ever saved to this keyboard                |
    \*-----------------------------------------------------*/
}
