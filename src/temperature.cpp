// DS18B20 1-Wire temperature sensors
//
// Up to TEMPERATURE_SENSOR_COUNT sensors share one 1-Wire bus, powered from
// 3.3 V (not parasite power), with a single 4.7 kOhm pull-up on the data line.
// See README.md for wiring.
//
// A 12 bit conversion takes 750 ms, far longer than any measurement task
// period, so a separate low priority task owns the bus: it starts a
// conversion on all sensors at once, sleeps until it is done, reads each
// result and stores it for temperatureGet(). The measurement tasks never touch
// the bus.
//
// Slot assignment: the bus search returns sensors in ROM address order, so
// with all sensors present at power-on, slot 0 is the lowest address. A slot
// keeps its address once assigned, so a sensor that drops out and comes back
// returns to its own slot. Swapping a sensor, or booting with one missing, can
// change the order.
//
// The OneWire library disables interrupts for each bit slot (about 70 us).
// That is visible as a small jitter of fastTask and slowTask while the
// conversion results are read, once per period.

#include "temperature.h"

#ifdef OPTION_TEMPERATUR

#include <Arduino.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>
#include <string.h>

#ifdef OPTION_XCP
#include "xcp.h"
#endif

#ifndef TEMPERATURE_PIN
#define TEMPERATURE_PIN 21
#endif

// Conversion period. A 12 bit conversion takes 750 ms, so this cannot go lower.
#ifndef TEMPERATURE_PERIOD_MS
#define TEMPERATURE_PERIOD_MS 1000
#endif

static constexpr uint8_t TEMPERATURE_RESOLUTION_BITS = 12;     // 0.0625 degC steps
static constexpr uint32_t TEMPERATURE_RESCAN_PERIOD_MS = 5000; // Retry period while a sensor is missing
static constexpr uint32_t TEMPERATURE_TASK_STACK_SIZE = 3072;
static constexpr UBaseType_t TEMPERATURE_TASK_PRIORITY = 1;

static_assert(TEMPERATURE_PERIOD_MS >= 750, "TEMPERATURE_PERIOD_MS must cover the 750 ms conversion time");
static_assert(TEMPERATURE_SENSOR_COUNT >= 1, "TEMPERATURE_SENSOR_COUNT must be at least 1");

static OneWire oneWire(TEMPERATURE_PIN);
static DallasTemperature sensors(&oneWire);

// Owned by the temperature task
static DeviceAddress sensorAddress[TEMPERATURE_SENSOR_COUNT];
static bool sensorAssigned[TEMPERATURE_SENSOR_COUNT]; // slot has an address
static bool sensorPresent[TEMPERATURE_SENSOR_COUNT];  // and that sensor currently answers

// Written by the temperature task only. An aligned 32 bit store is atomic on
// the ESP32, so readers in other tasks never see a torn value.
static volatile float latestTemperature[TEMPERATURE_SENSOR_COUNT];

static void printAddress(const char *prefix, uint8_t slot, const DeviceAddress a)
{
    printf("%s %u on GPIO%u, address %02X%02X%02X%02X%02X%02X%02X%02X\n", prefix, slot + 1, TEMPERATURE_PIN, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
}

static bool allPresent(void)
{
    for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
    {
        if (!sensorPresent[i])
        {
            return false;
        }
    }
    return true;
}

static bool anyPresent(void)
{
    for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
    {
        if (sensorPresent[i])
        {
            return true;
        }
    }
    return false;
}

// Search the bus and give every DS18B20 found a slot: its own slot if it had
// one before, otherwise the first free one
static void scanSensors(void)
{
    sensors.begin();
    // begin() does not touch this flag, but set it again to be independent of that:
    // requestTemperatures() returns at once, the task sleeps during the conversion
    sensors.setWaitForConversion(false);

    const uint8_t count = sensors.getDeviceCount();
    for (uint8_t d = 0; d < count; d++)
    {
        DeviceAddress address;
        if (!sensors.getAddress(address, d))
        {
            continue;
        }

        int slot = -1;
        for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
        {
            if (sensorAssigned[i] && memcmp(sensorAddress[i], address, sizeof(DeviceAddress)) == 0)
            {
                slot = i;
                break;
            }
        }
        if (slot < 0)
        {
            for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
            {
                if (!sensorAssigned[i])
                {
                    memcpy(sensorAddress[i], address, sizeof(DeviceAddress));
                    sensorAssigned[i] = true;
                    slot = i;
                    break;
                }
            }
        }
        if (slot < 0)
        {
            printf("Ignoring DS18B20 %02X%02X%02X%02X%02X%02X%02X%02X, all %u slots are taken\n", address[0], address[1], address[2], address[3], address[4],
                   address[5], address[6], address[7], TEMPERATURE_SENSOR_COUNT);
            continue;
        }
        if (!sensorPresent[slot])
        {
            sensors.setResolution(sensorAddress[slot], TEMPERATURE_RESOLUTION_BITS);
            sensorPresent[slot] = true;
            printAddress("DS18B20", (uint8_t)slot, sensorAddress[slot]);
        }
    }

    for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
    {
        if (!sensorPresent[i])
        {
            printf("DS18B20 %u not found on GPIO%u, its temperature is null until it answers\n", i + 1, TEMPERATURE_PIN);
        }
    }
}

static void tempTask(void *parameter)
{
    (void)parameter;

    printf("tempTask started\n");

    scanSensors();
    TickType_t lastScanTime, lastWakeTime;
    lastScanTime = lastWakeTime = xTaskGetTickCount();

    for (;;)
    {
        // Look for missing sensors now and then, between conversions
        if (!allPresent() && (TickType_t)(xTaskGetTickCount() - lastScanTime) >= pdMS_TO_TICKS(TEMPERATURE_RESCAN_PERIOD_MS))
        {
            scanSensors();
            lastScanTime = xTaskGetTickCount();
        }

        if (!anyPresent())
        {
            vTaskDelay(pdMS_TO_TICKS(TEMPERATURE_RESCAN_PERIOD_MS));
            lastWakeTime = xTaskGetTickCount();
            continue;
        }

        // Skip ROM: all sensors on the bus convert at the same time
        sensors.requestTemperatures();
        vTaskDelay(pdMS_TO_TICKS(sensors.millisToWaitForConversion(TEMPERATURE_RESOLUTION_BITS)));

        for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
        {
            if (!sensorPresent[i])
            {
                continue;
            }
            // getTempC() checks the scratchpad CRC and returns DEVICE_DISCONNECTED_C
            // when the sensor does not answer or the data is corrupt
            const float celsius = sensors.getTempC(sensorAddress[i]);
            if (celsius == DEVICE_DISCONNECTED_C)
            {
                printf("DS18B20 %u not responding\n", i + 1);
                sensorPresent[i] = false;
                latestTemperature[i] = NAN;
                continue;
            }
            latestTemperature[i] = celsius;
        }

        // Trigger a XCP measurement to capture when actually new temperatur values arrive
        // Measure the first 2 temperature sensors found as indivual values and the complete array
#ifdef OPTION_XCP
        {
            float temperature1 = latestTemperature[0];
            float temperature2 = latestTemperature[1];
            static uint32_t counter = 0;
            counter++;
            XCP_UNIT(temperature1, "DegC");
            XCP_UNIT(temperature2, "DegC");
            DaqCreateAndTriggerEventCapture(tempTask, counter, temperature1, temperature2);
        }
#endif

        xTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(TEMPERATURE_PERIOD_MS));
    }
}

bool temperatureInit(void)
{
    for (uint8_t i = 0; i < TEMPERATURE_SENSOR_COUNT; i++)
    {
        latestTemperature[i] = NAN;
    }
    if (xTaskCreate(tempTask, "temperature", TEMPERATURE_TASK_STACK_SIZE, nullptr, TEMPERATURE_TASK_PRIORITY, nullptr) != pdPASS)
    {
        printf("Failed to create temperature task\n");
        return false;
    }
    return true;
}

float temperatureGet(uint8_t index)
{
    if (index >= TEMPERATURE_SENSOR_COUNT)
    {
        return NAN;
    }
    return latestTemperature[index];
}

#endif
