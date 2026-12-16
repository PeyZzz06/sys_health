CC       ?= cc
MUSL_CC  ?= musl-gcc
CFLAGS   ?= -O2 -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2
LDFLAGS  ?=
PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin

TARGET   := sys_health
STATIC   := sys_health-static
SRC      := sys_health.c

.PHONY: all static analyze test test-static install clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

static: $(SRC)
	$(MUSL_CC) -Os -static -s -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -o $(STATIC) $<
	@ls -lh $(STATIC)

analyze: $(SRC)
	$(CC) $(CFLAGS) -fanalyzer -c -o /dev/null $<

test: $(TARGET)
	./$(TARGET) --no-color
	./$(TARGET) --json --check load,mem,disk
	./$(TARGET) --nagios -a
	@set +e; ./$(TARGET) --check disk --disk-warn 1 --disk-crit 2 --nagios; rc=$$?; echo "exit=$$rc"; test "$$rc" -eq 2
	@set +e; ./$(TARGET) --invalid-flag >/dev/null 2>&1; rc=$$?; echo "invalid_exit=$$rc"; test "$$rc" -eq 3

test-static: static
	./$(STATIC) --nagios -a
	@file $(STATIC)
	@ldd $(STATIC) 2>&1 || true

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)

clean:
	rm -f $(TARGET) $(STATIC)
