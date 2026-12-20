# Visuals, for the M5Stack CardputerZero
#   make            build on the device (gcc)
#   make deb        build the package in Docker (debian:trixie, arm64): dist/visuals_<version>_arm64.deb
#   make icons      redraw store/icon.png and the launcher icon (needs Python with Pillow)
VERSION := $(shell sed -n 's/.*"version": *"\(.*\)".*/\1/p' app-builder.json)
CFLAGS ?= -O3 -mcpu=cortex-a53 -ffast-math -Wall -Wextra

visuals: visuals.c font.h
	$(CC) $(CFLAGS) -o $@ visuals.c -lm -lpthread

deb:
	docker run --rm --platform linux/arm64 -v "$(CURDIR)":/src -w /src debian:trixie sh -c \
	  'apt-get -qq update >/dev/null && apt-get -qq install -y gcc libc6-dev make >/dev/null 2>&1 && \
	   make -B visuals && sh packaging/deb.sh $(VERSION)'

icons:
	python3 packaging/icon.py

clean:
	rm -rf visuals dist

.PHONY: deb icons clean
