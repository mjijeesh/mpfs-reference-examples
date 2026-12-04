/* uart_task.h */
#ifndef UART_TASK_H
#define UART_TASK_H

/**
 * @brief Transmits a null-terminated string over the primary console UART (`APP_UART`).
 *
 * @param s Null-terminated string to send (ignored if `NULL`).
 */
void uart_task_puts(const char *s);

/**
 * @brief Prints the interactive CLI help menu and active network service summary.
 */
void uart_task_print_help(void);

/**
 * @brief Non-blocking UART CLI poll handler; echoes input, parses lines, and dispatches commands.
 */
void uart_task_poll(void);

#endif /* UART_TASK_H */