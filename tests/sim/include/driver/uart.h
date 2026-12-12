/* The host link. The panel's UART0 sits behind the board's CH343P; here the bytes come from the supervisor
 * (tests/virtual_panel.py), which owns the pseudo-terminal the host opens. The 8 KB receive buffer is modelled:
 * bytes that arrive while it is full are dropped and counted (uart_rx_dropped), as on the chip. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
typedef int uart_port_t;
typedef void *QueueHandle_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t uart_driver_install(uart_port_t port, int rx_buffer_size, int tx_buffer_size, int queue_size,
                              QueueHandle_t *queue, int intr_alloc_flags);
esp_err_t uart_get_buffered_data_len(uart_port_t port, size_t *size);
int uart_read_bytes(uart_port_t port, void *buf, uint32_t length, TickType_t ticks_to_wait);
int uart_write_bytes(uart_port_t port, const void *src, size_t size);
#ifdef __cplusplus
}
#endif
