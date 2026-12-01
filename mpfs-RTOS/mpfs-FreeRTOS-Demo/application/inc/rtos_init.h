#ifndef RTOS_INIT_H
#define RTOS_INIT_H

#include "FreeRTOS.h"
#include "task.h"

/* Single entry point that installs the FreeRTOS trap handler, creates tasks,
 * and starts the scheduler (does not return under normal operation). */
void app_rtos_init_and_start(void);

/* Optional hook declarations if referenced elsewhere */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName);
void vApplicationMallocFailedHook(void);

#endif /* RTOS_INIT_H */