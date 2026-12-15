# SPDX-License-Identifier: MIT
# Standalone QNX 8.0 x86_64 build for the MINDWIRE codelab.
# Source ~/qnx-hackathon/qnx800/qnxsdp-env.sh before running make.

QCC    ?= qcc
TARGET ?= gcc_ntox86_64
CFLAGS := -V$(TARGET) -std=c11 -D_QNX_SOURCE -O2 \
          -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes
BUILD  := build/x86_64
BINS   := $(BUILD)/cl_server $(BUILD)/cl_client $(BUILD)/cl_jail

.PHONY: all clean

all: $(BINS)

$(BUILD)/%: %.c proto.h
	@mkdir -p $(BUILD)
	$(QCC) $(CFLAGS) $< -o $@

clean:
	rm -rf build
