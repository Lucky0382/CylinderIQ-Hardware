#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="$(mktemp -d)"
trap 'rm -rf "$build"' EXIT
for test in test_research_thermal test_sensor_registry test_flow_input test_leak_input test_registry_codec test_research_ring test_archive_record test_raw_sample test_commissioning_gate test_outlet_calibration test_outlet_codec test_device_inventory test_metering test_device_roles test_report_plan test_tapiq_rx test_ota_uart_wire test_tapota_wire test_boot_history test_tap_event_ledger test_clock_math test_clock_wire test_tap_raw_wire test_clock_alignment test_calibration_session test_outlet_thermal test_flow_correlation test_recovery_profile test_fusion_candidate test_draw_energy test_meter_archive_wire test_meter_interval test_standing_loss test_energy_budget test_spool_format; do
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -pedantic -I"$root/src/research" -I"$root/src_c6/research" "$root/tests/$test.cpp" -o "$build/$test"
    "$build/$test"
    printf '%s PASS\n' "$test"
done

python3 "$root/tests/test_tapota_client.py"
