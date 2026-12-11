# Bare-metal SSD1306 driver for STM32F1

A driver for a 128×64 SSD1306 OLED over I2C, written from raw registers. No HAL, no CMSIS drivers, no `malloc`.

## Features

- Polling I2C1 master driver with timeouts and error reporting
- Bus recovery (clock pulses, STOP, peripheral reset) for a stuck bus or false `BUSY`
- 1 KB framebuffer: draw in RAM, then send the frame in one transfer
- Pixels, lines, rectangles and scalable 5×7 ASCII text
- Contrast and screen orientation control
- Small bump allocator in place of the C library heap

## Hardware

| OLED | STM32F1 |
|------|---------|
| VCC  | 3.3 V   |
| GND  | GND     |
| SCL  | PB6     |
| SDA  | PB7     |

- **Pull-ups:** SCL and SDA need pull-up resistors to 3.3 V (4.7 kΩ is typical) if your module does not include them.
- **Address:** `0x3C` (7-bit).
- **Clock:** the timing values assume an 8 MHz APB1 clock (HSI, the reset default). Bus speed is 100 kHz.

If you change the system clock, update `CR2`, `CCR` and `TRISE` in `i2c_configure()`.

## Layout

```
.
├── I2c_driver/       I2C1 register-level driver
├── ssd1306_driver/   display commands, framebuffer, graphics, font
└── dump_heap/        bump allocator
```

The project also uses its own vector table and linker script.

## Quick start

```c
#include "ssd1306_driver.h"

int main(void) {
    start_ssd1306();              // heap buffers, I2C and display init

    ssd1306_clear_fb();
    draw_string(0, 0, "Hello STM32", 2, 1);
    ssd1306_draw_rectangle_empty(0, 24, 20, 128);   // x, y, height, width
    draw_string(4, 30, "bare metal", 1, 1);
    ssd1306_update();             // nothing shows until this call

    while (1) {
    }
}
```

## API

The origin `(0, 0)` is the top-left corner. `color` is `1` for on and `0` for off.

| Function | Description |
|----------|-------------|
| `start_ssd1306()` | Initialize the buffers, I2C and the display. Call once, first. |
| `ssd1306_update()` | Send the framebuffer to the display. |
| `ssd1306_clear_fb()` | Clear the framebuffer. |
| `ssd1306_draw_pixel(x, y, color)` | Set or clear one pixel. Off-screen pixels are ignored. |
| `ssd1306_draw_horizental_line(x, y, length, thikness, color)` | Horizontal line. Draws only when `color == 1`. |
| `ssd1306_draw_verticale_line(x, y, length, thikness, color)` | Vertical line. `color` is currently ignored (always on). |
| `ssd1306_draw_rectangle_empty(x, y, hight, width)` | 1 px outline; the inside is cleared. |
| `draw_char(x, y, c, scale, color)` | One printable ASCII character. The background is left as is. |
| `draw_string(x, y, str, scale, color)` | A string, advancing `6 * scale` pixels per character. |
| `set_brightness(level)` | Contrast level `0` to `7`. |
| `horizontale_flip(direction)` | Segment remap, `0` or `1` (default `1`). |
| `vertical_flip(direction)` | COM scan direction, `0` (default) or `1` (flipped). |

A horizontal flip applies to data sent afterwards, so call `ssd1306_update()` after it.

## Error handling

Each transfer stores its result in the packet's `last_error`:

| Value | Meaning |
|-------|---------|
| `NO_ERR` | Success |
| `AF_ERR` | No acknowledge: check wiring and address |
| `ARLO_ERR` | Arbitration lost |
| `OVR_ERR` | Overrun / underrun |
| `BERR_ERR` | Bus error, **or a timeout** |

The drawing and update functions return nothing, and each new transfer overwrites `last_error`.

## Debugging

Connect `arm-none-eabi-gdb` through your GDB server (OpenOCD, `st-util`, ...) and inspect:

```gdb
print dbg_fail_count
print/x dbg_sr1
print/x dbg_flag
```

`dbg_flag` shows where the last failure happened:

- plain flag number: an I2C error while waiting for that flag
- flag number `| 0x100`: timeout while waiting for that flag
- `0x200`: bus stayed `BUSY` before START

## Known limitations

- `allocate_dumb()` does not re-enable interrupts after a successful allocation.
- The allocator cannot free single blocks. `destroy_dumb()` resets the whole heap.
- Transfers block the CPU. A full frame takes roughly 90 ms at 100 kHz, so about 10 frames per second at most.
- `draw_string()` does not wrap lines, and its 8-bit `x` overflows on very long strings, drawing over the left side.
