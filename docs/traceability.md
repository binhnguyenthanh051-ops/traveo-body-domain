# Traceability report

> **Generated** by `host_tools/trace_report.py` — do not edit by hand. Regenerate with
> `python host_tools/trace_report.py`; `--check` fails if this file is stale.
> Tag scheme: `docs/traceability-convention.md`. Definition of Done: `docs/project/plan.md`
> rule 11.

## Summary

| Area | Source | REQs | Fully traced | With gaps |
|---|---|---|---|---|
| REQ-LOG | `docs/requirements/logging.md` | 16 | 8 | 8 |
| REQ-NVM | `docs/requirements/nvm.md` | 19 | 6 | 13 |
| REQ-SECOC | `docs/requirements/secoc.md` | 13 | 13 | 0 |

**85 gap(s)** in total — see [Gaps](#gaps).

## REQ-LOG

| REQ | Requirement | Traces | Impl | Test | On silicon | Observed by | Status |
|---|---|---|---|---|---|---|---|
| REQ-LOG-001 | Producer emits fixed-size binary records; no `stdio`/varargs/formatting on target | ADR-0023 D1; ADR-0003 | `shared/log/src/log.c` | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-test |
| REQ-LOG-002 | Record layout, LE fields, CRC-16/CCITT-FALSE, 16 B, byte-offset encoded | ADR-0023 D2 | `shared/log/src/log.c` ×2 | `shared/log/tests/test_log.c` ×3 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-003 | `LOG_SYNC` outside ASCII; text runs pass through unescaped and are never assertable | ADR-0023 D3, D6 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` ×5 | *(no column)* | *(no column)* | ❌ matrix-drift |
| REQ-LOG-004 | One SPSC ring **per image**, image-private RAM; the security core does not log | ADR-0023 D4; ADR-0021 D1; ADR-0016 D2 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-005 | `log_evt()` is bounded, non-blocking, ISR-safe; one critical section covers numbering, encode, reservation, copy and publication | ADR-0023 D7 | `shared/log/src/log.c` ×2 | `shared/log/tests/test_log.c` ×6 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-006 | Overflow drops the **newest**, counts it, and emits `LOG_EVT_OVERFLOW`; `seq` gaps detect loss independently | ADR-0023 D5 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` ×6 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-007 | A consumer shall treat any overflow within a window as **failing** that window | ADR-0023 D5 | — | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-impl, no-test |
| REQ-LOG-008 | Contract IDs (`< 0x1000`) are assertable and breaking to change; diagnostic IDs are never asserted | ADR-0023 D6 | — | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-impl, no-test |
| REQ-LOG-009 | SecOC accept/reject events emitted with reason + CAN ID, on the verify path | ADR-0023 D6, D11; ADR-0021 D9, D5 | `node_a_gateway/app/src/health_task.c`<br>`node_a_gateway/bootloader/proj_cm4/src/fbl_main.c` ×2<br>`node_b_actuator/proj_cm7/src/main.c`<br>`shared/secoc/src/secoc_rx.c` | `shared/secoc/tests/test_secoc_rx.c` ×9 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-010 | `log_panic()` bypasses the ring with a blocking, interrupt-free write | ADR-0023 D7 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` ×2 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-011 | Logic host-testable with plain GCC; all hardware behind `log_port_*` | ADR-0023 D8; ADR-0001 | `shared/log/src/log.c` | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-test |
| REQ-LOG-012 | One generated event registry; stale generated files fail CI | ADR-0023 D9 | — | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-impl, no-test |
| REQ-LOG-013 | C encoder and host decoder round-trip identically | ADR-0023 D8 | — | — | *(no column)* | *(no column)* | ❌ matrix-drift, no-impl, no-test |
| REQ-LOG-014 | Drain latency is bounded and published, so absence-assertions can settle | ADR-0023 D10 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` ×3 | *(no column)* | *(no column)* | ❌ matrix-drift |
| REQ-LOG-015 | Before a hand-off (jump, programming mode), flush the ring **and** the sink, bounded by time and by a no-progress count; the result never blocks the hand-off | ADR-0023 D13 | `shared/log/src/log.c` | `shared/log/tests/test_log.c` ×5 | *(no column)* | *(no column)* | ✅ |
| REQ-LOG-016 | Each app image reports every task's stack high-water (task id, free words) right after each `APP_ALIVE`, as `LOG_EVT_TASK_STACK`, so the bench can check it against the static bound | ADR-0025 D5 | `node_a_gateway/app/src/health_task.c`<br>`node_b_actuator/proj_cm7/src/main.c` | `host_tools/tests/test_bench_summary.py` ×2 | *(no column)* | *(no column)* | ✅ |

## REQ-NVM

| REQ | Requirement | Design | Traces | Impl | Test | On silicon | Observed by | Status |
|---|---|---|---|---|---|---|---|---|
| REQ-NVM-001 | A read gives bytes from exactly one save, never a mix | ARC-NVM-040 | ADR-0028 D2, D4 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ✅ |
| REQ-NVM-002 | *Saved* is reported only when the value is durable and checked | ARC-NVM-022, ARC-NVM-034, ARC-NVM-035, ARC-NVM-040, ARC-NVM-041, ARC-NVM-071, ARC-NVM-073, ARC-NVM-080 | ADR-0028 D4 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ❌ no-impl, no-test |
| REQ-NVM-003 | The old value stays until the new one is complete | ARC-NVM-021, ARC-NVM-042, ARC-NVM-044, ARC-NVM-052, ARC-NVM-054, ARC-NVM-068 | ADR-0028 D4, D5 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ✅ |
| REQ-NVM-004 | Every read reports a result; damaged data is never handed out as good | ARC-NVM-012, ARC-NVM-015, ARC-NVM-021, ARC-NVM-022, ARC-NVM-035, ARC-NVM-051, ARC-NVM-061, ARC-NVM-080 | ADR-0028 D3, D6 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ❌ no-impl, no-test |
| REQ-NVM-005 | Chosen blocks are kept in two copies | ARC-NVM-107 | ADR-0028 D13 | — | — | deferred — slice 2 | n/a — slice 2 | ❌ no-impl, no-test |
| REQ-NVM-006 | No content of the flash can fault the CPU | ARC-NVM-020, ARC-NVM-021 | ADR-0028 D6; ADR-0024 D3, D4 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ✅ |
| REQ-NVM-007 | One hardware-independent package; it touches only its own area | ARC-NVM-001, ARC-NVM-002, ARC-NVM-003, ARC-NVM-021, ARC-NVM-036, ARC-NVM-037 | ADR-0028 D1, D6, D14; ADR-0001; ADR-0004 | — | — | deferred — integration into both nodes, after slice 1 is scored | structural — flash only through `hal_flash_if_t`, addresses only from the config; the host fake sees every access | ❌ no-impl, no-test |
| REQ-NVM-008 | Nothing usable: the default value, if configured, and the result says so | ARC-NVM-101, ARC-NVM-102 | ADR-0028 D12; ADR-0024 D3 | — | — | deferred — slice 2 | n/a — slice 2 | ❌ no-impl, no-test |
| REQ-NVM-009 | Reads and saves are jobs, one at a time per area | ARC-NVM-010, ARC-NVM-011 | ADR-0028 D6 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ✅ |
| REQ-NVM-010 | Each node's layout is one TOML file; a tool checks it and generates the C config | ARC-NVM-103, ARC-NVM-104, ARC-NVM-108 | ADR-0028 D9; ADR-0004 | — | — | n/a — a host tool, not target behaviour | structural — the generator refuses a bad layout, and its `--check` runs in CI | ❌ no-impl, no-test |
| REQ-NVM-011 | A failed save is reported, and the last saved value stays the answer | ARC-NVM-043, ARC-NVM-055, ARC-NVM-057, ARC-NVM-067 | ADR-0028 D4 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` with the result *failed* (ADR-0028 D7) | ❌ no-impl, no-test |
| REQ-NVM-012 | A bank switch loses no block, also one this software does not know | ARC-NVM-108, ARC-NVM-050, ARC-NVM-051, ARC-NVM-052, ARC-NVM-053 | ADR-0028 D5 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ❌ no-impl, no-test |
| REQ-NVM-013 | After a power loss, every start gives the same answer | ARC-NVM-060, ARC-NVM-068, ARC-NVM-061, ARC-NVM-066, ARC-NVM-067, ARC-NVM-063, ARC-NVM-070, ARC-NVM-071, ARC-NVM-073 | ADR-0028 D10 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ✅ |
| REQ-NVM-014 | The flash format is frozen with the first release | ARC-NVM-030, ARC-NVM-031, ARC-NVM-032, ARC-NVM-033, ARC-NVM-036, ARC-NVM-062, ARC-NVM-110, ARC-NVM-111, ARC-NVM-112 | ADR-0028 D2, D11 | — | — | deferred — integration into both nodes, after slice 1 is scored | structural — a test compares the bytes with a fixed image | ❌ no-impl, no-test |
| REQ-NVM-015 | Data of another version is recognised, and converted if possible | ARC-NVM-105, ARC-NVM-106 | ADR-0028 D12 | — | — | deferred — slice 2 | n/a — slice 2 | ❌ no-impl, no-test |
| REQ-NVM-016 | In read-only mode the flash is never changed | ARC-NVM-013, ARC-NVM-072 | ADR-0028 D6, D11 | — | — | deferred — integration into both nodes, after slice 1 is scored | structural — the host fake counts every erase and program call | ✅ |
| REQ-NVM-017 | Erases run only when the application allows them | ARC-NVM-109, ARC-NVM-014, ARC-NVM-016, ARC-NVM-056, ARC-NVM-066 | ADR-0028 D6, D10 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) | ❌ no-impl, no-test |
| REQ-NVM-018 | The bootloader treats shared values as untrusted input | ARC-NVM-113 | ADR-0028 D11 | — | — | deferred — slice 3 | n/a — slice 3 | ❌ no-impl, no-test |
| REQ-NVM-019 | A broken area can be cleared, but only on request | ARC-NVM-064, ARC-NVM-065 | ADR-0028 D15 | — | — | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` with the kind *clear* (ADR-0028 D7) | ❌ no-impl, no-test |

## REQ-SECOC

| REQ | Requirement | Traces | Impl | Test | On silicon | Observed by | Status |
|---|---|---|---|---|---|---|---|
| REQ-SECOC-001 | Protected messages authenticated; unauthenticated dropped before decode | ADR-0021 D1, D9; ADR-0016; ADR-0023 D11 | `node_a_gateway/app/src/secoc_app.c`<br>`node_b_actuator/proj_cm7/src/secoc_app.c`<br>`shared/secoc/src/secoc.c`<br>`shared/secoc/src/secoc_rx.c` | `shared/secoc/tests/test_secoc.c` ×6<br>`shared/secoc/tests/test_secoc_rx.c` ×7 | `docs/bench/2026-10-24/regression_r.md` (R2: 5/5 attacks dropped, no 0x120 accept) | `LOG_EVT_SECOC_REJECT_MAC` per attack frame; no `LOG_EVT_SECOC_ACCEPT` on `0x120` | ✅ |
| REQ-SECOC-002 | MAC is AES-CMAC truncated to 8 B, constant-time compared | ADR-0021 D1 | `shared/secoc/src/secoc.c` | `shared/secoc/tests/test_secoc.c` ×2 | `docs/bench/2026-10-24/regression_r.md` (8 B MAC on the wire, cross-node verify; bit-flipped MAC refused). Constant-time compare: host-verified only | bus `0x121` (8 B MAC on the wire) + `LOG_EVT_SECOC_REJECT_MAC` (bit-flipped MAC) | ✅ |
| REQ-SECOC-003 | Secured frame layout `PDU∥freshness(4)∥MAC(8)`, one CAN FD frame, LE wire | ADR-0021 D2, D3 | `shared/secoc/src/secoc.c` | `shared/secoc/tests/test_secoc.c` ×6 | `docs/bench/2026-10-24/bus_round2.txt` (every secured frame: PDU ∥ epoch/ctr ∥ 8 B MAC, one CAN FD frame, padded to 16 B) | bus `0x121`, `0x200` (frame layout on the wire) | ✅ |
| REQ-SECOC-004 | MAC input binds a Data ID: `CMAC(DataID∥freshness∥PDU)` | ADR-0021 D2 | `shared/secoc/src/secoc.c` | `shared/secoc/tests/test_secoc.c` | `docs/bench/2026-10-24/regression_r.md` (crossid: genuine 0x121 bytes on 0x120 → REJECT_MAC) | `LOG_EVT_SECOC_REJECT_MAC` (genuine `0x121` bytes sent on `0x120`) | ✅ |
| REQ-SECOC-005 | Freshness = `epoch(u16)∥counter(u16)`; counter is per CAN-ID | ADR-0021 D3 | `shared/secoc/src/secoc_freshness.c` | `shared/secoc/tests/test_secoc_freshness.c` ×2 | `docs/bench/2026-10-24/bus_round2.txt` (Node B, 4 boots: 0x2F0 at ctr 1, then 0x200 also at ctr 1 in the same epoch) + `docs/bench/2026-10-24/nodeA_round2.txt` (Node A accepts that 0x200 ctr 1 each time) | bus `0x200`, `0x2F0` (epoch ∥ counter per CAN ID on the wire) | ✅ |
| REQ-SECOC-006 | Epoch shared per-node, persisted, `++`/boot; `commit(E+1)` durable **before** spend | ADR-0021 D3, D8 | `shared/secoc/src/secoc_freshness.c`<br>`shared/secoc_store/src/secoc_store.c` ×2 | `shared/secoc/tests/test_freshness_store.c` ×6<br>`shared/secoc/tests/test_secoc_freshness.c` ×3<br>`shared/secoc_store/tests/test_secoc_store.c` ×6 | `docs/bench/2026-10-24/epochs_power_cycle.md` (5 power cycles, epochs strictly +1 on both nodes) | bus `0x121`, `0x200` (each sender epoch +1 per power cycle) | ✅ |
| REQ-SECOC-007 | Receiver accept rule (floor + per-ID high-water); MAC-check before freshness update | ADR-0021 D4 | `shared/secoc/src/secoc_freshness.c` ×2<br>`shared/secoc/src/secoc_rx.c` | `shared/secoc/tests/test_secoc_freshness.c` ×6<br>`shared/secoc/tests/test_secoc_rx.c` ×5 | `docs/bench/2026-10-24/g2_g3_reset_replay.md` (G2: old frame refused after a Node B reset) | `LOG_EVT_SECOC_REJECT_FRESHNESS` (an old frame replayed) | ✅ |
| REQ-SECOC-008 | Receiver-reset resync via authenticated `FRESHNESS_SYNC`, both receivers (0x2F0 B→A, 0x1F0 A→B); `floor=persisted+1` | ADR-0021 D5; ADR-0002 | `node_a_gateway/app/src/secoc_app.c` ×2<br>`node_b_actuator/proj_cm7/src/secoc_app.c` ×2<br>`shared/secoc/src/secoc_freshness.c` ×2<br>`shared/secoc/src/secoc_rx.c` | `shared/secoc/tests/test_secoc_freshness.c`<br>`shared/secoc/tests/test_secoc_resync.c` ×3<br>`shared/secoc/tests/test_secoc_rx.c` | B-receiver: `docs/bench/2026-10-24/g2_g3_reset_replay.md` (G3: 4 Node B resets, A resyncs within 20 ms). A-receiver (0x1F0): `docs/bench/2026-11-01/f014_gateway_reboot.md` (3 Node A resets, telemetry back within 36 ms each, 0/0/1 rejects; a replayed 0x1F0 refused) | `LOG_EVT_SECOC_RESYNC` (both receiver directions) | ✅ |
| REQ-SECOC-009 | Counter rollover bumps the epoch (durable) and resets counters | ADR-0021 D3 | `shared/secoc/src/secoc_freshness.c` | `shared/secoc/tests/test_secoc_freshness.c` ×2 | deferred — host-verified only. A wrap needs ~22 min of `0x200` at 20 ms; the longest capture reached ctr 34964. Capture one on the next long bench run (M5-R8) | bus `0x200` (the epoch bumps at the counter wrap; not captured yet, see On silicon) | ✅ |
| REQ-SECOC-010 | `key_id`-selected key; unknown `key_id` ⇒ fail (never key 0) | ADR-0021 D6; ADR-0019 D3 | `shared/crypto/src/crypto_keystore.c` | `shared/crypto/tests/test_crypto_error.c`<br>`shared/crypto/tests/test_crypto_mac.c` ×2<br>`shared/secoc/tests/test_secoc.c` | `docs/bench/2026-10-24/kat_f010.md` (a crypto failure reaches the caller as an error). Unknown key_id itself: host-verified only | `LOG_EVT_CRYPTO_ERROR` (`op` 3, `reason` 5 refused: the M0+ answers an unknown `key_id` with an error, not a tag; ADR-0023 D12) | ✅ |
| REQ-SECOC-011 | Secret key resides only in the M0+ image; app uses the MAC oracle only | ADR-0021 D6, D7; ADR-0017; ADR-0020 | `node_a_gateway/bootloader/proj_cm0p/src/crypto_ops_cm0p.c`<br>`node_b_actuator/proj_cm0p/src/crypto_ops_cm0p.c`<br>design-only: `node_a_gateway/bootloader/proj_cm0p/src/crypto_ops_cm0p.c`<br>design-only: `node_b_actuator/proj_cm0p/src/crypto_ops_cm0p.c` | `shared/crypto/tests/test_crypto_mac.c` | `docs/bench/2026-10-30/key_residency.md` (key bytes in both CM0+ ELFs, absent from the CM4 FBL, CM4 app and CM7 app) | structural — key bytes only in the CM0+ ELFs (`host_tools/check_key_residency.py`) | ✅ |
| REQ-SECOC-012 | `CRYPTO_OP_MAC=0x03` generic op: `key_id∥len∥msg ⇒ tag[16]` | ADR-0021 D7; ADR-0017 D3 | `shared/crypto/src/crypto_msg.c` ×4 | `shared/crypto/tests/test_crypto_error.c` ×6<br>`shared/crypto/tests/test_crypto_mac.c` ×3 | `docs/bench/2026-10-24/kat_f010.md` (op returns an error, not a tag, on a crypto fault; NIST tags on both CM0+) | `LOG_EVT_CRYPTO_ERROR` (a failed op names `op` 3 and why, e.g. `reason` 2 when the M0+ is dead; a working op shows as `LOG_EVT_SECOC_ACCEPT`) | ✅ |
| REQ-SECOC-013 | Telemetry `0x200` (B→A) is authenticated on the same path | ADR-0021 D7 | `node_b_actuator/proj_cm7/src/secoc_app.c`<br>`shared/secoc/src/secoc.c` | `shared/secoc/tests/test_secoc.c` | `docs/bench/2026-10-24/nodeA_round2.txt` (Node A SECOC_ACCEPT on 0x200, continuous counters) | `LOG_EVT_SECOC_ACCEPT` on `0x200` | ✅ |

## ARC-NVM

The binding statements of `docs/architecture/nvm.md`.

| ARC | Statement | Requirements | Impl | Test | Status |
|---|---|---|---|---|---|
| ARC-NVM-001 | Fee knows block IDs, versions and lengths, but not what a block means. NvM knows no bank and no address. | REQ-NVM-007 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_start.c` | ✅ |
| ARC-NVM-002 | Fee and NvM reach the flash only through `hal_flash_if_t` and include no vendor header. | REQ-NVM-007 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_start.c` | ✅ |
| ARC-NVM-003 | Fee accesses only the two banks of its area. `fee_init` refuses a configuration that can't work before it touches the flash. | REQ-NVM-007 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_start.c` ×16 | ✅ |
| ARC-NVM-010 | Fee runs one job at a time: a read, a save, an invalidation or a clear. A request during a job, or before the start has finished, is refused and changes nothing. | REQ-NVM-009 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_read.c` ×5<br>`shared/eeprom_emu/tests/test_fee_write.c` | ✅ |
| ARC-NVM-011 | One call of `fee_main` makes at most one erase or program call, or at most 8 reads and blank checks of up to 32 bytes each. | REQ-NVM-009 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_start.c` ×2<br>`shared/eeprom_emu/tests/test_fee_switch.c`<br>`shared/eeprom_emu/tests/test_fee_write.c` | ✅ |
| ARC-NVM-012 | Every job ends with one of the results in Table 4. | REQ-NVM-004 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_read.c` ×5 | ✅ |
| ARC-NVM-013 | `FEE_READ_ONLY` never erases or programs, whatever it finds. | REQ-NVM-016 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_read.c`<br>`shared/eeprom_emu/tests/test_fee_start.c` ×3 | ✅ |
| ARC-NVM-014 | Fee starts an erase only while `fee_allow_erase` is on. A save that needs one while it is off ends with `FEE_ERASE_NEEDED`, and the last saved value stays the answer. So no job ever waits for the permission, and reads are never blocked by it. | REQ-NVM-017 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_switch.c` ×5<br>`shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-015 | Version and length (1 to 2048 bytes) are stored with every value, and `fee_info` reports them after a read. | REQ-NVM-004 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_read.c` ×2 | ✅ |
| ARC-NVM-016 | `fee_erase_due` is true as long as the bank that is not active is not ready for a switch. | REQ-NVM-017 | `shared/eeprom_emu/src/fee.c` ×4 | `shared/eeprom_emu/tests/test_fee_switch.c` ×4<br>`shared/eeprom_emu/tests/test_fee_write.c` ×2 | ✅ |
| ARC-NVM-020 | Fee reads the flash only with `read_checked`, and only where `blank_check` found it not blank. It never uses the plain `read`. | REQ-NVM-006 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_read.c`<br>`shared/eeprom_emu/tests/test_fee_start.c` ×2 | ✅ |
| ARC-NVM-021 | Words 0 to 3 of an entry also count as damaged when the kind is unknown, the length or place is not allowed for the kind, or the data does not lie between the entry and the end of the bank, on a word boundary and below the data of all good entries before it. So Fee never reads outside the bank, whatever is in the flash. An entry with *no* in `DECIDED` sets no such limit: its data neither damages a later entry nor ends the search. | REQ-NVM-003, REQ-NVM-004, REQ-NVM-006, REQ-NVM-007 | `shared/eeprom_emu/src/fee.c` ×4 | `shared/eeprom_emu/tests/test_fee_decide.c` ×6<br>`shared/eeprom_emu/tests/test_fee_read.c` ×9 | ✅ |
| ARC-NVM-022 | A `blank_check` that returns an error says nothing about the flash: Fee never takes it for *blank* and never skips the place. A read then ends with `FEE_FAILED`, a save has a failed step, and a start ends in `BROKEN` and erases or programs nothing more. An error of `read_checked` counts as a damaged word. | REQ-NVM-002, REQ-NVM-004 | `shared/eeprom_emu/src/fee.c` ×7 | `shared/eeprom_emu/tests/test_fee_switch.c`<br>`shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-030 | The bank header is stored as in Table 5 and in the example. | REQ-NVM-014 | `shared/eeprom_emu/src/fee.c` ×2<br>`shared/eeprom_emu/src/fee_format.c` ×3 | `shared/eeprom_emu/tests/test_fee_format.c` ×6<br>`shared/eeprom_emu/tests/test_fee_write.c` | ✅ |
| ARC-NVM-031 | An entry is stored as in Table 6 and in the example. Its data is padded with zeros to full words. | REQ-NVM-014 | `shared/eeprom_emu/src/fee_format.c` ×5 | `shared/eeprom_emu/tests/test_fee_format.c` ×12 | ✅ |
| ARC-NVM-032 | Entries are appended from the front of the bank, data from the back. At least one blank entry stays between them. | REQ-NVM-014 | `shared/eeprom_emu/src/fee.c`<br>`shared/eeprom_emu/src/fee_format.c` | `shared/eeprom_emu/tests/test_fee_format.c`<br>`shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-033 | All words are little-endian, and all CRCs are CRC-32 (IEEE 802.3). | REQ-NVM-014 | `shared/eeprom_emu/src/fee_format.c` ×2 | `shared/eeprom_emu/tests/test_fee_format.c` ×3 | ✅ |
| ARC-NVM-034 | An entry is complete when `VALID` or a *yes* in `DECIDED` is good, and `DECIDED` is not *no*. The current value of an ID is its newest complete entry in the active bank with the higher number. | REQ-NVM-002 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_decide.c` ×3<br>`shared/eeprom_emu/tests/test_fee_read.c` ×18 | ✅ |
| ARC-NVM-035 | If the current value is damaged, the result is `FEE_LOST`. Fee never returns an older one instead. | REQ-NVM-002, REQ-NVM-004 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_read.c` ×7<br>`shared/eeprom_emu/tests/test_fee_switch.c` | ✅ |
| ARC-NVM-036 | The application area is where Table 7 says, on both nodes. Its place and bank size never change after the first release. | REQ-NVM-007, REQ-NVM-014 | — | — | ❌ no-impl, no-test |
| ARC-NVM-037 | The two reserved areas are used by nobody else, also while they are empty. | REQ-NVM-007 | — | — | ❌ no-impl, no-test |
| ARC-NVM-040 | A save programs words 0 to 3 of its entry, the data, `VALID` and `DECIDED`, in this order. Each is read back before the next one is programmed. | REQ-NVM-001, REQ-NVM-002 | `shared/eeprom_emu/src/fee.c` ×5 | `shared/eeprom_emu/tests/test_fee_write.c` ×5 | ✅ |
| ARC-NVM-041 | `FEE_OK` is reported only after `VALID` was read back. | REQ-NVM-002 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-042 | A save programs nothing but its own entry and data, and erases nothing. If they don't fit, Fee switches the bank first (5.2). | REQ-NVM-003 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_switch.c` ×5<br>`shared/eeprom_emu/tests/test_fee_write.c` ×4 | ✅ |
| ARC-NVM-043 | If a step fails before `VALID` is good, the entry gets *no* in `DECIDED`. Fee switches the bank and tries once more, then reports `FEE_FAILED`. An entry place that is still blank after that is not used up, because a search ends there: Fee blank-checks the whole entry, in a step of its own (ARC-NVM-011), and if it is blank, does not count it and does not move the limit of the data. If that check fails, the next save switches the bank first (ARC-NVM-022). | REQ-NVM-011 | `shared/eeprom_emu/src/fee.c` ×4 | `shared/eeprom_emu/tests/test_fee_switch.c` ×6<br>`shared/eeprom_emu/tests/test_fee_write.c` ×5 | ✅ |
| ARC-NVM-044 | New data ends where the lowest data of all good entries begins, also of those with *no* in `DECIDED`. If that place is not blank, Fee programs nothing there and switches the bank. | REQ-NVM-003 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_decide.c`<br>`shared/eeprom_emu/tests/test_fee_switch.c`<br>`shared/eeprom_emu/tests/test_fee_write.c` ×2 | ✅ |
| ARC-NVM-050 | A switch copies the newest value of every ID it finds, with its version, whether this software knows the ID or not. | REQ-NVM-012 | `shared/eeprom_emu/src/fee.c`<br>`shared/eeprom_emu/src/fee_format.c` | `shared/eeprom_emu/tests/test_fee_format.c` ×2<br>`shared/eeprom_emu/tests/test_fee_switch.c` ×5 | ✅ |
| ARC-NVM-051 | A lost value is copied as an entry of kind *lost*. An invalidated ID is not copied. | REQ-NVM-004, REQ-NVM-012 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_switch.c` ×3 | ✅ |
| ARC-NVM-052 | `ACTIVE` is programmed only after every copied entry was read back. Until then, the old bank is neither erased nor programmed. | REQ-NVM-003, REQ-NVM-012 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_switch.c` ×4 | ✅ |
| ARC-NVM-053 | The index holds 64 IDs. A read of an ID that is not in it searches the entries of the bank instead. If a bank has data of more IDs (an invalidated ID is not counted), Fee starts no switch, and a save that needs one ends with `FEE_FAILED`. The same holds for a save whose entry and data would not fit even in an empty bank next to the copy of all live values: a switch could not help, and would only use up two erases. | REQ-NVM-012 | `shared/eeprom_emu/src/fee.c` ×6 | `shared/eeprom_emu/tests/test_fee_decide.c`<br>`shared/eeprom_emu/tests/test_fee_read.c` ×2<br>`shared/eeprom_emu/tests/test_fee_switch.c` ×3 | ✅ |
| ARC-NVM-054 | A bank is used as the target without an erase only if `READY` is good and every other word is blank. | REQ-NVM-003 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_decide.c`<br>`shared/eeprom_emu/tests/test_fee_switch.c` ×3 | ✅ |
| ARC-NVM-055 | If a step fails in the target bank, Fee erases it and tries once more. If that fails too, the save ends with `FEE_FAILED` and the old bank stays active. | REQ-NVM-011 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_switch.c` ×6<br>`shared/eeprom_emu/tests/test_fee_write.c` ×2 | ✅ |
| ARC-NVM-056 | After a switch, Fee erases the old bank in advance, as soon as erases are allowed, then programs `READY`. This is not a job: a request is accepted between two sectors and done first. | REQ-NVM-017 | — | — | ❌ no-impl, no-test |
| ARC-NVM-057 | If that erase fails, Fee goes on saving in the active bank. It tries the erase again when the next switch needs the bank. | REQ-NVM-011 | — | — | ❌ no-impl, no-test |
| ARC-NVM-060 | A bank is active when its header is valid, its decision is not *no*, and `ACTIVE` or a *yes* in `DECIDED` or `SETTLED` is good. The decision is what `SETTLED` says. If that is neither *yes* nor *no*, it is what `DECIDED` says. | REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×4 | `shared/eeprom_emu/tests/test_fee_decide.c` ×7<br>`shared/eeprom_emu/tests/test_fee_start.c` ×14<br>`shared/eeprom_emu/tests/test_fee_switch.c` | ✅ |
| ARC-NVM-061 | Without an active bank, Fee looks at every entry place of both banks. If one of them has good words 0 to 3 or a good `VALID`, there may be data: the state is `BROKEN` and nothing is erased. Otherwise there is none, whatever the headers and marks hold. | REQ-NVM-004, REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_start.c` ×8<br>`shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-062 | If the header of either bank has a good CRC but another format, the state is `BROKEN`. In this state every request except `fee_clear` is refused, and nothing else erases or programs. This is checked before ARC-NVM-060, 061, 066 and 068: Fee can't judge the entries of a format it doesn't know. | REQ-NVM-014 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_start.c` ×6<br>`shared/eeprom_emu/tests/test_fee_write.c` | ✅ |
| ARC-NVM-063 | Bank numbers go from 1 to `0xFFFF_FFFE`. A header with another number is not valid. In the last bank a save that doesn't fit ends with `FEE_FAILED`. | REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_start.c` ×6<br>`shared/eeprom_emu/tests/test_fee_switch.c` ×3 | ✅ |
| ARC-NVM-064 | `fee_clear` erases both banks and formats the area like a new chip. It is accepted in writing mode, in the states `IDLE` and `BROKEN`. It is a job: if erases are not allowed, it ends with `FEE_ERASE_NEEDED` and changes nothing. | REQ-NVM-019 | — | — | ❌ no-impl, no-test |
| ARC-NVM-065 | Fee never clears an area by itself, whatever it finds. | REQ-NVM-019 | — | — | ❌ no-impl, no-test |
| ARC-NVM-066 | Without another format (ARC-NVM-062), an active bank or data, Fee formats bank 0 with number 1 in writing mode. If bank 0 is not blank, it is erased first, and the start waits until erases are allowed. | REQ-NVM-013, REQ-NVM-017 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_write.c` ×7 | ✅ |
| ARC-NVM-067 | For this erase, Fee first programs *no* into `DECIDED` and `SETTLED` of bank 0, each if it is blank, then erases the sectors, the one with the header last. The *no* waits for the permission too, and the erase goes on if programming it fails. | REQ-NVM-011, REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_write.c` ×4 | ✅ |
| ARC-NVM-068 | Bank 0 is also active if no bank is active by ARC-NVM-060, its header is valid with number 1, its decision is not *no*, it has an entry with good words 0 to 3 or a good `VALID`, and bank 1 has none. | REQ-NVM-003, REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` | `shared/eeprom_emu/tests/test_fee_write.c` ×3 | ✅ |
| ARC-NVM-070 | In writing mode, the start programs *yes* or *no* into a blank `DECIDED` of the last entry and of both bank headers, before the first answer. | REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_decide.c` ×12 | ✅ |
| ARC-NVM-071 | In writing mode, Fee copies everything into a clean bank before the first answer in two cases: the last entry is not complete (ARC-NVM-034), or a decision is not settled: the `DECIDED` of the last entry, or a `SETTLED` that ARC-NVM-073 asks for, can't be read, reads as neither *yes* nor *no*, or does not read back as the decision just programmed. If that needs an erase, the start waits until erases are allowed. If the copy can't be made (ARC-NVM-053, 055), Fee goes on in the active bank with the marks as they read. | REQ-NVM-002, REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×5 | `shared/eeprom_emu/tests/test_fee_decide.c` ×17<br>`shared/eeprom_emu/tests/test_fee_switch.c` | ✅ |
| ARC-NVM-072 | In read-only mode nothing is decided or programmed. ARC-NVM-034 applies to the marks as they read at this start. | REQ-NVM-016 | `shared/eeprom_emu/src/fee.c` ×2 | `shared/eeprom_emu/tests/test_fee_decide.c` ×5<br>`shared/eeprom_emu/tests/test_fee_start.c` ×2 | ✅ |
| ARC-NVM-073 | `SETTLED` repeats the decision of a bank header, and is programmed after `DECIDED`: by the first format, by a switch, and in writing mode by the start if it is blank, before the first answer. In the active bank it is *yes*. In the other bank the start asks for a *no*, but only if a header word other than `READY` is not blank there (`SETTLED` included), and the header is not valid or has a higher number than the active bank. A valid header with a lower number is the old bank: it can't win, so its `SETTLED` is left alone. What counts is how the words read at this start. | REQ-NVM-002, REQ-NVM-013 | `shared/eeprom_emu/src/fee.c` ×3 | `shared/eeprom_emu/tests/test_fee_decide.c` ×7<br>`shared/eeprom_emu/tests/test_fee_switch.c` ×2<br>`shared/eeprom_emu/tests/test_fee_write.c` | ✅ |
| ARC-NVM-080 | Each finished job sends the contract event `LOG_EVT_NVM_JOB` once. `arg0` is the bank number (high half) and entry number (low half) of the current value, or 0. `arg1` is the block ID (bits 31 to 16), the kind of job (bits 15 to 8: 1 read, 2 save, 3 invalidate, 4 clear) and the result (bits 7 to 0, in the order of Table 4 from 0). | REQ-NVM-002, REQ-NVM-004 | — | — | ❌ no-impl, no-test |
| ARC-NVM-101 | NvM uses the default only when a block has no data or is lost. The result says so, and the flash is not changed. | REQ-NVM-008 | — | — | ❌ no-impl, no-test |
| ARC-NVM-102 | A block whose loss must be noticed has no default in the layout. | REQ-NVM-008 | — | — | ❌ no-impl, no-test |
| ARC-NVM-103 | The layout file lists every user of the work flash, also those that are not NVM blocks. The generator refuses areas that overlap or are not aligned, an ID used twice and an unknown key. It then names the rule and the entry, and writes nothing. The same layout always gives the same files. | REQ-NVM-010 | — | — | ❌ no-impl, no-test |
| ARC-NVM-104 | CI compares the layout with the one of the last release: no reused ID, no changed length without a new version, no changed frozen block. The blocks of both layouts together are at most 64 and fill at most half a bank, counted as 24 bytes plus the padded length for each. | REQ-NVM-010 | — | — | ❌ no-impl, no-test |
| ARC-NVM-105 | When a block has another version, NvM calls the block's conversion function and saves the result. | REQ-NVM-015 | — | — | ❌ no-impl, no-test |
| ARC-NVM-106 | Without such a function, the result is `NVM_OTHER_VERSION`. The default is not used, and the flash is not changed. | REQ-NVM-015 | — | — | ❌ no-impl, no-test |
| ARC-NVM-107 | A redundant block is kept in two copies in different sectors. If one is damaged, NvM uses the other, reports it, and writes the damaged one again. | REQ-NVM-005 | — | — | ❌ no-impl, no-test |
| ARC-NVM-108 | A block that is no longer needed moves to the list of retired IDs in the layout. NvM invalidates the retired IDs at the start. A block the bootloader reads can't be retired. | REQ-NVM-010, REQ-NVM-012 | — | — | ❌ no-impl, no-test |
| ARC-NVM-109 | NvM keeps a save that ended with `FEE_ERASE_NEEDED` in its queue, goes on with other blocks, and repeats it when erases are allowed. | REQ-NVM-017 | — | — | ❌ no-impl, no-test |
| ARC-NVM-110 | The bootloader opens the application's area only in read-only mode, with the Fee code of its release. | REQ-NVM-014 | — | — | ❌ no-impl, no-test |
| ARC-NVM-111 | A block with `"fbl"` in `readers` is frozen after its first release: ID, version, length and labels. A change gets a new block, and the application keeps writing the old one. | REQ-NVM-014 | — | — | ❌ no-impl, no-test |
| ARC-NVM-112 | An area has one writer. The bootloader and the CM0+ image save only in their own areas (4.2). | REQ-NVM-014 | — | — | ❌ no-impl, no-test |
| ARC-NVM-113 | For the bootloader, a shared value is untrusted input: it checks the range, has a safe built-in value, and never uses it to decide which software may run, whether a signature is valid, or whether an older version is allowed. | REQ-NVM-018 | — | — | ❌ no-impl, no-test |

## Gaps

- **ARC-NVM-036** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-036** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-037** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-037** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-056** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-056** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-057** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-057** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-064** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-064** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-065** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-065** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-080** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-080** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-101** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-101** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-102** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-102** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-103** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-103** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-104** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-104** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-105** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-105** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-106** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-106** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-107** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-107** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-108** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-108** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-109** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-109** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-110** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-110** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-111** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-111** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-112** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-112** · `no-test` · no test tag (and no design-only tag)
- **ARC-NVM-113** · `no-impl` · no impl tag (and no design-only tag)
- **ARC-NVM-113** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG** · `no-silicon-col` · requirements file has no "On silicon" column — `docs/requirements/logging.md`
- **REQ-LOG-001** · `matrix-drift` · matrix names `test_log`, but it has no test tag for REQ-LOG-001 — `docs/requirements/logging.md`
- **REQ-LOG-001** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-003** · `matrix-drift` · matrix names `test_log_decode`, but it has no test tag for REQ-LOG-003 — `docs/requirements/logging.md`
- **REQ-LOG-007** · `matrix-drift` · matrix names `test_bvt_harness`, but no such test file exists — `docs/requirements/logging.md`
- **REQ-LOG-007** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-LOG-007** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-008** · `matrix-drift` · matrix names `test_log_events`, but no such test file exists — `docs/requirements/logging.md`
- **REQ-LOG-008** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-LOG-008** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-011** · `matrix-drift` · matrix names `test_log`, but it has no test tag for REQ-LOG-011 — `docs/requirements/logging.md`
- **REQ-LOG-011** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-012** · `matrix-drift` · matrix names `test_log_events`, but no such test file exists — `docs/requirements/logging.md`
- **REQ-LOG-012** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-LOG-012** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-013** · `matrix-drift` · matrix names `test_log_decode`, but it has no test tag for REQ-LOG-013 — `docs/requirements/logging.md`
- **REQ-LOG-013** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-LOG-013** · `no-test` · no test tag (and no design-only tag)
- **REQ-LOG-014** · `matrix-drift` · matrix names `test_bvt_harness`, but no such test file exists — `docs/requirements/logging.md`
- **REQ-NVM-002** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-002** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-004** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-004** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-005** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-005** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-007** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-007** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-008** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-008** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-010** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-010** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-011** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-011** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-012** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-012** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-014** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-014** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-015** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-015** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-017** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-017** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-018** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-018** · `no-test` · no test tag (and no design-only tag)
- **REQ-NVM-019** · `no-impl` · no impl tag (and no design-only tag)
- **REQ-NVM-019** · `no-test` · no test tag (and no design-only tag)

## Deferred on silicon

- **REQ-NVM-001** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-002** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-003** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-004** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-005** — deferred — slice 2
- **REQ-NVM-006** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-007** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-008** — deferred — slice 2
- **REQ-NVM-009** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-011** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-012** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-013** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-014** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-015** — deferred — slice 2
- **REQ-NVM-016** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-017** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-NVM-018** — deferred — slice 3
- **REQ-NVM-019** — deferred — integration into both nodes, after slice 1 is scored
- **REQ-SECOC-009** — deferred — host-verified only. A wrap needs ~22 min of `0x200` at 20 ms; the longest capture reached ctr 34964. Capture one on the next long bench run (M5-R8)

## Contract events not named by a requirement

Informational, not gated: a contract event is assertable API (REQ-LOG-008), so each
should prove some requirement's "Observed by"; some are infrastructure instead.

- `LOG_EVT_APP_ALIVE`
- `LOG_EVT_APP_JUMP`
- `LOG_EVT_APP_REJECT`
- `LOG_EVT_BOOT`
- `LOG_EVT_OVERFLOW`
- `LOG_EVT_TASK_STACK`
- `LOG_EVT_UDS_SECURITY`
- `LOG_EVT_UDS_SESSION`

## ADR coverage (informational, not gated)

Accepted ADRs without a test tag are listed, not failed: M1–M4 tags are backfilled
opportunistically (`docs/traceability-convention.md` §6).

| ADR | Title | Status | Impl tags | Test tags | Note |
|---|---|---|---|---|---|
| ADR-0001 | Keep hardware-independent logic host-testable | accepted | 0 | 0 | no test tag |
| ADR-0002 | CAN ID allocation scheme | accepted | 0 | 0 | no test tag |
| ADR-0003 | Adopt MISRA C:2012 as the coding standard | accepted | 0 | 0 | no test tag |
| ADR-0004 | Bootloader + application split in one mono-repo | accepted | 0 | 0 | no test tag |
| ADR-0005 | FreeRTOS for the application; custom scheduler as a standalone deep-dive | accepted | 0 | 0 | no test tag |
| ADR-0006 | Security architecture — vetted primitives, two-layer secure boot | accepted | 0 | 0 | no test tag |
| ADR-0007 | Boot-state persistence — `.noinit` shared region + backup registers, reset-cause classification | accepted | 0 | 0 | no test tag |
| ADR-0008 | Boot-decision policy, knock window, and the app jump | accepted | 0 | 0 | no test tag |
| ADR-0009 | Scheduler design — fixed-priority preemptive with portable core | accepted | 0 | 0 | no test tag |
| ADR-0010 | FreeRTOS integration for the Node A application | accepted | 0 | 0 | no test tag |
| ADR-0011 | CANFD channel configuration for the Node A application | accepted | 0 | 0 | no test tag |
| ADR-0012 | UDS diagnostic-stack layering (M3) | accepted | 0 | 0 | no test tag |
| ADR-0013 | ISO-TP transport configuration (M3) | accepted | 0 | 0 | no test tag |
| ADR-0014 | UDS session and security-access design (M3) | accepted | 0 | 0 | no test tag |
| ADR-0015 | Resource & lifecycle manager (`sysmgr`) and the fail-safe catalog | accepted | 0 | 0 | no test tag |
| ADR-0016 | App signature verification — the FBL→app authenticity layer (M4) | accepted | 0 | 0 | no test tag |
| ADR-0017 | M4↔M0+ crypto-service architecture — the offload boundary (M4) | accepted | 0 | 0 | no test tag |
| ADR-0018 | Cross-core IPC transport — shared-RAM mailbox + hardware semaphore (M4) | accepted | 0 | 0 | no test tag |
| ADR-0019 | Key handling, algorithm, and the signing tool (M4) | accepted | 0 | 0 | no test tag |
| ADR-0020 | TCB isolation — enforcing the CM0+ crypto boundary with protection units (M4 Seam 5) | accepted | 0 | 0 | no test tag |
| ADR-0021 | SecOC protocol — framing, freshness, resync, and symmetric-key handling (M5) | accepted | 17 | 11 |  |
| ADR-0023 | Target logging channel — structured events over UART, assertable by the BVT | proposed | 3 | 1 |  |
| ADR-0024 | Persistent freshness store — a two-slot record in work flash (M5B) | proposed | 6 | 10 |  |
| ADR-0025 | Static stack analysis with stack_bound (W46) | proposed | 0 | 0 |  |
| ADR-0026 | Agent runtime — GitHub Actions, two GitHub Apps, rules the platform enforces | accepted | 10 | 21 |  |
| ADR-0027 | TARA of the agent pipeline and its path to the ECUs | accepted | 0 | 0 | no test tag |
| ADR-0028 | NVM — NvM on a two-bank Fee in work flash (Phase 2) | accepted | 0 | 4 |  |
