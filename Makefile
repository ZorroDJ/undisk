# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later

# Quick convenience wrapper: uses CMake under the hood.
.PHONY: all install uninstall clean test

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man

all:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$(PREFIX)
	cmake --build build -j$$(nproc)
	@echo "=> build/undisk"

install: all
	cmake --install build --prefix $(PREFIX)
	@echo "=> installed: $(BINDIR)/undisk, $(MANDIR)/man1/undisk.1"

uninstall:
	rm -f $(BINDIR)/undisk
	rm -f $(MANDIR)/man1/undisk.1
	@echo "=> removed: $(BINDIR)/undisk, $(MANDIR)/man1/undisk.1"

clean:
	rm -rf build

test: all
	./build/undisk info $(IMAGE)
