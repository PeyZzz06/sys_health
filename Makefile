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
	@./$(TARGET) --no-color; rc=$$?; echo "normal_exit=$$rc"; test "$$rc" -le 2
	@./$(TARGET) --json --check load,mem,disk; rc=$$?; echo "json_exit=$$rc"; test "$$rc" -le 2
	@./$(TARGET) --nagios -a; rc=$$?; echo "nagios_exit=$$rc"; test "$$rc" -le 2
	@./$(TARGET) --check disk --disk-warn 1 --disk-crit 2 --nagios >/dev/null; rc=$$?; echo "crit_exit=$$rc"; test "$$rc" -eq 2
	@./$(TARGET) --invalid-flag >/dev/null 2>&1; rc=$$?; echo "invalid_exit=$$rc"; test "$$rc" -eq 3
	@./$(TARGET) --mem-warn 99 >/dev/null 2>&1; rc=$$?; echo "warn99_exit=$$rc"; test "$$rc" -eq 3
	@./$(TARGET) --load-warn 2.0 --load-crit 1.0 >/dev/null 2>&1; rc=$$?; echo "load_order_exit=$$rc"; test "$$rc" -eq 3

test-static: static
	@./$(STATIC) --nagios -a; rc=$$?; echo "static_nagios_exit=$$rc"; test "$$rc" -le 2
	@file $(STATIC)
	@if ldd $(STATIC) 2>&1 | grep -q "=>"; then echo "ERROR: $(STATIC) is dynamically linked"; exit 1; fi
	@ldd $(STATIC) 2>&1 || true

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)

clean:
	rm -f $(TARGET) $(STATIC)
