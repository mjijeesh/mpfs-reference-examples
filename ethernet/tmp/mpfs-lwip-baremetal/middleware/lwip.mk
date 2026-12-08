# ==============================================================================
# lwIP Stack & Applications Sources and Includes
# ==============================================================================

LWIPDIR          := middleware/lwip
LWIP_SRC_DIR     := $(LWIPDIR)/src
LWIP_CONTRIB_DIR := $(LWIPDIR)/contrib
LWIP_APP_DIR     := $(LWIP_SRC_DIR)/apps

LWIP_FREERTOS_SYS_ARCH := $(LWIP_CONTRIB_DIR)/ports/freertos/sys_arch.c

LWIP_INC_DIRS := $(LWIP_SRC_DIR) \
                 $(LWIP_SRC_DIR)/include \
                 $(LWIPDIR)/include/ipv4

 LWIP_INC_DIRS += inc/lwip

LWIP_SRCS_C := $(wildcard $(LWIP_SRC_DIR)/core/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/core/ipv4/*.c) \
               $(wildcard $(LWIP_SRC_DIR)/netif/*.c)

# FreeRTOS Implmementation of sys_arch.c and sys_arch.h
#LWIP_SRCS_C += $(LWIP_CONTRIB_DIR)/ports/freertos/sys_arch.c


LWIP_APP_C  := $(LWIP_CORE_SRCS) \
               $(LWIP_APP_DIR)/http/httpd.c \
               $(LWIP_APP_DIR)/http/fs.c \
               $(LWIP_APP_DIR)/tftp/tftp.c


# Exclude stock fs.c when using custom dynamic filesystem callbacks in web_dashboard.c
#LWIP_EXCLUDE_C := $(LWIP_APP_DIR)/http/fs.c


LWIP_SRCS_C := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_SRCS_C))
LWIP_APP_C  := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_APP_C))