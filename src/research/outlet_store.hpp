#pragma once
#include "outlet_calibration.hpp"
#include "esp_err.h"
namespace ciq {
// Caller serializes all access. Not connected to the live API yet.
// Missing storage is distinct from a corrupt or unreadable ledger.
esp_err_t outlet_load(OutletLedger& ledger);
esp_err_t outlet_save(const OutletLedger& ledger);
}
