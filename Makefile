CC      ?= gcc
CFLAGS  ?= -O3 -Wall -Wextra -Isrc
LDFLAGS ?= -ldl -lpthread -lutil -lm

PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin

TARGET  := lcd-hat-desktop
SRCS    := src/main.c src/st7789.c src/vt100.c src/emu_libretro.c src/x11_mirror.c
OBJS    := $(SRCS:.c=.o)

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

src/%.o: src/%.c src/config.h src/font5x7.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJS)

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	install -m 0755 scripts/turnmeup $(DESTDIR)$(BINDIR)/turnmeup
	install -m 0755 scripts/gbc $(DESTDIR)$(BINDIR)/gbc
	ln -sfn $(BINDIR)/gbc $(DESTDIR)$(BINDIR)/gba
	install -m 0755 scripts/lcd-resolution $(DESTDIR)$(BINDIR)/lcd-resolution
	install -d $(DESTDIR)/etc/systemd/system
	install -m 0644 systemd/lcd-hat-desktop.service $(DESTDIR)/etc/systemd/system/lcd-hat-desktop.service
	@if [ ! -f $(DESTDIR)/etc/default/lcd-hat-desktop ]; then \
		install -d $(DESTDIR)/etc/default; \
		install -m 0644 systemd/lcd-hat-desktop.default $(DESTDIR)/etc/default/lcd-hat-desktop; \
	fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)
	rm -f $(DESTDIR)$(BINDIR)/turnmeup
	rm -f $(DESTDIR)$(BINDIR)/gbc
	rm -f $(DESTDIR)$(BINDIR)/gba
	rm -f $(DESTDIR)$(BINDIR)/lcd-resolution
	rm -f $(DESTDIR)/etc/systemd/system/lcd-hat-desktop.service
