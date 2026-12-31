CC      ?= gcc
CFLAGS  := -O3 -mcpu=native -fopenmp -Wall -Wextra
LDFLAGS := -fopenmp -lX11 -lXext -ljpeg -ldl -lm

TARGET  := opi-fps-bench

.PHONY: all install clean

all: $(TARGET)

$(TARGET): opi_visual_bench.c
	$(CC) $(CFLAGS) -o $(TARGET) opi_visual_bench.c $(LDFLAGS)

install: $(TARGET)
	install -m 0755 $(TARGET) /usr/local/bin/$(TARGET)

clean:
	rm -f $(TARGET)
