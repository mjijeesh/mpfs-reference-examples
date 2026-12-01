# ==============================================================================
# FreeRTOS Kernel & RISC-V Port Sources and Includes
# ==============================================================================

FREERTOS_DIR := middleware/FreeRTOS

FREERTOS_INC_DIRS := $(FREERTOS_DIR)/include \
                     $(FREERTOS_DIR)/portable/GCC/RISC-V \
                     $(FREERTOS_DIR)/portable/GCC/RISC-V/chip_specific_extensions/RISCV_MTIME_CLINT_no_extensions

FREERTOS_SRCS_C := $(wildcard $(FREERTOS_DIR)/*.c) \
                   $(FREERTOS_DIR)/portable/MemMang/heap_4.c \
                   $(FREERTOS_DIR)/portable/GCC/RISC-V/port.c

FREERTOS_SRCS_ASM := $(FREERTOS_DIR)/portable/GCC/RISC-V/portASM.S

CFLAGS += -DportasmHANDLE_INTERRUPT=handle_m_ext_interrupt

