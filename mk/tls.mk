# libcurl and mbedTLS for the Xbox consoles, from the same submodules every
# other target uses. Neither is forked: what the XDK lacks is supplied
# alongside in third_party/xdkcompat, and the configs live beside it.

CURL_DIR   ?= third_party/curl
MBEDTLS_DIR ?= third_party/mbedtls

CURL_SRCS := $(wildcard $(CURL_DIR)/lib/*.c) \
             $(wildcard $(CURL_DIR)/lib/vtls/*.c) \
             $(wildcard $(CURL_DIR)/lib/vauth/*.c) \
             $(wildcard $(CURL_DIR)/lib/vquic/*.c)

MBEDTLS_SRCS := $(wildcard $(MBEDTLS_DIR)/library/*.c)

# The console's half of Winsock, and mbedTLS's locks, entropy and clock.
TLS_SHIM_SRCS := third_party/xdkcompat/xenon_winsock.c \
                 src/platform/tls_xdk.cpp

TLS_SRCS := $(CURL_SRCS) $(MBEDTLS_SRCS) $(TLS_SHIM_SRCS)

# Dependency files would otherwise land inside the submodules, where their
# .gitignore does not cover them and a build looks like an edit.
TLS_DEP_DIR := build/deps-tls
$(shell mkdir -p $(TLS_DEP_DIR))

TLS_DEP_FLAGS = -MF $(TLS_DEP_DIR)/$(notdir $@).d

MBEDTLS_CONFIG_FLAGS := \
    -DMBEDTLS_USER_CONFIG_FILE='"bj-mbedtls-config.h"' \
    -I$(MBEDTLS_DIR)/include -Ithird_party -Ithird_party/xdkcompat

CURL_BUILD_FLAGS := -DHAVE_CONFIG_H -DBUILDING_LIBCURL -DCURL_STATICLIB \
                    -I$(CURL_DIR)/lib -I$(CURL_DIR)/include \
                    $(MBEDTLS_CONFIG_FLAGS)

MBEDTLS_BUILD_FLAGS := $(MBEDTLS_CONFIG_FLAGS) -I$(MBEDTLS_DIR)/library

# What a consumer needs: curl's public headers, and the shims that stand in
# for the Windows ones its headers reach for.
TLS_USE_FLAGS := -DCURL_STATICLIB -I$(CURL_DIR)/include -Ithird_party/xdkcompat
