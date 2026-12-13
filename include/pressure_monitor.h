// Pressure monitor application
//
// Build options are set in platformio.ini build_flags:
//   OPTION_DISPLAY     Display values on the LilyGo T-Display-S3 LCD
//   OPTION_IO          Scope trigger pins for both tasks for debugging
//   OPTION_ANALOG      ADS1115 pressure sensor input
//   OPTION_TEMPERATUR  DS18B20 temperature sensor
//   OPTION_MQTT        Periodic publishing of the measurement to an MQTT broker

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Start the XCP server and the tasks. Call once, after WiFi is up.
bool pressureMonitorInit(void);
