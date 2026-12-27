#pragma once
// diag.wifi.scan {"fresh","from"} (docs/contract/DEBUG.md section 4): the networks the Wi-Fi controller's last scan heard,
// strongest first, and the scan's age. The rule on who may ask is the debug ring's (DebugOps.h, debugRefusal) with the
// private class: the networks a device hears locate it. Built on Wi-Fi builds only (ENABLE_WIFI_INTERFACE).
#include <stddef.h>
#include <stdint.h>
#include "IfaceDispatch.h"

namespace Iface {

// A page: at most WIFI_SCAN_PAGE networks, fewer when the answer would outgrow WIFI_SCAN_BUDGET bytes (one at least).
const uint32_t WIFI_SCAN_PAGE = 16;
const size_t WIFI_SCAN_BUDGET = 900;

// `refusal` is debugRefusal(..., Cli::C_PRIVATE, ...) for the request, null when it may ask.
// With "fresh":true the first request starts a scan and is answered `busy` with {"wait_s"}: the same request, sent again
// after that, is answered with the scan that ended meanwhile (the device never blocks for the scan). `fresh` counts on the
// first page only. Without Wi-Fi in the build the operation does not exist (`unknown-op`).
Status opWifiScan(OpContext& c, const char* refusal);

}  // namespace Iface
