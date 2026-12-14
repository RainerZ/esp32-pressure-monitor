// XCP instrumentation, and everything that depends on it
//
// XCP gives real-time observation of the raw signals at task rate, plus live
// calibration. It is optional: build without OPTION_XCP for a plain MQTT node,
// and no XCPlite code is compiled or linked at all.
//
// The application keeps only the instrumentation that has to sit next to what
// it describes: XCP_COMMENT / XCP_UNIT annotate a specific variable,
// DaqCreateEvent / DaqTriggerEvent mark the measurement points inside the
// tasks, and CalSegDeclRef declares the calibration segment the tasks read.
// Everything else -- server startup, the EPK, the DAQ clock, status reporting
// -- lives in xcp.cpp. Without OPTION_XCP the macros below become no-ops, so
// the application code is identical in both builds.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef OPTION_XCP

// The libxcplite C++ API, which defines the macros XCP_COMMENT, XCP_UNIT
// CalSegDeclRef, DaqCreateEvent, DaqTriggerEvent, DaqCreateAndTriggerEvent, DaqCreateAndTriggerEventCapture, ...
#include "xcplib.hpp"

// Human-readable part of the EPK; bump for a release.
// extra_script.py appends a hash of the build inputs, so the EPK changes whenever addresses can have moved. S
// See the EPK section in README.md.
#define XCP_PROJECT_VERSION "V400"

// Start the XCP server: publish the EPK, initialize the protocol layer, install
// the high resolution DAQ clock and start the Ethernet server. Call once, after
// the network is up.
bool xcpInit(void);

// The full EPK, e.g. "V100-1a2b3c4d". Valid before xcpInit().
const char *xcpEpk(void);

// Short status for the display while a tool is attached, or NULL when no XCP
// client is connected. Lets the display report XCP state without knowing XCP.
const char *xcpStatusText(void);

#else

//----------------------------------------------------------------------------------------------------
// No-op instrumentation for builds without XCP

// static_assert rather than an empty expansion, so the trailing semicolon at file scope is consumed by a real declaration.
#define XCP_COMMENT(name, comment) static_assert(true, "")
#define XCP_UNIT(name, unit) static_assert(true, "")
#define XCP_LIMITS(name, min, max) static_assert(true, "")
#define XCP_READ_WRITE(name) static_assert(true, "")

#endif
