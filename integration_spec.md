# ESP32-S3 integration specification — implementer handoff

> **2026-12-09 architecture update:** [gated_inference_architecture.md](gated_inference_architecture.md) defines the new detector sequence: waveform window -> ratios -> Mahalanobis -> anomaly-only 21-feature extraction and logistic regression -> LCD result. Its explicit detector/result-validity amendments take precedence; the transport, resource ownership, lifecycle, and hardware requirements below remain in force. Model timing/window contracts remain approval gates.

> **Prototype scope update:** The user authorizes enabling the fixed-constant experimental path without model-input approval/configuration machinery. See the gated architecture override. Preserve transport, lifecycle and invalid-result suppression; defer claims of accuracy until matched-model/reference validation.

## 1. Authority, scope, and implementation status

Read this with `execution_plan.md` and `uart_data_transfer_design_report.md`. This specification resolves integration ambiguities; the explicit overrides in section 2 take precedence over conflicting execution-plan instructions. It specifies work to be implemented and tested, not working firmware or measured hardware performance.

Target: **ESP32-S3**, ESP-IDF C/FreeRTOS. Inspected `sdkconfig` selects `esp32s3`, dual-core operation, 100 Hz FreeRTOS ticks, and no PSRAM. Exact board/module, flash size, CPU clock, IDF version, native USB connectivity and adapter performance must be recorded before physical acceptance. Do not infer them from the chip name. Never require PSRAM, DMA UART, Wi-Fi, or additional network services for this pipeline.

Preserve current folders, local C style, four-space indentation, explicit errors and public names. Final UART code stays in `components/Communication/src/uart_buffer.c`; history/processing stays in `src/data.c`. Do not populate empty components or rename existing entry points for consistency alone. Paths below are relative to `hardware/firmware/esp-idf/` unless stated otherwise.

Stage order is **S0, S1, ..., S7** from the execution plan. “First phase” means S0 unless another stage is explicitly requested. Deliver one passed stage at a time, with identifiable source/configuration and a Test Engineer handoff. S0–S4 may proceed with transport/count-only diagnostic settings; S5 feature work and detector acceptance remain blocked until the ML input contract is approved.

## 2. Mandatory integration decisions / overrides

| ID | Decision | Reason and implementation boundary |
|---|---|---|
| I01 | Centralized Resource Manager is mandatory, implemented as a private C context in `uart_buffer.c`, not a new framework. | One owner for UART, queues, task handles and lifecycle prevents duplicate installation, leaks and deletion under active users. See section 5. |
| I02 | The binary pipeline is the only supported UART application. | One source owner avoids duplicate task symbols, startup branches and stale protocol paths. |
| I03 | Resolve the UART0 console conflict in S0, not at the later throughput stage. | UART0 cannot simultaneously be the 921,600-baud sample peripheral and a 115,200-baud console. See section 4. |
| I04 | Expired freshness triggers a mandatory local receive discard/reset before any further acceptance. | Overrides “discard ... if needed” in the execution-plan stale rule. Drop unread local chunk suffix as well as buffered UART input; do not re-stamp old bytes as fresh. |
| I05 | `SampleWindow_t` is the only window type; keep existing `window_init` and `window_update`. | Conceptual `sample_window_*` names in the plan are behavior descriptions, not alternate required APIs. Use fixed bounded storage, not per-window allocation. |
| I06 | Retain existing indicator/I²C files but fix repeated I²C device creation and fatal runtime LCD errors before integrated S6/S7 tests. | Overrides unconditional reuse of existing low-level behavior. `i2c_driver.c:74–84` adds/removes a device per transfer; `lcd.c:30` aborts on write failure. This is a targeted resource/error-handling fix, not a driver rewrite. |
| I07 | No clock/baud/CPU/PSRAM assumptions beyond measured configuration; no unprofiled double-precision expansion of the hot path. | ESP32-S3 has single-precision floating-point hardware, not hardware double-precision arithmetic. Preserve double model math for parity but measure its cost. |
| I08 | Cold startup and all partial stages remain DATA UNAVAILABLE. | No queue/model stubs returning fabricated success; no old LED demonstration loop overriding status. |

Conservative generation invalidation on CRC rejection and UART line errors is selected for bring-up. It may reduce availability under noise; retain tests showing recovery and obtain availability sign-off before release. No wire format change is authorized by these decisions.

## 3. Files, build selection, and shared declarations

The final build always selects the binary pipeline. Do not add a runtime or build-time wire-format selector. Fault injection has a separate test-only target/configuration and is excluded from the release image.

| Selection | Communication source list | Header used by main | Startup |
|---|---|---|---|
| Default, S0–S3 | `src/uart_buffer.c` | `uart_buffer.h` | Resource setup, `RX_RING_BUFFER_Init`, safe RX task and status-only UI. S3 adds bounded test consumer in the test image only. |
| Default, S4 onward | `src/uart_buffer.c`, `src/data.c` | `uart_buffer.h`; `data.h` only when main needs its API | Same final driver; processing replaces the temporary consumer; model enabled only after S5 parity. |
Keep Communication's existing `drivers`, `model`, `fault_indicators`, UART and IDF dependencies, adding only actually required components (for example `esp_timer` when used). No dependency from those low-level components back to Communication.

Shared declaration ownership:

- `uart_buffer.h`: self-contained includes for public types; owns raw sample/message, stream config, health snapshot, result and stats types. Declares final lifecycle, RX/UI tasks and health/result accessors. Never includes `data.h` or `model.h`.
- `data.h` (new): includes `uart_buffer.h`, owns `SampleWindow_t` and processing/window APIs. `data.c` includes both its own header and `model.h` when inference is enabled. `model.h` has exactly one final translation-unit consumer.
- `uart_buffer.c`: includes `data.h` only where required by completed processing integration; no model computation in this file. UI reads the result contract from `uart_buffer.h`.
- `board.h` / `peripherals.h`: retain pins, UART port/baud and approved bounded constants in clearly grouped sections. Build a read-only validated configuration from these constants once; no concurrent runtime mutation.
- Use one authoritative declaration per function/type. Keep private parser/sequence/resource state `static`; no duplicated private prediction queues in separate UART files within the same build.

## 4. ESP32-S3 hardware and UART constraints

Inspected mapping: UART0, TX GPIO43, RX GPIO44 through CH343; baud 921,600, 8N1, no hardware flow control. Confirm against the actual board schematic and cable. Use 3.3 V-compatible UART levels and common ground; never attach RS-232 voltages. Do not remap pins without recording board approval. Native USB on ESP32-S3 uses GPIO19/20; verify board routing before selecting it for debug.

**Default integration debug choice:** make native USB Serial/JTAG the primary console and disable UART console output and secondary console duplication. Select the actual IDF menu choice (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG` where supported), regenerate sdkconfig, and verify resulting settings. Do not merely add a second USB console while leaving primary UART0 enabled. Existing configuration currently has exactly this unsafe primary-UART/secondary-USB combination.

If native USB is inaccessible, use no application console on UART0 and document alternate debug capture; UART1/2 debug requires separately verified pins/adapter. Without a working independent debug path, byte tests may run but telemetry-dependent gates are BLOCKED. Avoid eFuse changes. ROM/bootloader/panic output can have separate routing; document behavior and resynchronize after reset. No `printf`, logs, PRED responses or monitor on the sample UART during streaming. Verify open/close DTR/RTS behavior of the host bridge because it can reset the MCU.

Driver contract:

1. Use the supported ESP-IDF UART driver, one owner, one reader, ISR supplied by the driver. Validate version-specific APIs and hardware threshold limits against that installed IDF; use SoC constants where needed.
2. Start with RX ring 1,024 bytes, TX ring disabled, event queue length 32. UART driver owns its event queue: obtain its handle from installation; do not separately delete it after driver deletion.
3. Start FIFO threshold at 17 bytes and RX idle timeout at 2 UART symbol periods, subject to installed API semantics. These are tunable bring-up values, not application deadlines or framing guarantees. Do not replace default error interrupts with a data-only mask. A threshold of 17 can mean roughly one data interrupt per frame; measure before increasing it.
4. Wire rate: 17 bytes * 10 bits * 4,000 = 680,000 bit/s, 73.8% link utilization. The theoretical 921,600-baud ceiling is about 5,421 samples/s, not a sustainable acceptance promise. 20 kHz requires 3.4 Mbit/s and is excluded from this profile.
5. A 1,024-byte ring represents roughly 15 ms at average 4 kHz traffic, or 11 ms at line rate, before implementation overhead. An entire tick of delay at 100 Hz consumes much of this margin; task wakeup on UART data events must be prompt, not a fixed one-tick polling loop.
6. Driver and baud configuration failures unwind ownership. `uart_is_driver_installed` does not imply this component owns it; never delete someone else's driver to recover.

## 5. Central Resource Manager and lifecycle

Implement a single private `uart_resources_t` in `uart_buffer.c` holding: lifecycle state, UART-owned flag, UART event handle, sample queue, length-one result mailbox, task handles, cooperative-stop flag/acknowledgments, health lock/state and persistent stats. Static `g_window` remains processing-owned in `data.c`; the manager controls when processing starts/stops, not per-sample access. Existing I²C driver remains owner of its bus/device handles; the manager records whether initialization was requested and never duplicates them. No redundant asset/model loads and no network calls are required.

Resource rules:

- Initialize once; reject concurrent/repeated start. Lifecycle operations are serialized by startup/main, not called from hot-path callbacks. Allocate before tasks run. Partial-stage builds allocate only resources actually used.
- Static queues/storage where supported are preferred; checked one-time dynamic allocation is permitted. No allocation per byte/sample/window/result. IDF driver allocation is a bounded startup exception.
- Main calls central lifecycle functions. Preserve `RX_RING_BUFFER_Init(void)` as the sole UART installer. It populates the private manager; public queue/task handles do not become uncontrolled globals.
- Create downstream state/queues before producers. Tasks wait for an explicit start notification until all required tasks exist and UART initialization succeeds. Release consumers, then RX. Before release, clear uncertain initial input and reset parser/baseline. S0 RX is intentionally idle/blocking, not an unfinished decoder.
- Check every queue/task/API result. On failure stop any created tasks, await acknowledgments, delete only owned objects, and leave unavailable. Do not uninstall UART while RX is reading it; do not delete queues while users wait on them.
- Stop sequence: signal stop, wake finite/notification waits, get task exit acknowledgments, then delete driver (including event queue), application queues and other owned resources. Do not depend on deleting active tasks to run C cleanup. Never silently hang forever waiting for a failed task; report teardown failure and require controlled recovery.
- `lcd_init` occurs before concurrent LCD use; exactly one runtime UI writer follows. No automatic continuous reconnect/scan in a task. Display faults use bounded retry/backoff in UI only.

Required lifecycle/API map (keep names, consolidate trivial internal helpers as appropriate):

| Function | Owner and contract |
|---|---|
| `pipeline_init()` | `uart_buffer.c`: construct manager/config/resources for the delivered stage, return `esp_err_t`. |
| `RX_RING_BUFFER_Init(void)` | `uart_buffer.c`: validate pins/config, install/configure driver once, populate event handle, roll back installation if later setup fails. |
| `pipeline_start()` | `uart_buffer.c`: create/check stage tasks with start barrier; uses sole initializer; release barrier only on success. |
| `pipeline_stop()` | `uart_buffer.c`: cooperative bounded teardown as above; return status, including failure to quiesce. |
| `uart_Ring_Buffer_task(void *)` | `uart_buffer.c`: sole RX reader and parser/sequence owner. |
| `processing_task(void *)` | `data.c`, from S4: sole `g_window` writer and feature/model evaluator. |
| `lcd_prediction_task(void *)` | `uart_buffer.c`: UI only; status-only before S6, no null prediction queue or classifier calls. |

No stage must implement unused future functions merely to fill this inventory. An absent future capability stays uncalled and documented, never a fake-success stub.

## 6. Memory, task and execution budgets

Initial engineering settings are **diagnostic hypotheses**, not accepted detector requirements:

| Setting | Bring-up value / rule |
|---|---|
| Stream rate | 4,000 samples/s for transport tests only; verify actual host pacing. |
| Sample queue | 128 messages; 32 ms nominal coverage at 4 kHz. Zero-wait enqueue. |
| UART read chunk | Retain existing 64-byte scratch; drain multiple chunks per wakeup as needed. |
| History | `WINDOW_SIZE=80` for S4 diagnostic tests; also test 32 and non-power-of-two indexing. Not a validated 50/60 Hz feature window. |
| UI wake period | 50 ms diagnostic maximum wait; render only changes except freshness/status checks. |
| Stale timeout | 50 ms diagnostic value from last newly accepted frame, used starting S3. |
| Result age | 100 ms diagnostic maximum window-end/completion age; S6 tests only until latency requirements approved. |
| Inference stride | Must be approved with feature window; if a diagnostic value is needed, H=20 is explicitly experimental, never evidence of trained-input compatibility. |
| Priorities | RX 10, processing 8, UI 4 as initial choices, validate against IDF system tasks. No busy-wait priority starvation. |
| Stacks | Initially RX 4,096 B, UI 4,096 B, processing 8,192 B; ESP-IDF task stack-size units are bytes. Confirm stack high-water API units for the actual port. |

Keep the 100 Hz tick initially; waits intended to block use at least one tick. UART event delivery wakes RX immediately; one tick is only the timeout used for periodic checks. A one-tick delay is not a guarantee of a full 10 ms wait due to tick phase. Tighter deadlines require a measured timer/tick design, not arithmetic promises.

No initial core pinning is required. IDF floating-point task behavior/automatic pinning may vary with configuration; record actual scheduling. ISR allocation follows the core calling installation. If latency demands explicit affinity, choose and record it after profiling. Do not register ISRs or call normal queue APIs directly from an ISR in application code.

Memory accounting, excluding known IDF/component overhead:

- RX ring: configured 1,024 B plus driver/FIFO/event metadata.
- Sample queue: `128 * sizeof(sample_message_t)` plus FreeRTOS queue control. Record padding; never use packed messages to save a few bytes at the cost of unaligned access.
- History: `80 * 6 * sizeof(float) = 1,920 B`, plus metadata/accumulators. Use compile-time bounded capacity, not VLA members or dynamic storage per window.
- One optional chronological scratch window: another 1,920 B; allocate statically or once, not on a small task stack. Coefficients/scratch and model arrays belong in the same inventory.
- Nominal task stacks total 16,384 B; actual control blocks/IDF stacks are additional. Result mailbox is one `prediction_result_t`, not a queue of historical predictions.

Use internal RAM for active queues/stacks/history. Keep immutable model data/coefficient tables `const`; no RAM copy of a model each inference. Float sample math is preferred after reference tolerance checks. Double model standardization/scoring stays for parity; double RMS accumulators are permitted if profiling supports them. Precompute phasor coefficients outside hot loops; no per-sample trig, serialization, heap, logging or LCD.

Complexity: sequence/health/queue operations O(1), history append O(6), parser O(B) for B bytes with bounded 17-byte suffix rescans. Chronological extraction/phasor computation may be O(6N) once per stride H. Budget total processing work per H/fs interval, not just classifier time. Use exact/periodic RMS recomputation to bound drift, not unconditional clipping of erroneous sums.

Initial test guardrails: ordinary sustained runs must have zero unexplained drop/error; observed RX/sample occupancy should remain below 75% configured capacity and free stack at least 25% allocation, otherwise tune/review before acceptance. These are proposed margin gates, not proof of worst-case peaks. Record minimum free internal heap and largest block before/after streaming; repeated start/stop tests must show no systematic resource loss. Approved production limits may replace diagnostic gates only with recorded rationale/results.

## 7. Wire parsing and RX loop

Wire protocol remains exactly the execution plan: A5 5A, sequence, signed little-endian Va,Vb,Vc,Ia,Ib,Ic, CRC-16/IBM-3740 over bytes 0–14, low byte first. Reference bytes: `A5 5A 2A 00 00 01 00 FF FF FF 7F 00 80 34 12 5D 5C`; check string CRC `123456789 -> 0x29B1`. Decode by explicit unsigned-byte operations and a signed 32-bit intermediate for values above 32,767; no packed pointer casts.

Required pure/static helpers in `uart_buffer.c`: `crc16_ibm3740`, `decode_i16_le`, `uart_frame_decode`, parser init/reset/feed, sequence classify/accept/reset. Preserve `ContinousFrame_t` if useful for decoded representation, correcting channel signedness; do not rely on its ABI as the wire layout. Remove unfinished `extern` declarations when implementing each corresponding stage, not by hiding link failures.

RX loop contract, starting S1 and extended through S3:

1. Wait for UART event or finite periodic timeout. Handle known FIFO/ring/line error events conservatively; a read timeout is normal. Event queue is notification, not the sole truth about buffered data.
2. Check stop/deadline flags, query current buffered bytes, and drain in 64-byte chunks. Never require a new event to read bytes already buffered; driver notifications can be coalesced/lost.
3. Interleave pending error-event checks and stop/deadline checks between bounded chunk batches. Do not hold a lock during reads/decoding. Ensure RX eventually blocks; persistent data/error flood is an observable overload, not an excuse to starve processing indefinitely.
4. Parser keeps partial headers/frames across reads. Failed CRC: reject, generation-break conservatively, slide one byte and rescan retained suffix. Valid frame consumes all 17 bytes even with sync in payload. Used length never exceeds 17.
5. Classify only CRC-valid frames: first establishes baseline; expected modulo-256 sequence is continuous; last accepted sequence is immediate duplicate (no output/time/ordinal change); other mismatch breaks history but arriving frame begins new generation. Sequence baseline advances for new valid frames even if downstream enqueue fails.
6. Assign monotonic uint64 accepted ordinal, current generation and receiver monotonic acceptance time; enqueue copied message with zero wait. Queue full: count drop, invalidate immediately in shared health, continue reception. Do not enqueue a break marker into a full queue or reset the live consumer queue.

After overflow/discard/line error, reset candidate/baseline and discard all currently uncertain input, including pending bytes in local scratch. Reconcile stale UART event notifications after flushing: old data-size fields do not prove bytes still exist. Never loop waiting forever to read an old event's byte count. Do not reset an event queue during concurrent production and claim all future errors are accounted for; validate exact driver behavior and error visibility.

The current 8-bit sequence and finite event queue cannot guarantee detection of every physical loss, especially multiples of 256. Saturation tests need independent host counters/patterns; source-freshness/zero-loss guarantees beyond that require a separately approved protocol/driver enhancement.

## 8. Validity, freshness and cross-core concurrency

State shared through a private `portMUX_TYPE` or supported equivalent includes generation, last-new-frame time, state/reason, ready authorization (generation and last ordinal), and coherent counters/snapshots. Never assume uint64 atomicity on this 32-bit device. No allocation, queue operation, formatting, timer query or LCD call inside the lock: take time first, lock/copy/change, unlock, then notify. No critical section spans more than bounded scalar work.

Only RX changes parser/sequence state and transport generations at runtime. Processing may revoke result authorization on feature/model errors but never edits RX parser state. UI can independently suppress expired results from snapshots without manipulating RX state. Lifecycle can reset all only while tasks are quiescent.

Stale handling is mandatory before accepting a frame after an expired deadline:

1. Under health lock, enter stale once, increment generation and revoke ready; unlock and notify.
2. RX drops unread scratch bytes, flushes buffered UART input, resets parser and sequence baseline, and reconciles queued data notifications. Count deliberate discard separately; do not invent an exact lost-byte count when hardware cannot provide it.
3. Next newly received valid frame becomes baseline; processing discards all old-generation messages and rebuilds N samples. No ready state until a new authorized result.

Bytes arriving concurrently with a flush may also be discarded; that is a recorded conservative stream break. A flush cannot prove host/USB backlog is new. Receiver acceptance time is not source timestamp; real-time source pacing and bounded measured backlog remain required.

Required accessor behavior: `stream_health_note_sample`, `stream_health_break`, `stream_health_check_deadline`, `stream_health_authorize_result`, `stream_health_revoke_result`, `stream_health_snapshot`, `stream_stats_snapshot`. Generation comparisons must guard processing resets/revocations too: an obsolete processing operation must not clear a newer authorization. No raw pointer to mutable shared state escapes.

Result publication: processing builds a complete local result, verifies current generation and age, authorizes its `(generation,last_ordinal)` under lock, then uses zero-wait overwrite of the length-one mailbox. Notify UI after publication. UI retains a local last result and displays it only if it exactly matches live authorization and age limits. If it sees authorization/mailbox mismatch during publication, reread/await a bounded retry; never display an unauthorized older result. This bounded transient can suppress a frame, not reinstate an old class. Feature/model failure clears authorization before error publication. A transport break during inference prevents publication from becoming valid.

The LCD cannot change instantaneously during a write. Define availability/display guarantees with a bounded render interval, bus timeout, and scheduler delay; do not claim strict zero-time physical suppression after a concurrent break.

## 9. History, features and model boundaries

Keep `SampleWindow_t` and `static g_window` in `data.c`. Add `data.h` for the same type and API; do not introduce a second lowercase window type. Bounded array storage is a compile-time capacity; if runtime N is supported, validate N <= capacity. General head wrap uses increment/reset, not `WINDOW_MASK` unless power-of-two is compile-time enforced. Diagnostic N=80 therefore removes mask indexing.

- `window_init(SampleWindow_t *win)`: clear state/accumulators once.
- `window_reset(win, generation)`: clear validity/count/head, ordinal tracking, sums and extractor/filter state. Old sample slots must not be read as valid or subtracted during refill.
- Preserve `window_update(win, pt, rms_out)` name and current argument shape where practical. While count < N, mark not-ready and return RMS output as NaN (or explicit invalid status if signature is deliberately extended); never publish a partially filled full-N RMS. Once full, return sqrt(sum_sq/N) with agreed numeric policy.
- `window_ready(win)`: true only for N current-generation contiguous samples.
- `window_copy_chronological(win, destination, capacity)`: validate capacity, oldest-to-newest across wrap; O(6N). Do not expose mutable history to UI.
- Processing checks message generation against live health and local consecutive ordinal before update. New generation resets before appending; old messages are discarded, not used to reset state backward. Subsequent prediction stride counts accepted appended samples, not UART events or wall-time ticks. First extraction occurs when N is reached, then every H new samples.

Raw counts -> per-channel engineering units -> 21 features -> model standardization once -> 11 scores -> deterministic argmax. No raw-channel array or six-RMS array is a valid 21-feature vector. Phasor convention, denominator guards, preprocessing, quantization error and clipping policy require reference agreement before S5. Source time within a contiguous window is index/fs; arrival-time intervals are not feature timing.

Retain exact feature/class order from the execution plan/exporter, including impedance **C,A,B**. Export means/scales/labels/order/model and extractor IDs together. Current generated scorer may stay in `model.h` with `data.c` as sole final consumer. No invented confidence threshold, probability interpretation or Mahalanobis detector. Missing reference means BLOCKED; never fall back to Healthy.

## 10. LCD/I²C resource correction and error containment

Inspected `lcd_write_byte` writes two nibbles; each nibble calls `i2c_driver_write`. Inspected `transfer` adds/removes an IDF device for every call. A 32-character update plus row commands therefore incurs roughly 68 device add/remove pairs before retries. This allocation churn is outside RX but is unnecessary and can fragment heap or increase latency.

Mandatory narrow changes within existing files before S6 integrated acceptance:

1. I²C driver owns a bounded registry of attached device handles per bus/address/configuration, or an explicit persistent attach/detach API used by LCD. Prefer one persistent handle for the discovered LCD address. All handle creation occurs during connect/startup, removal after UI quiesces; return errors on capacity/config mismatch. Do not add/remove a device for every nibble. No unbounded generic cache.
2. Keep existing read/write APIs compatible where feasible; new attach/status helpers are permitted. If other callers need transient operation, make their policy explicit rather than changing every I²C caller blindly.
3. `lcd_write_nibble`/byte propagation returns errors internally; remove runtime `ESP_ERROR_CHECK` abort for expected bus disconnect/NACK/timeout. Public void LCD APIs may stay, but add a bounded status accessor and latch failure so UI/manager sees it. Never report unavailable text as physically displayed if the LCD is disconnected.
4. Current I²C transfer timeout is 1,000 ms; `LCD_TIMEOUT_MS=100` in `lcd.c` is unused. Add an actual bounded LCD transfer timeout (initially 20 ms) propagated to I²C calls. On first failed transfer abort the whole render, latch UI fault, and retry only with finite backoff (initially >=1 s). Do not repeat the timeout for every remaining character or rescan the bus continuously.
5. Retain 4-bit LCD protocol/timing and existing pin/address discovery. Pad complete rows, render changed content only, and measure total render time at current 100 kHz I²C. A display fault must not stop UART/processing; use approved LED/debug indication for lost display availability.

Do not add unrelated register-buffer optimizations unless those APIs are on the measured path. All behavior changes need NACK/disconnect/reconnect and resource-leak tests in addition to normal LCD output. S0 may expose the existing driver limitation in its handoff; S6/S7 cannot claim contained UI faults without this correction.

## 11. Test architecture and stage acceptance

Preserve production structure while providing executable test seams:

- Parser/window tests use an ESP-IDF Unity component test application built separately from final `main.c`. In test configuration only, narrow wrapper functions inside `uart_buffer.c` call static CRC/decode/parser/sequence helpers; production image omits wrappers. Wrappers use the actual helpers, not copied parser logic. A private test header may live under `test/`. No fake driver required for pure helper tests; don't start UART resources just to execute CRC tests.
- Use independent host CRC/reference vectors. Optional host-only builds need explicit IDF stubs/guards; do not label target-only tests portable without proving they compile/run on host.
- Fake clock/driver input, bounded sample capture and delayed consumer are test-target injections with normal no-injection production defaults. Keep test memory finite and do not route telemetry through the sample link.
- Result/health publication races, stale local-chunk discard, delayed error events and repeated start/failure/stop are required tests, not just happy-path UART fixtures.

| Stage | Implementer scope / exit evidence |
|---|---|
| S0 | Fix source selection, self-contained headers and final startup; one UART owner; resolve console route; idle RX, status-only LCD, LED test loop disabled, checked task creation/rollback. Build and boot/unavailable/error procedures. No parser/model promises. |
| S1 | Driver event queue, bounded draining/reads, byte/error/high-water telemetry, idle blocking. Host known byte counts, adapter/baud test, no watchdog/starvation. |
| S2 | Actual parser/CRC/signed decode; independent golden frame, all splits/overlap/corruption tests (V01–V04). |
| S3 | Sequence, generation, deadline, discard recovery and bounded queue. Temporary test consumer only in test build. V05–V07 transport tests including duplicate-only traffic and pre-stale buffered frames. |
| S4 | `data.c` repaired/included, real processor replaces test consumer; N-record warmup, count/calibration diagnostic limits, wrap/ordinal/generation/RMS tests. No classifier claim. |
| S5 | ML-approved reference extractor, physical scaling and all 21 features compared with golden windows, including quantization/fault extremes. BLOCKED until reference supplied or approved retraining completed. |
| S6 | Real model/scaler/parity, generation-authorized UI, targeted I²C persistent resource/error fixes; fault-race and disconnect tests. |
| S7 | Full V01–V09 with processing/UI active, measured margins, approved recall/latency/duration and released configuration. No stage advanced merely because compilation succeeds. |

Stage note must contain source revision/patch, exact changed files and full configuration/diff (`sdkconfig`, board/constants, task/queue settings), IDF/compiler versions, target/board/wiring, native debug and CH343 port names, host scripts/fixtures and exact commands. Save observed vs expected results, build map, heap/stack/occupancy/timing evidence, limitations and PASS/FAIL/BLOCKED verdict. Do not mark physical tests passed if only host tests ran. Keep last passing stage reproducible; no commit/flash is required without explicit authorization.

## 12. Remaining sign-off gates and integration verdict

**Authorized design progression:** S0 through S4 using labeled diagnostic settings and tests. **Not authorized for detector acceptance:** S5–S7 until the waveform/feature/model contract and quantitative system limits are approved.

Required remaining decisions: exact board/native USB and adapter access; IDF version; measured baud and worst burst; physical units/count, measurement basis and expected fault extrema; stream rate/bandwidth and any anti-alias decimation; feature formulas/window/frequency/stride and low-denominator policy; model split/provenance; freshness/display/decision/recovery deadlines; sustained duration and recall tolerances. Chip identification alone does not close these gates.

Top performance risk is **RX starvation/overflow within the roughly 11–15 ms byte-ring margin**, aggravated by idle polling, improper scheduling, or delayed processing. Separate confirmed resource risk is repeated I²C device allocation and fatal LCD errors. This design addresses both with event-driven reception, bounded nonblocking handoff, centralized lifetime management and the narrow UI driver correction; only profiling and fault-injection evidence can establish acceptance.

## 13. Current-system assessment — firmware `73cfa9b`

**Verdict: working end-to-end bench prototype; full detector acceptance remains open.** The firmware detects and classifies patterns in incoming samples; it does not forecast faults before they occur. The board operator reports fast, stable LCD updates. That confirms visual behavior on the exercised setup, not classification accuracy or a measured latency bound.

| Planned stages | Current evidence | Remaining acceptance work |
|---|---|---|
| S0–S3: startup, UART, framing, continuity | Binary RX parses six signed channels with CRC/sequence checks and feeds a bounded, nonblocking FIFO. A prior bench log showed about 960 accepted frames/s with no CRC errors, sequence gaps or queue drops in the excerpt. | Archive revision-linked V01–V07 evidence, including induced corruption, queue pressure, silence and restart. |
| S4: history and RMS | The processing task maintains an 80-sample history; the earlier bench log showed about 115 kV phase RMS and 800 A RMS on the synthetic input. The configured count-to-unit mapping is synthetic. | Validate production source timing, calibration and reference windows, including reset on discontinuity. |
| S5: feature extraction | The 21-feature implementation runs, but the deployed feature definitions and scales have not been shown to match training. | Recover an independent reference or retrain/re-export from a frozen waveform-to-feature pipeline. Verify all features, scores and labels. |
| S6: inference and LCD | A 16-sample Mahalanobis gate calls the 80-sample feature/scaler/LR path only on anomaly; LCD renders the resulting state. Visual demo works, but prior synthetic fixtures mislabeled Healthy as ABC, AG as ABG and BC as BCG. | Establish gate recall and false alarms before judging LR; ratio-only gating can lose evidence of a balanced sag/surge. Test invalidation during inference and rendering. |
| S7: integrated rate acceptance | ESP32-S3 binary builds with ESP-IDF 6.2; six LCD host error tests pass. The current processing host suite fails at `test_validity`: the test expects expiry at 100 ms, but firmware uses 300 ms. | Agree on expiry/hold behavior, align tests and docs, then run sustained target-rate and fault-injection tests. Record end-to-end latency, loss, FIFO/ring peaks, CPU and stack/heap margins, and per-class recall/false-alarm rates against approved limits. |

The current LCD hold is a **300 ms visual grace period**, not a pin-until-reset policy. It can retain the prior screen when UART is still fresh but the result is rejected, including after a generation change. Before sign-off, verify that a hold cannot carry a class across a continuity break, model failure or shutdown, and measure when it clears after sender silence. A 100 Hz constant-value step stream tests transport and display behavior, not the 960-sample/s, 60 Hz model contract.

Keep centralized resource ownership, the bounded FIFO and the sole LCD writer. At 960 samples/s the 16-sample stride gives about 16.7 ms between evaluations; the 80-sample feature window spans about 83 ms of input, not a measured fault-to-display delay. Profile the worst case with every gate decision anomalous and the LCD active. The key performance risk remains a processing backlog or RX overflow during sustained load, even if an LCD hold makes the display look steady.
