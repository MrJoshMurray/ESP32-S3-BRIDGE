idf_component_register(
	SRCS
		"main.cpp"
		"Bridge.cpp"
		"UsbLink.cpp"
		"BleLink.cpp"
		"Display.cpp"
		"QSOInfo.cpp"
		"Settings.cpp"
		"ConfigConsole.cpp"
	INCLUDE_DIRS "."
	REQUIRES
		bt
		driver
		esp_driver_gpio
		esp_driver_i2c
		esp_driver_uart
		esp_timer
		nvs_flash
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
