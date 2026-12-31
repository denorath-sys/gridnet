# SPDX-License-Identifier: GPL-3.0-only
set(src ../../src)
set(lib ../../lib/monocypher)
if(CONFIG_GRIDNET_EMULATED)
	set(air air_emulated.c)
else()
	set(air air_wifi.c)
endif()
if(CONFIG_GRIDNET_TERMINAL)
	set(keys keys_ble.c)
endif()
if(CONFIG_GRIDNET_BENCH)
	idf_component_register(SRCS bench.c ${src}/plc/plc.c
		PRIV_REQUIRES esp_timer esp_driver_uart esp_driver_gpio esp_hw_support)
	target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu11 -Wall -Wextra -Wshadow)
	return()
endif()
idf_component_register(
	SRCS main.c ${air} ${keys} ${src}/console/wireless.c ${src}/console/found.c ${src}/keyboard/hid.c
	     ${src}/plc/plc.c
	     ${src}/unit/unit.c ${src}/unit/link.c ${src}/unit/air.c ${src}/unit/rhythm.c
	     ${src}/node/node.c ${src}/node/quota.c ${src}/node/siphash.c ${src}/router/router.c
	     ${src}/auth/auth.c ${src}/pairing/pairing.c ${src}/storage/storage.c ${src}/inbox/inbox.c
	     ${src}/console/console.c ${src}/console/wire.c ${src}/protocol/packet.c ${src}/protocol/crc16.c
	     ${lib}/monocypher.c ${lib}/monocypher-ed25519.c
	INCLUDE_DIRS . ${lib}
	PRIV_REQUIRES esp_wifi esp_event esp_partition nvs_flash esp_timer esp_driver_uart esp_driver_gpio esp_hw_support esp_pm bt)
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu11 -Wall -Wextra -Wshadow)
if(CONFIG_GRIDNET_EMULATED AND CONFIG_BT_NIMBLE_ENABLED)
	target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=hal_uart_close") # see air_emulated.c
endif()
