# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.20)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(gridnet_terminal)
set(F ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_sources(app PRIVATE src/main.c src/divide.c src/files.c src/nap.c src/sound.c src/spi.c
	${F}/archive/archive.c ${F}/archive/post.c ${F}/console/screen.c ${F}/console/wire.c ${F}/display/display.c
	${F}/boot/card.c ${F}/files/card_apps.c ${F}/forth/app.c ${F}/forth/files.c ${F}/forth/forth.c ${F}/keyboard/keyboard.c
	${F}/machine/clock.c ${F}/machine/machine.c ${F}/machine/power.c ${F}/protocol/crc16.c ${F}/protocol/packet.c
	${F}/ui/apps.c ${F}/ui/contacts.c ${F}/ui/text.c ${F}/ui/ui.c)
target_compile_options(app PRIVATE -Wall -Wextra)
