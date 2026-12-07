#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "drivers/8258/flash.h"
#include "uart.h"
#include "main.h"

void init_uart(void)
{
	gpio_set_func(TXD, AS_GPIO);
	gpio_set_output_en(TXD, 1);
	gpio_write(TXD, 1);
	gpio_set_func(RXD, AS_GPIO);
	gpio_set_input_en(RXD, 1);
	gpio_set_output_en(RXD, 0);
	gpio_setup_up_down_resistor(RXD, PM_PIN_PULLUP_1M);

	uart_gpio_set(UART_TX_PB1, UART_RX_PA0);
	uart_reset();
	uart_init(12, 15, PARITY_NONE, STOP_BIT_ONE); // baud rate: 115200
	uart_dma_enable(0, 0);
	dma_chn_irq_enable(0, 0);
	uart_irq_enable(0, 0);
	uart_ndma_irq_triglevel(0, 0);
}

_attribute_ram_code_ void puts(const char* str) 
{
	while (*str != '\0')
	{
		uint16_t guard = 1000;
		uart_ndma_send_byte(*str);
		while (uart_tx_is_busy() && guard--)
		{
			sleep_us(10);
		}
		str++;
	}
}