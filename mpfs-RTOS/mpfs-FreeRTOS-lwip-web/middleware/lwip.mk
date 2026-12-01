# ==============================================================================
# lwIP Stack & Applications Sources and Includes
# ==============================================================================

LWIPDIR  := middleware/lwip

LWIP_SRC_DIR := middleware/lwip/src

LWIP_CONTRIB_DIR := middleware/lwip/contrib

LWIP_APP_DIR := middleware/lwip/src/apps

LWIP_INC_DIRS := $(LWIP_SRC_DIR) \
                 $(LWIP_SRC_DIR)/include \
                 $(LWIP_SRC_DIR)/port \
                 $(LWIP_CONTRIB_DIR)/ports/freertos/include

LWIP_SRCS_C := $(wildcard $(LWIP_SRC_DIR)/core/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/core/ipv4/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/core/ipv6/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/api/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/netif/*.c)

# FreeRTOS Implmementation of sys_arch.c and sys_arch.h
LWIP_SRCS_C += $(LWIP_CONTRIB_DIR)/ports/freertos/sys_arch.c

LWIP_APP_C := $(LWIP_APP_DIR)/http/httpd.c \
              $(wildcard $(LWIP_APP_DIR)/tftp/*.c) \
              $(wildcard $(LWIP_APP_DIR)/lwiperf/*.c)

# Exclude stock fs.c when using custom dynamic filesystem callbacks in web_dashboard.c
LWIP_EXCLUDE_C := $(LWIP_APP_DIR)/http/fs.c

LWIP_SRCS_C := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_SRCS_C))
LWIP_APP_C  := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_APP_C))