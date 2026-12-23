PREFIX ?= $(HOME)/.local
CFLAGS ?= -O2

tbit: tbit.c
	$(CC) -std=c11 -Wall -Wextra $(CFLAGS) -o $@ $<
	strip $@

install: tbit
	mkdir -p $(PREFIX)/bin
	install -m 755 tbit $(PREFIX)/bin/tbit

# leaves ~/.tbit alone. thats your history
uninstall:
	rm -f $(PREFIX)/bin/tbit

test: tbit
	python3 test.py

clean:
	rm -f tbit

.PHONY: install uninstall test clean
