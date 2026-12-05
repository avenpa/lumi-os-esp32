#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_
// Lumi in QEMU (lumi_qemu_board.cc): screen size of the bread-compact-wifi-lcd build (CONFIG_LCD_ST7789_240X320) and audio rates.
#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define DISPLAY_WIDTH   240
#define DISPLAY_HEIGHT  320
#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_NC
#define BOOT_BUTTON_GPIO GPIO_NUM_0

#endif
