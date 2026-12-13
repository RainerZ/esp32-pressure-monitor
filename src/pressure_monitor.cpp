// Pressure monitor application
//
// Two FreeRTOS tasks:
//   fastTask - high priority, default 10 ms, reads the pressure sensor
//   slowTask - lower priority, default 200 ms, reads the temperatture and calculates the filtered pressure sensor
//
// Both tasks trigger XCP DAQ events, so a XCP tool can observe at task rate,
// while MQTT only puplishes a snapshot once per 10 seconds

#include <math.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "pressure_monitor.h"
#include "xcp.h" // NOP when !defined(OPTION_XCP)

#ifdef OPTION_DISPLAY
#include "display.h"
#endif

#ifdef OPTION_IO
#include "board_io.h"
#endif

#ifdef OPTION_ANALOG
#include "analog.h"
#define TEMP_CHANNEL 0
#define PRESSURE_CHANNEL 1
#endif

#ifdef OPTION_TEMPERATUR
#include "temperature.h"
#endif

#ifdef OPTION_MQTT
#include "mqtt.h"
#endif

//----------------------------------------------------------------------------------------------------
// Configuration

// #define TASK_CORE 1 // If defined, pin both tasks to this core

#define FASTTASK_PRIORITY (configMAX_PRIORITIES - 1)
#define FASTTASK_STACKSIZE 4096

#define SLOWTASK_PRIORITY 3
#define SLOWTASK_STACKSIZE 4096

#ifndef MQTT_PUBLISH_PERIOD_MS
#define MQTT_PUBLISH_PERIOD_MS 10000
#endif

//----------------------------------------------------------------------------------------------------
// Global variables

static TaskHandle_t fastTaskHandle;
static TaskHandle_t slowTaskHandle;

// Shared variables (between fastTask (writer) and slowTask (consumer))
// @@@@ NOTE: should be atomic, but both are 32 bit
static float pressure_sum = 0.0;
static uint32_t pressure_samples = 0;

// Global variable can be measured with XCP, but xcpclient needs an event
// Use a default event to make 'pressure_sum' and 'pressure_sample' available
// Example:
//   generate A2L with '--default-event=slowTask':
//     xcpclient --offline --udp --dest-addr 192.168.0.154 --elf .pio/build/lilygo-t-display-s3/firmware.elf --elf-unit-filter pressure_monitor --a2l pressure_monitor.a2l --embed-aml  --default-event=slowTask

//----------------------------------------------------------------------------------------------------
// Calibration parameters

struct parameters
{
    uint32_t fast_task_period_ms;    // Period of fastTask in milliseconds
    uint32_t slow_task_period_ms;    // Period of slowTask in milliseconds
    uint32_t mqtt_publish_period_ms; // Averaging window and MQTT publish period in milliseconds
    uint16_t counter_max;            // Wrap-around value for counter
    float sensor_voltage_point1;     // Sensor voltage at calibration point 1
    float pressure_point1;           // Pressure at calibration point 1
    float sensor_voltage_point2;     // Sensor voltage at calibration point 2
    float pressure_point2;           // Pressure at calibration point 2
};

XCP_UNIT(parameters__fast_task_period_ms, "ms");
XCP_UNIT(parameters__slow_task_period_ms, "ms");
XCP_COMMENT(parameters__mqtt_publish_period_ms, "MQTT publish period");
XCP_UNIT(parameters__mqtt_publish_period_ms, "ms");
XCP_COMMENT(parameters__sensor_voltage_point1, "Pressure sensor voltage at two-point calibration point 1");
XCP_UNIT(parameters__sensor_voltage_point1, "V");
XCP_COMMENT(parameters__pressure_point1, "Pressure at two-point calibration point 1");
XCP_UNIT(parameters__pressure_point1, "bar");
XCP_COMMENT(parameters__sensor_voltage_point2, "Pressure sensor voltage at two-point calibration point 2");
XCP_UNIT(parameters__sensor_voltage_point2, "V");
XCP_COMMENT(parameters__pressure_point2, "Pressure at two-point calibration point 2");
XCP_UNIT(parameters__pressure_point2, "bar");

// Default calibration parameters (default/reference page)
// &parameters is the A2L file address of the calibration parameter segment 'parameters'
// Typename and variable name must be identical for the offline A2L generator
const struct parameters parameters = {
    .fast_task_period_ms = 10,                        // 10 ms = 100 Hz
    .slow_task_period_ms = 200,                       // 200 ms = 5 Hz
    .mqtt_publish_period_ms = MQTT_PUBLISH_PERIOD_MS, // Default 10s
    .counter_max = 1000,
    .sensor_voltage_point1 = 0.605f,
    .pressure_point1 = 0.0f,
    .sensor_voltage_point2 = 3.01f,
    .pressure_point2 = 10.0f,
};

// Bounds for the calibratable parameters
#define FASTTASK_PERIOD_MIN_MS 1
#define FASTTASK_PERIOD_MAX_MS 100
#define SLOWTASK_PERIOD_MIN_MS 1
#define SLOWTASK_PERIOD_MAX_MS 1000
#define MQTT_PERIOD_MIN_MS 1000
#define MQTT_PERIOD_MAX_MS 3600000

// Clamp a calibration parameter to a given value range
#define clamp_parameter(x, y, min, max) \
    do                                  \
    {                                   \
        if ((y) < (min))                \
            (x) = (min);                \
        else if ((y) > (max))           \
            (x) = (max);                \
        else                            \
            (x) = (y);                  \
    } while (0)

#ifdef OPTION_XCP
// Declare a calibration segment that wraps 'parameters' for thread-safe and consistent access.
// This creates:
//  - a linker-section 'xcp_cals' descriptor used by XcpInit() for registration
//  - an internal calibration segment index initialized by XcpInit()
//  - the typed C++ handle 'parameters_calseg' used by the tasks below
CalSegDeclRef(parameters, parameters_calseg);
#endif

//----------------------------------------------------------------------------------------------------
// Tasks

#ifdef OPTION_MQTT
// Render a float as a JSON number, or as null when it is not available.
// A bare nan is not valid JSON and would be rejected by strict parsers.
static void formatJsonNumber(char *out, size_t len, float value)
{
    if (isnan(value))
    {
        snprintf(out, len, "null");
    }
    else
    {
        snprintf(out, len, "%.6f", (double)value);
    }
}
#endif

static bool createTask(TaskFunction_t taskCode, const char *name, const uint32_t stackDepth, UBaseType_t priority, TaskHandle_t *taskHandle)
{
#ifdef TASK_CORE
    return (pdPASS == xTaskCreatePinnedToCore(taskCode, name, stackDepth, NULL, priority, taskHandle, TASK_CORE));
#else
    return (pdPASS == xTaskCreate(taskCode, name, stackDepth, NULL, priority, taskHandle));
#endif
}

// High priority fast task
static void fastTask(void *parameter)
{
    (void)parameter;

    // Volatile keeps the local measurement variables visible in optimized builds.
    // The offline A2L generator can discover it in the ELF file and associate it to the task's DAQ event.

    volatile uint16_t counter = 0;
    volatile uint32_t fastTaskOverruns = 0;

#ifdef OPTION_ANALOG
    volatile float pressure_sensor_voltage = NAN;
    XCP_COMMENT(pressure_sensor_voltage, "Raw pressure sensor shunt voltage measured on ADS1115 AIN1");
    XCP_UNIT(pressure_sensor_voltage, "V");

    volatile float pressure_raw = 0.0f;
    XCP_COMMENT(pressure_raw, "Calibrated pressure unfiltered");
    XCP_UNIT(pressure_raw, "bar");
#endif

    printf("fastTask started\n");

    // Create a DAQ event named 'fastTask'
#ifdef OPTION_XCP
    DaqCreateEvent(fastTask);
#endif

    TickType_t lastWakeTime = xTaskGetTickCount();
    for (;;)
    {
        uint32_t period_ms;

#ifdef OPTION_IO
        setPin1();
#endif

        // Lock the calibration segment 'parameters' for thread-safe and consistent access.
        // There is no blocking mutex held during the lock, only atomics are used.
        {
            // Get calibration parameters
#ifdef OPTION_XCP
            auto params = parameters_calseg.lock();
#else
            auto params = &parameters;
#endif
            // Save the task period parameter, don't delay during the lock to give XCP a chance to modify the parameters
            clamp_parameter(period_ms, params->fast_task_period_ms, FASTTASK_PERIOD_MIN_MS, FASTTASK_PERIOD_MAX_MS);

#ifdef OPTION_ANALOG
            const float voltage = analogReadChannel(PRESSURE_CHANNEL);
            pressure_sensor_voltage = voltage;
            if (!isnan(voltage))
            {
                // Two-point calibration, values outside the points are extrapolated
                const float voltageSpan = params->sensor_voltage_point2 - params->sensor_voltage_point1;
                if (voltageSpan != 0.0f)
                {
                    pressure_raw = params->pressure_point1 + (voltage - params->sensor_voltage_point1) * (params->pressure_point2 - params->pressure_point1) / voltageSpan;
                }
                else
                {
                    pressure_raw = NAN; // Degenerate calibration
                }
            }
#endif

            // Accumulate the pressure samples, slow task calculates average
            if (!isnan(pressure_raw))
            {
                pressure_sum += pressure_raw;
                pressure_samples++;
            }

            // Fast task counter
            counter = counter + 1;
            if (counter > params->counter_max)
            {
                counter = 0;
            }
        }

        // Trigger the DAQ event 'fastTask'
#ifdef OPTION_XCP
        DaqTriggerEvent(fastTask);
#endif

#ifdef OPTION_IO
        rstPin1();
#endif

        // Sleep until next wakeup time, check for overruns
        const BaseType_t delayed = xTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(period_ms));
        if (delayed == pdFALSE)
        {
            fastTaskOverruns++;
        }
    }
}

// Low priority slow task
static void slowTask(void *parameter)
{
    (void)parameter;

    // Volatile keeps the local measurement variables visible in optimized builds.
    // The offline A2L generator can discover it in the ELF file and associate it to the task's DAQ event.

    volatile uint16_t counter = 0;
    volatile uint32_t slowTaskOverruns = 0;

    // Temperature measurment values
#ifdef OPTION_TEMPERATUR
    volatile float temperature1 = NAN;
    XCP_COMMENT(temperature1, "DS18B20 sensor 1 temperature, NAN while the sensor does not answer");
    XCP_UNIT(temperature1, "degC");
    volatile float temperature2 = NAN;
    XCP_COMMENT(temperature2, "DS18B20 sensor 2 temperature, NAN while the sensor does not answer");
    XCP_UNIT(temperature2, "degC");
#endif

    // Pressure mean value over the last fastTask cycles measurment value
    volatile float pressure_filtered = NAN;
    XCP_COMMENT(pressure_filtered, "Filtered pressure");
    XCP_UNIT(pressure_filtered, "bar");

#ifdef OPTION_MQTT
    uint32_t mqtt_publish_period_ms = 0;
    TickType_t lastPublishTime = xTaskGetTickCount();
#endif

    printf("slowTask started\n");

    TickType_t lastWakeTime = xTaskGetTickCount();
    for (;;)
    {
        uint32_t period_ms;

#ifdef OPTION_IO
        setPin2();
#endif

        // Lock the calibration segment 'parameters' for thread-safe and consistent access.
        // There is no blocking mutex held during the lock, only atomics are used.
        {

            // Get calibrationparameters
#ifdef OPTION_XCP
            auto params = parameters_calseg.lock();
#else
            auto params = &parameters;
#endif
            clamp_parameter(period_ms, params->slow_task_period_ms, SLOWTASK_PERIOD_MIN_MS, SLOWTASK_PERIOD_MAX_MS);
#ifdef OPTION_MQTT
            clamp_parameter(mqtt_publish_period_ms, params->mqtt_publish_period_ms, MQTT_PERIOD_MIN_MS, MQTT_PERIOD_MAX_MS);
#endif

            // Slow task cycle counter
            counter = counter + 1; // ++ on a volatile is deprecated in C++20
            if (counter > params->counter_max)
            {
                counter = 0;
            }

        } // unlock

        // Filter the pressure samples from last fast task cycles
#ifdef OPTION_ANALOG
        if (pressure_samples > 0)
        {
            pressure_filtered = (float)(pressure_sum / (double)pressure_samples);
        }
        pressure_sum = 0.0;
        pressure_samples = 0;
#endif

        // Get the temperature channels
#ifdef OPTION_TEMPERATUR
        temperature1 = temperatureGet(0);
        temperature2 = temperatureGet(1);
#endif

        // Create and trigger the DAQ event 'slowTask'
#ifdef OPTION_XCP
        DaqCreateAndTriggerEvent(slowTask);
#endif

        // MQTT publish
#ifdef OPTION_MQTT

        // TickType_t is unsigned, so this comparison survives tick wraparound
        const TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - lastPublishTime) >= pdMS_TO_TICKS(mqtt_publish_period_ms))
        {
            lastPublishTime = now;

            char pressureText[16];
            formatJsonNumber(pressureText, sizeof(pressureText), pressure_filtered);

            // Formats and queues only; the publisher task owns all network I/O
#ifdef OPTION_TEMPERATUR
            // Latest conversion, not averaged: the sensor itself is slow and converts only once per second
            char temperature1Text[16];
            char temperature2Text[16];
            formatJsonNumber(temperature1Text, sizeof(temperature1Text), temperature1);
            formatJsonNumber(temperature2Text, sizeof(temperature2Text), temperature2);
            (void)mqttRequestPublish("{\"pressure\":%s,\"temperature\":%s,\"temperature2\":%s}", pressureText, temperature1Text, temperature2Text);
#else
            (void)mqttRequestPublish("{\"pressure\":%s}", pressureText);
#endif
        } // MQTT publish
#endif

        // Display update
#ifdef OPTION_DISPLAY
        // Called every cycle; the display module rate limits its own rendering
        displayUpdate(pressure_filtered, temperature1, temperature2);
#endif

#ifdef OPTION_IO
        rstPin2();
#endif

        // Sleep until next wakeup time, check for overruns
        const BaseType_t delayed = xTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(period_ms));
        if (delayed == pdFALSE)
        {
            slowTaskOverruns++;
        }
    }
}

//----------------------------------------------------------------------------------------------------
// Init

bool pressureMonitorInit(void)
{

    if (!createTask(fastTask, "fastTask", FASTTASK_STACKSIZE, FASTTASK_PRIORITY, &fastTaskHandle))
    {
        printf("Failed to create fastTask\n");
        return false;
    }

    if (!createTask(slowTask, "slowTask", SLOWTASK_STACKSIZE, SLOWTASK_PRIORITY, &slowTaskHandle))
    {
        printf("Failed to create slowTask\n");
        return false;
    }

    return true;
}
