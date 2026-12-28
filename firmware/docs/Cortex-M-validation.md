# Cortex-M debug capabilities and validation matrix

[中文](Cortex-M-validation.zh-CN.md) · [Wire protocol, §7](ProbeX-Protocol.md) · [Firmware v0.6.1](https://github.com/probex-embedded/probex-firmware/releases/tag/v0.6.1)

Use the selected core, access port (AP) and transport to decide which operations are available. A probe capability permits a request. The target still controls debug authorization, memory access and comparator availability. **A successful CPUID read does not establish SRAM access or prove that a core is running.**

## Choosing an operation

Read capabilities on the active link. Rediscover the route and permissions after a reset or reconnect. Switching cores must not start a secondary core. Run a device startup sequence only on an explicit request.

| Operation | Required evidence and behavior | Compatibility or failure handling |
|---|---|---|
| Register batch · `0x09` | Require register batch support. Limit batches to 16 items. Transport flag bit 14 permits up to 32 reads only. APv1 uses an AP index. APv2 requires native bits 11 and 12, AP zero, count bit 7 and a trailing little-endian 64-bit component base. | Validate 4 KiB alignment and a base below 2^52. Never truncate a base to an index. Inspect each item and the DCRDR cleanup status. |
| Banked registers · `0x18–0x1F`, `0x22/0x23` | Check the core extensions. Selectors `0x1E–0x1F` require the Main Extension. Secure selectors `0x1A–0x1D` and `0x22` also require DHCSR.S_SDE. On M23, zero ID_PFR1 alone cannot rule out the Security Extension. | Report `UNAVAILABLE` per item. Keep valid results from the batch. Never display an unavailable register as zero. |
| FP and MVE | Check MVFR0[7:4] and MVFR1[11:8]. VPR (`0x24`) requires MVE. Integer MVE can expose vector slices (`0x40–0x5F`) without floating point. | Check FPSCR and VPR independently. Restore any test values before resuming. |
| Native control · `0x0E` | Bit 11 enables the APv2 action 11 envelope, including nested operation 12 for the register snapshot. APv2 point operations also require bit 12. With bit 15, inspect the first reset or lockup observation even on WAIT timeout. | Check each action. Use a supported explicit route before starting or return unsupported. Do not repeat a step after losing its reply. |
| Block transfers · `0x0A` discovery | Query with `0x02`. DFP v2 `block_flags` bits 0/1 allow SWD read/write, 2/3 JTAG read/write and 4 the high address word. Native bit 13 is reserved. | On `LENGTH_MISMATCH` use the empty query. Legacy SWD bit 15 allows APv2 block reads only. If available, choose extended MEM-AP kind 9 before issuing an unsupported block operation. A failed write may have committed a prefix. Never replay it. |
| FPB execution breakpoints | On a halted core, bit 16 enables action 16. APv2 also requires bits 11 and 12. Reserve consecutive tokens. Check the installed or retained prefix and cleanup status. For a single install, bit 14 plus `RESOURCE_CONFLICT`, successful cleanup and `detail=0xff00` identify a full FPB. | Older probes use individual installs. For a lost group reply, query RESULT (9) with the first token on the same route. Do not reinstall or presume a bus fault means exhaustion. |
| DWT data watchpoints | Inventory first. On Armv8-M use a compatible free slot for aligned 1/2/4-byte reads, writes or both. Larger aligned power-of-two ranges require adjacent compatible comparators, with an inclusive upper bound of `start + length - 1`. | Preserve occupied slots and shared DEMCR.TRCENA. Verify writable bits. Restore only owned settings. Two nonadjacent slots cannot implement a linked range. |

For SWD batches (`0x0B`), check the SWD flags for diagnostics (bit 5) and recovery v2 (bit 10). Record the failing operation, stage, posted request, ACK and cleanup result when available. A terminal WAIT and a target FAULT require different recovery decisions. Missing diagnostic fields are unknown, not evidence of successful cleanup.

See the implementations of [register and memory requests](../src/protocol/tunnel_arm.c), [native debug](../src/protocol/tunnel_arm_native.c) and [DAP transfers](../src/target/arm_dap.c).

## Hardware evidence by route

These are historical SWD observations. Each row covers only the stated operations. The probe models and AP numbers describe the fixtures, not routing rules.

| Target and route | Observed on hardware | Limit of the result |
|---|---|---|
| STM32F1 · HSLink Pro · APv1 AP0 · Cortex-M3 | ID `0x414`, 512 KiB. Changed and restored 64 bytes across a 1 KiB TAR boundary. Requested 7 FPB points, installed and removed 6. | Used the STM32F103ZE profile. Package unconfirmed. A reset flag appeared once after probe rollback. A second read matched the running baseline. |
| Pico 2 · akaLink Lite · APv2 `0x2000` and `0x4000` · Cortex-M33 | Halted both cores for shared RAM. Each route passed the changed-data check and restored RAM and CSW. Each installed 8 of 9 points. Both cores resumed. | SWD only. The CLI exercised a two-point group. Insight used its synchronous bridge, without the GUI. |
| MCXN947 · MCU-Link PA6 · APv1 AP0 · Cortex-M33 | Secure view passed a 64-byte same-data write and 8 of 9 points. Non-secure CPUID succeeded but SRAM at `0x200003F0` faulted. See the recovery trace below. | This does not identify the security controller or prove access to other SRAM regions. |
| MCXN947 · APv1 AP1 · Cortex-M33 | An earlier run rejected explicit Secure and Non-secure views before the callback. CSW returned to `0x43000042`. | Reset persisted. AP visibility does not establish successful CPU1 startup. A later startup run could not claim the probe. |
| Titan Mini RA8P1 · HPM5301EVK Lite · APv1 AP0/AP2 · Cortex-M85/M33 | Firmware 0.5.6. AP0 passed view and CSW checks. AP2 initially returned WAIT. Explicit activation allowed a RAM loop, run and halt. RAM and CSW were restored and startup control returned to zero after reset. | The v0.6.1 comparison used this probe only as a legacy AP0 read control. No MVE register claim. |
| PSoC 6 · MCU-Link PA6 · APv1 AP1/AP2 · Cortex-M0+/M4 | Firmware 0.5.0, CY8C624ABZI-S2D44 profile. Switched APs, explicitly started M4, stepped and verified a 512-byte Flash row. Two 2 MiB backups and final readback matched by SHA-256. | An early interrupted run required manual cleanup. A later cancellation returned the primary core to sleep. Flash equality alone does not prove runtime context restoration. |

### How the observations were collected

- **Block and FPB series.** Probe commit `777cc54` (v0.6.1), backend `8ccd8d4`, Host Tools `8320c7b`, Insight `9fbbf0d`. SWD at 10 MHz, final checks at 1 MHz. The 64-byte window began at `0x200003F0` on these fixtures. On four routes the harness suppressed one successful two-point reply per route. Each issued one RESULT query. Together with the capacity cases, 38 comparators were removed and checked against their initial values. This simulated reply loss, not physical disconnection.
- **Per-core views.** Backend `2661554` verified CSW readback on RA8P1 AP0, MCXN947 AP0/AP1 and both Pico 2 routes. On the four security-capable routes a suppressed CSW write reply prevented the callback. Restoration and subsequent CPUID reads succeeded.
- **MCXN947 fault recovery.** Both 0.5.0 and v0.6.1 rejected the non-secure read. Only v0.6.1 identified RDBUFF after a posted DRW read in the diagnostic reply. CTRL/STAT was `0xF0000020`. SELECT then returned ACK 4. The first harness left the core halted and required manual recovery. With [backend #49](https://github.com/probex-embedded/probex-backend/pull/49) the APv1 SWD memory path reads DP bank 0 CTRL/STAT without first writing SELECT, checks power, clears only confirmed error flags and verifies the result. The original IoFault reaches the caller. The pre-erase backup failure restored CSW `0x43800042` and DHCSR `0x01100000` from the owned halt `0x00130003`. Do not elevate the view, resume a foreign halt or infer that a write did not occur.

## Regression and remaining hardware checks

From the repository root, set `HPM_SDK_BASE` and run `bash firmware/scripts/check_portability.sh`. Inspect the log for skipped toolchains. The [batch tests](../tests/arm_dfp_batch_test.c), [DWT tests](../tests/arm_native_dwt_test.c), [budget tests](../tests/arm_native_budget_test.c) and [capability tests](../tests/native_debug_caps_test.c) use models. They do not establish which optional features a physical target implements.

| Remaining test | Acceptance criteria |
|---|---|
| M23/M33 authorization and M55/M85 FP/MVE | Compare authorized and restricted batches, including a normal register. Check per-item rejection, known-value readback and restoration. Include a core without FP and an integer-only MVE configuration. |
| DWT triggers | Exercise read, write and combined access for each width. For 8- and 32-byte ranges test both ends and addresses just outside. Check occupied slots, rollback, both comparators and shared trace enable. |
| Other APv2 routes and recovery | Validate JTAG, wide addresses, stale tokens across reset, physical disconnect and released host binaries separately. Record any core left halted and the reason. |

For each run record the target revision, probe and host commits, transport and clock, core and AP, authorization, original state, operation, primary and cleanup results, and independent readback. Back up scratch memory before use. Require explicit consent for secondary startup, reset and Flash changes. Never use the example addresses as a generic scratch region.
