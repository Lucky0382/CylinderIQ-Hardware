# Research OTA migration — not yet approved for physical flashing

The installed S3/C6 wiring and enclosure must not be repeatedly removed. The next USB flash is planned as a one-time partition/bootloader migration only after all three remote update paths and rollback/recovery checks are ready. No physical flash or device re-pairing has been performed.

## Partition layouts
All offsets and sizes hexadecimal. Existing data partitions have identical name, type, subtype, offset and size.
- CIQ S3 16 MiB: NVS 0x9000/0x6000; PHY 0xf000/0x1000; ota_0 0x10000/0x7e0000; ota_1 0x7f0000/0x7e0000; otadata 0xfd0000/0x2000.
- CIQ C6 4 MiB: NVS and PHY as above; ota_0 0x10000/0x160000; Zigbee NVS 0x210000/0x80000 unchanged; otadata 0x290000/0x2000; ota_1 0x2a0000/0x160000.
- TapIQ C6 4 MiB: NVS/PHY as above; ota_0 0x10000/0x180000; ota_1 0x190000/0x180000; zb_storage 0x310000/0x10000; zb_fct 0x320000/0x1000; otadata 0x321000/0x2000.

Partition arithmetic and preservation checks passed against repository CSVs. Target builds and actual generated binary partition tables still require verification. Preserving offsets does not guarantee old configuration schema compatibility; retain original firmware/partition/full-flash backups privately and never erase all flash. Before migration verify actual installed partition table and flash size, prepare a correct target bootloader and partition table, initialize only new otadata deliberately, and prove a valid rollback image exists. A factory-only old installation does not itself supply an alternate valid OTA image. Do not write both slots or clear a dataset without a verified recovery plan.

## S3 local research updater
The new S3 app initializes a 32-byte random per-device maintenance key after Wi-Fi startup and saves it in NVS ciq_ota/maint_key_v1. The key is printed to local serial only on creation; save it securely during the eventual first migration. No key is embedded in a repository, passed as command-line argument or returned by HTTP. Lost-key recovery is not implemented; do not erase NVS to recover it. NVS is not encrypted. This is a trusted local research-network mechanism, not production secure boot, public-key image signing, encrypted transport or cloud fleet management. Do not expose port 80 to the internet. A production release requires independent signing-key provisioning and secure update threat-model review.

GET /api/v1/ota/status: challenge (16 bytes hex), target, running and selected slots, max size, staging state, trial state.
POST /api/v1/ota/upload: Content-Length, X-CIQ-SHA256, X-CIQ-Auth, binary application firmware only.
POST /api/v1/ota/activate: empty body, authenticated staged digest/length; select new boot slot and reboot after reply.
POST /api/v1/ota/confirm: empty body, authenticated after explicit health checks.
POST /api/v1/ota/discard: empty body, authenticated staged digest/length; clear staged metadata, not the running partition.

HMAC-SHA256 message: ASCII CIQOTA1 (7 bytes), action byte (1 upload, 2 activate, 3 confirm, 4 discard), nonce[16], unsigned image length LE64, SHA256[32]. Confirm uses length zero and all-zero digest. Successful authentication consumes the challenge. The inactive-slot writer verifies exact length, SHA256, ESP image validation and running/incoming project name before staging. Activation is separate; the stage metadata is RAM-only. Interrupted writes leave the selected boot partition unchanged. No automatic confirmation: pending images have a provisional 180-second trial timeout, requesting rollback if unconfirmed; bootloader also rolls back on a premature reboot where a valid fallback exists. No fallback is guaranteed on initial migration. Health criteria, watchdog/failure injection and rollback availability must be bench-validated. The HTTP upload runs in the existing server task and can delay other HTTP requests; sync/export research data before activation; record restart gaps.

Laptop client: tools/ciq_ota.py (Python standard library). Actions status, upload <firmware.bin>, activate, confirm, discard; optional --base local S3 URL. Prompts for maintenance key, explicit typed confirmation of activation/confirmation/discard. These are documented interfaces, not permission to use them on installed hardware yet.

## Still required
C6 UART image transfer/validation and authenticated activation/confirm; TapIQ Zigbee image transfer/validation and authenticated activation/confirm. The shared writer/rollback header exists for all targets, but no C6/TapIQ remote writer or confirmation endpoint is wired. Firmware transfer should be bounded, sequenced, integrity-checked, rate-limited and resumable or safely restartable, preserving normal acquisition as far as possible. Validate downgrade/replay policy, first-slot fallback seeding and cross-processor protocol compatibility. Then finish V1 research integration before the single planned physical migration.

GitHub workflows compile the research branches, publish target-specific firmware/bootloader/partition binaries plus optional generated otadata initialization image, partition CSV, source commit and SHA256SUMS. These are build artifacts, not approved installation packages until migration verification is complete. Never OTA-upload bootloader.bin or partitions.bin.
