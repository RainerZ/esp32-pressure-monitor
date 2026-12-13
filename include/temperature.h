// DS18B20 1-Wire temperature sensors

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef OPTION_TEMPERATUR

// Number of DS18B20 sensors on the shared 1-Wire bus. The rest of the firmware
// (XCP, MQTT, display) is written for two.
#ifndef TEMPERATURE_SENSOR_COUNT
#define TEMPERATURE_SENSOR_COUNT 2
#endif

// Start the low priority task that probes the 1-Wire bus and runs the
// conversions. Safe to call when no sensor is connected; the task keeps looking
// for missing ones, so a sensor plugged in later is picked up.
bool temperatureInit(void);

// Latest temperature of sensor index (0 based) in degrees Celsius. Never
// blocks: the 750 ms conversion and the bus traffic happen in the temperature
// task. Returns NAN until the first valid conversion, while that sensor does
// not answer, and for an index out of range.
float temperatureGet(uint8_t index);

#endif
