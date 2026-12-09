#ifndef LCD_H
#define LCD_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"


void lcd_init(void);

void lcd_send_command(uint8_t command);

/**/
void lcd_print(const char *str);

/* UI-only: bounded retry after a failed render; no bus scan/reallocation. */
bool lcd_begin_update(void);
esp_err_t lcd_get_status(void);

#endif // LCD_H
