

#ifndef BOARD_H
#define BOARD_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"

// Define GPIO pins for LEDs
#define BOARD_LED_1_GPIO GPIO_NUM_6
#define BOARD_LED_2_GPIO GPIO_NUM_7
#define BOARD_LED_3_GPIO GPIO_NUM_16
#define BOARD_LED_4_GPIO GPIO_NUM_17
#define BOARD_LED_5_GPIO GPIO_NUM_18

//

<<<<<<< HEAD
#define UART_BAUD_RATE   921600 // Binary sample link; console uses native USB.
=======
#define UART_BAUD_RATE   921600 // Match the console during initial CH343 testing.
>>>>>>> aff1158eabb383b61bd4ed212d178e51f36d27e8
#define RX_BUF_SIZE      1024

// Initial UART pipeline resource settings (bench validation required).
#define UART_RX_EVENT_QUEUE_SIZE     32
#define UART_RX_FIFO_FULL_THRESHOLD  17
#define UART_RX_TIMEOUT_SYMBOLS      2
#define UART_RX_TASK_STACK_SIZE      4096
#define UART_UI_TASK_STACK_SIZE      4096
#define UART_RX_TASK_PRIORITY        10
#define UART_UI_TASK_PRIORITY        4

// ESP32-S3 UART0 connected to the CH343 USB-to-UART bridge.
#define UART_TX_PIN      GPIO_NUM_43
#define UART_RX_PIN      GPIO_NUM_44

// Default I2C master port
#define I2C_DRIVER_MASTER_PORT_DEFAULT    I2C_NUM_0

// Pins for SCL and SDA. These can be overridden in the application code.
#define I2C_DRIVER_SCL_IO_DEFAULT         GPIO_NUM_9
#define I2C_DRIVER_SDA_IO_DEFAULT         GPIO_NUM_8


#endif // BOARD_H
