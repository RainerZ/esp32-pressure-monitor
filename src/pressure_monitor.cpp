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

#include "xcp.h" // Also needed without OPTION_XCP, provides the no-op XCP macros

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

// Pressure samples accumulated by fastTask, taken and cleared by slowTask
// The tasks may run on different cores, access these variables only with pressure_accu_mux held
static portMUX_TYPE pressure_accu_mux = portMUX_INITIALIZER_UNLOCKED;
static float pressure_accu_sum = 0.0f;
static uint32_t pressure_accu_samples = 0;
static float pressure_accu_min = INFINITY;
static float pressure_accu_max = -INFINITY;

// Global variable can be measured with XCP, but xcpclient needs an event
// Use a default event to make 'pressure_accu_sum' and 'pressure_accu_samples' available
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

    uint16_t counter = 0;
    uint32_t overruns = 0;

#ifdef OPTION_ANALOG
    float pressure_sensor_voltage = NAN;
    XCP_COMMENT(pressure_sensor_voltage, "Raw pressure sensor shunt voltage measured on ADS1115 AIN1");
    XCP_UNIT(pressure_sensor_voltage, "V");

    float pressure_raw = NAN; // No valid sample yet
    XCP_COMMENT(pressure_raw, "Calibrated pressure unfiltered");
    XCP_UNIT(pressure_raw, "bar");
#endif
    printf("fastTask started\n");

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
                portENTER_CRITICAL(&pressure_accu_mux);
                pressure_accu_sum += pressure_raw;
                pressure_accu_samples++;
                if (pressure_raw < pressure_accu_min)
                {
                    pressure_accu_min = pressure_raw;
                }
                if (pressure_raw > pressure_accu_max)
                {
                    pressure_accu_max = pressure_raw;
                }
                portEXIT_CRITICAL(&pressure_accu_mux);
            }

            // Fast task counter
            counter = counter + 1;
            if (counter > params->counter_max)
            {
                counter = 0;
            }
        }

        // Create the DAQ event 'fastTask'
        // Trigger the DAQ event 'fastTask' and capture the variable (works for stack, no volatile needed)
#ifdef OPTION_XCP
        DaqCreateAndTriggerEventCapture(fastTask, pressure_sensor_voltage, pressure_raw, overruns, counter);
#endif

#ifdef OPTION_IO
        rstPin1();
#endif

        // Sleep until next wakeup time, check for overruns
        const BaseType_t delayed = xTaskDelayUntil(&lastWakeTime, pdMS_TO_TICKS(period_ms));
        if (delayed == pdFALSE)
        {
            overruns = overruns + 1;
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
    volatile uint32_t overruns = 0;

    volatile float pressure_sum = 0.0f;
    volatile uint32_t pressure_samples = 0;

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

    // Pressure samples accumulated since the last publish
    // The sum is a double, a long publish period collects more samples than a float can sum up accurately
    double publish_sum = 0.0;
    uint32_t publish_samples = 0;
    float publish_min = INFINITY;
    float publish_max = -INFINITY;

    // Pressure mean value over the last publish period, the value sent to MQTT
    volatile float pressure_mean = NAN;
    XCP_COMMENT(pressure_mean, "Mean pressure over the last MQTT publish period");
    XCP_UNIT(pressure_mean, "bar");

    // Smallest and largest single pressure sample in the last publish period, sent to MQTT as well
    volatile float pressure_min = NAN;
    XCP_COMMENT(pressure_min, "Minimum pressure sample in the last MQTT publish period");
    XCP_UNIT(pressure_min, "bar");
    volatile float pressure_max = NAN;
    XCP_COMMENT(pressure_max, "Maximum pressure sample in the last MQTT publish period");
    XCP_UNIT(pressure_max, "bar");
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
        // Take and clear them in one step, so no sample is lost or counted twice
        portENTER_CRITICAL(&pressure_accu_mux);
        pressure_sum = pressure_accu_sum;
        pressure_samples = pressure_accu_samples;
        pressure_accu_sum = 0.0f;
        pressure_accu_samples = 0;
#ifdef OPTION_MQTT
        if (pressure_accu_min < publish_min)
        {
            publish_min = pressure_accu_min;
        }
        if (pressure_accu_max > publish_max)
        {
            publish_max = pressure_accu_max;
        }
#endif
        pressure_accu_min = INFINITY;
        pressure_accu_max = -INFINITY;
        portEXIT_CRITICAL(&pressure_accu_mux);

        if (pressure_samples > 0)
        {
            pressure_filtered = (float)(pressure_sum / (double)pressure_samples);
        }

#ifdef OPTION_MQTT
        publish_sum += (double)pressure_sum;
        publish_samples += pressure_samples;
#endif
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

            // Mean, minimum and maximum of all samples since the last publish, NAN when there was no valid sample
            pressure_mean = publish_samples > 0 ? (float)(publish_sum / (double)publish_samples) : NAN;
            pressure_min = publish_samples > 0 ? publish_min : NAN;
            pressure_max = publish_samples > 0 ? publish_max : NAN;
            publish_sum = 0.0;
            publish_samples = 0;
            publish_min = INFINITY;
            publish_max = -INFINITY;

            char pressureText[16];
            char pressureMinText[16];
            char pressureMaxText[16];
            formatJsonNumber(pressureText, sizeof(pressureText), pressure_mean);
            formatJsonNumber(pressureMinText, sizeof(pressureMinText), pressure_min);
            formatJsonNumber(pressureMaxText, sizeof(pressureMaxText), pressure_max);

            // Formats and queues only; the publisher task owns all network I/O
#ifdef OPTION_TEMPERATUR
            // Latest conversion, not averaged: the sensor itself is slow and converts only once per second
            char temperature1Text[16];
            char temperature2Text[16];
            formatJsonNumber(temperature1Text, sizeof(temperature1Text), temperature1);
            formatJsonNumber(temperature2Text, sizeof(temperature2Text), temperature2);
            (void)mqttRequestPublish("{\"pressure\":%s,\"pressure_min\":%s,\"pressure_max\":%s,\"temperature\":%s,\"temperature2\":%s}", pressureText, pressureMinText, pressureMaxText,
                                     temperature1Text, temperature2Text);
#else
            (void)mqttRequestPublish("{\"pressure\":%s,\"pressure_min\":%s,\"pressure_max\":%s}", pressureText, pressureMinText, pressureMaxText);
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
            overruns = overruns + 1;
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
