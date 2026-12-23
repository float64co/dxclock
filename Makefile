CC ?= cc
CFLAGS ?= -O2
CFLAGS += -std=c11 -Wall -Wextra -D_DEFAULT_SOURCE
# system-wide under sudo (where HOME is /root), otherwise for the current user
EUID := $(shell id -u)
PREFIX ?= $(if $(filter 0,$(EUID)),/usr/local,$(HOME)/.local)
MANDIR ?= $(PREFIX)/share/man

SRC = src/main.c src/screen.c src/geo.c src/sgp4.c src/fetch.c src/freq.c src/clocks.c src/panel.c

dxclock: $(SRC) src/geo.h src/screen.h src/sgp4.h src/land.h src/fetch.h src/freq.h src/clocks.h src/panel.h
	$(CC) $(CFLAGS) -o $@ $(SRC) -lm

test: tests/test_sgp4.c src/sgp4.c src/sgp4.h tests/test_freq.c src/freq.c src/freq.h tests/test_auto.c $(SRC)
	$(CC) $(CFLAGS) -o tests/test_sgp4 tests/test_sgp4.c src/sgp4.c -lm
	$(CC) $(CFLAGS) -o tests/test_freq tests/test_freq.c src/freq.c
	./tests/test_sgp4
	./tests/test_freq
	$(CC) $(CFLAGS) -o tests/test_auto tests/test_auto.c $(filter-out src/main.c,$(SRC)) -lm
	./tests/test_auto

install: dxclock
	install -Dm755 dxclock $(DESTDIR)$(PREFIX)/bin/dxclock
	install -Dm644 dxclock.1 $(DESTDIR)$(MANDIR)/man1/dxclock.1

clean:
	rm -f dxclock tests/test_sgp4 tests/test_freq tests/test_auto

.PHONY: test install clean
