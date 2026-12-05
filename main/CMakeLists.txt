idf_component_register(
    SRCS "main.c" "gps_uart.c" "gps_link.c" "nmea.c" "nmea_time.c" "time_anchor.c"
         "fix_gate.c" "pps_capture.c" "time_sync.c" "usb_protocol.c" "usb_task.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_uart esp_driver_gpio esp_driver_usb_serial_jtag esp_timer
)
