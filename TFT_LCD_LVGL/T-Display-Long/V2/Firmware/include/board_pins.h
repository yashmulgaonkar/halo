#pragma once

// LilyGO T-Display-S3-Long, native portrait 180 x 640.
// Display pins match the board examples. V2: the sensors share the touch / PMU
// I2C bus (GPIO15/10, Wire1). The ring is on U0TXD; Serial is USB CDC so it is free.

#define HALO_LCD_W 180
#define HALO_LCD_H 640

#define PIN_LCD_CS 12
#define PIN_LCD_SCK 17
#define PIN_LCD_D0 13
#define PIN_LCD_D1 18
#define PIN_LCD_D2 21
#define PIN_LCD_D3 14
#define PIN_LCD_RST 16
#define PIN_LCD_BL 1

#define PIN_TOUCH_SDA 15
#define PIN_TOUCH_SCL 10
#define PIN_TOUCH_IRQ 11

#define PIN_I2C_SDA 15
#define PIN_I2C_SCL 10

#define PIN_RING 43
#define RING_LED_COUNT 12

#define PIN_BOOT 0
