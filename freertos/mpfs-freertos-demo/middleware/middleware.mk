# ==============================================================================
# Middleware Selection & Aggregation (FreeRTOS, lwIP)
# ==============================================================================
# Toggle middleware components on the command line or in a target/board mk:
#   make ENABLE_FREERTOS=1 ENABLE_LWIP=1
#   make ENABLE_FREERTOS=1 ENABLE_LWIP=0   (RTOS only)
#   make ENABLE_FREERTOS=0 ENABLE_LWIP=1   (lwIP without FreeRTOS)

ENABLE_LWIP     ?= 0
ENABLE_FREERTOS ?= 1

MIDDLEWARE_INC_DIRS :=
MIDDLEWARE_SRCS_C   :=
MIDDLEWARE_SRCS_ASM :=

# ------------------------------------------------------------------------------
# 1. FreeRTOS Kernel & RISC-V Port
# ------------------------------------------------------------------------------
ifeq ($(ENABLE_FREERTOS),1)
    include middleware/freertos.mk

    MIDDLEWARE_INC_DIRS += $(FREERTOS_INC_DIRS)
    MIDDLEWARE_SRCS_C   += $(FREERTOS_SRCS_C)
    MIDDLEWARE_SRCS_ASM += $(FREERTOS_SRCS_ASM)
endif

# ------------------------------------------------------------------------------
# 2. lwIP Stack
# ------------------------------------------------------------------------------
ifeq ($(ENABLE_LWIP),1)
    include middleware/lwip.mk

    MIDDLEWARE_INC_DIRS += $(LWIP_INC_DIRS)
    MIDDLEWARE_SRCS_C   += $(LWIP_SRCS_C) $(LWIP_APP_C)
endif
