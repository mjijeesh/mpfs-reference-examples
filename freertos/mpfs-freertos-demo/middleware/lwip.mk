# ==============================================================================
# lwIP Stack & Applications Sources and Includes
# ==============================================================================

LWIPDIR := middleware/lwip

LWIP_INC_DIRS := $(LWIPDIR) \
                 $(LWIPDIR)/include \
                 $(LWIPDIR)/port \
                 $(LWIPDIR)/port/arch

LWIP_SRCS_C := $(wildcard $(LWIPDIR)/core/*.c) \
               $(wildcard $(LWIPDIR)/core/ipv4/*.c) \
               $(wildcard $(LWIPDIR)/core/ipv6/*.c) \
               $(wildcard $(LWIPDIR)/api/*.c) \
               $(wildcard $(LWIPDIR)/netif/*.c) \
               $(wildcard $(LWIPDIR)/port/arch/*.c)

LWIP_APP_C := $(LWIPDIR)/apps/http/httpd.c \
              $(wildcard $(LWIPDIR)/apps/tftp/*.c) \
              $(wildcard $(LWIPDIR)/apps/lwiperf/*.c)

# Exclude stock fs.c when using custom dynamic filesystem callbacks in web_dashboard.c
LWIP_EXCLUDE_C := $(LWIPDIR)/apps/http/fs.c

LWIP_SRCS_C := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_SRCS_C))
LWIP_APP_C  := $(filter-out $(LWIP_EXCLUDE_C),$(LWIP_APP_C))