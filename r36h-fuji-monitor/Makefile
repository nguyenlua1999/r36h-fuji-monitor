CC := gcc
CFLAGS := -O2 -Wall -Wextra -std=c99 $(shell pkg-config --cflags sdl2)
LDFLAGS := $(shell pkg-config --libs sdl2) -ldl -lm -lpthread

TARGET := fuji-monitor
SRCS := main.c ptp_fuji.c
HDRS := ptp_fuji.h font8x8.h

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

clean:
	rm -f $(TARGET)
