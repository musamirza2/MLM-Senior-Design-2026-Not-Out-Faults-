# UART streaming and fault-detection implementation plan

> **2026-12-09 architecture update:** Read [gated_inference_architecture.md](gated_inference_architecture.md) first for the new Mahalanobis-gated logistic-regression pipeline and implementer checklist. It supersedes detector sequencing here; existing transport, lifecycle, and integration constraints remain applicable. Source-state observations below are historical, not a current build report.

> **Prototype scope update:** The user authorizes experimental predictions before matched-model validation. Follow the fixed-constant prototype override in the gated architecture; do not add approval flags or a runtime settings framework. Accuracy/retraining gates still apply to acceptance, not to running the prototype.

## 1. Scope, authority, and current state

This is an architectural handoff, not an implementation or a claim of bench validation. Complete the one-way host-to-ESP32-S3 raw-sample pipeline in `uart_data_transfer_design_report.md`, including contiguous history, the deployed classifier's feature extraction, inference, and trustworthy display status. The prototype remains advisory: no relay trips or protection-grade guarantees.

**ESP32-S3 implementer companion:** read [integration_spec.md](integration_spec.md) before implementation. Its explicit integration overrides resolve build selection, UART0 console isolation, centralized resource ownership, stale-input discard, and targeted LCD/I²C resource/error handling while retaining this plan's file structure and stages.

All firmware paths below are relative to `hardware/firmware/esp-idf/`. Proposed interfaces are contracts for the implementer; names may be adjusted consistently, but behavior and ownership must be preserved. C modules and explicit state structures are sufficient; no class hierarchy is necessary.

**Structure/style constraint:** extend the existing files in place. `uart_buffer.c` is the final UART implementation; `uart_init.c` is a prior test implementation, not the mandatory hardware abstraction layer. Preserve existing public entry points and local C style, including four-space indentation, explicit error checks, FreeRTOS task functions, existing comments where accurate, and existing naming such as `RX_RING_BUFFER_Init`, `uart_Ring_Buffer_task`, `SampleWindow_t`, `window_init`, and `window_update`. Mixed existing names are not a reason for a project-wide rename. Avoid unrelated formatting, file moves, wrapper frameworks, or populating empty components merely for architectural neatness.

### Inspected evidence

- `components/Communication/src/uart_buffer.c`: binary parser draft, incorrect header/state nesting/CRC call, unfinished continuity and sample delivery, duplicated prediction task. It is included in CMake but not selected by startup.
- `components/Communication/src/uart_init.c` and `main/main.c`: current startup selects 21-feature CSV reception and an LCD/inference task.
- `components/Communication/src/data.c`: unbuilt 32-record history/RMS draft, not the complete feature extractor.
- `components/drivers/include/board.h`: **currently 921,600 baud**, 1,024-byte RX buffer, UART0 pins TX43/RX44. Its console-related baud comment is outdated.
- `sdkconfig`: UART0 console at 115,200 baud and FreeRTOS tick rate 100 Hz. Application baud and console configuration must not compete.
- `models/softmaxLR.py` at repository root: explicit 21-feature selection, StandardScaler fit on original CSV training split, logistic-regression export.
- `components/model/include/model.h`: 21-input/11-output scorer plus scaling arrays; function definition is currently in a header.
- `hardware/schematics/Data_Processing_constaints.md` at repository root: unresolved signal-processing and freshness decisions.
- `tools/test_uart_prediction.m`: legacy CSV sender at 115,200, expects a serial `PRED` response not emitted by the inspected firmware.

The repository is under active modification. Reinspect these files before implementation; do not overwrite unrelated work or assume old build artifacts represent current sources.

## 2. Design criteria to preserve

1. 921,600 baud, 8N1, no baseline flow control, acknowledgments, or retransmission.
2. Exactly 17 bytes/sample, no terminator: `A5 5A`, sequence, six signed little-endian int16 counts in **Va,Vb,Vc,Ia,Ib,Ic** order, CRC low byte first.
3. CRC-16/IBM-3740: polynomial `0x1021`, initial `0xFFFF`, no reflection, XOR-out zero, covering bytes 0–14. Check `123456789 -> 0x29B1`.
4. Reference sequence 42/counts `[0,1,-1,32767,-32768,4660]`: `A5 5A 2A 00 00 01 00 FF FF FF 7F 00 80 34 12 5D 5C`.
5. Partial frames persist across reads. CRC failure advances one candidate byte, then searches again. Embedded sync in a valid payload is not a delimiter.
6. First sequence establishes baseline; modulo-256 increment is continuous; immediate duplicate is discarded without refreshing freshness; other mismatches invalidate history and accept the arriving sample as a new beginning.
7. Sequence gaps, stale input, receive discard/overflow, and application sample drops must never produce a detector window spanning the break.
8. The driver byte ring and processing-owned six-channel history ring are distinct. LCD access never occurs in reception.
9. Use source sample rate for signal time, receiver monotonic time for freshness. Arrival bursts are not uniform physical sample timing.
10. Predictions are unavailable during startup, stale input, error, and window recovery. No silent reuse of old results.

## 3. Necessary refinements and approval decisions

### Refinements that do not change the wire protocol

| Refinement | Reason / consequence |
|---|---|
| One UART initializer and one binary RX task | Avoid duplicate driver installation and competing readers; remove duplicate LCD/inference code. |
| Explicit byte decoding, not packed-struct casting | Makes sign, byte order, CRC range, and alignment unambiguous. Decode unsigned 16-bit value, then explicitly subtract 65,536 for values above 32,767 before converting to int16. |
| UART driver event queue plus periodic deadline checks | Observe FIFO overflow, buffer-full conditions, framing/parity errors, and silence. Do not replace the driver's default error interrupt mask with only data interrupts. |
| Nonblocking bounded sample queue | Reception must not wait for processing or LCD. A full queue creates a declared stream break, not hidden data loss. |
| Monotonic generation ID and local accepted-sample ordinal | Reject old queued samples/results after a break; the 8-bit wire sequence cannot provide this protection. These fields are internal only. |
| Conservative break on CRC rejection and UART framing/parity errors | A stricter validity policy than waiting for the next sequence mismatch. May cause extra recovery after line noise; does not accept damaged data. Approval should acknowledge this tradeoff. |
| Window capacity driven by approved interval, not fixed at 32 | 32 samples at 4 kHz is 8 ms, not the report's illustrative 20 ms. Use general circular indexing so 80 is supported. |
| Processing task also performs feature extraction and inference | Simple ownership and no window-copy queue. If profiling shows this cannot drain the sample queue, split inference later with immutable feature messages and generation checks. |
| Model definition in one translation unit | Initially keep existing generated header and include it only from `data.c`; avoid duplicate definitions. Export scaling and labels with the model. A separate model source file is conditional, not mandatory restructuring. |
| Fixed-rate UI with freshness recheck | Display validity cannot depend on a receiver event arriving. Old results may not overwrite unavailable status. |

### Decisions required before detector acceptance

| Owner | Required signed-off artifact |
|---|---|
| Signal processing | Actual source rate, bandwidth, nominal frequency, measurement basis, per-channel units/count, expected extremes and clipping/error tolerances. |
| Signal processing / ML | Original raw-to-feature generator, exact feature formulas, preprocessing, window duration/alignment/overlap, inference stride, denominator policy, and numerical tolerances. |
| ML | Explicit choice of deployed model: retain current original-split logistic regression for bring-up, or validate/re-export a replacement using leakage-safe grouped evaluation. Do not silently swap models. |
| Systems | Stale deadline, maximum prediction age, recovery and total detection-latency limits, UI update period, sustained-test duration and acceptable headroom. |
| Firmware / hardware | Actual ESP-IDF version, board and CH343 path, wiring/logic levels, debug route, supported baud, interrupt settings, task priorities and stack margins. |

The report's 4 kHz and 20 ms are **candidate/example values**, not established training assumptions. At 4 kHz, 20 ms is 80 samples, but it is not a full cycle at 60 Hz. Do not round a fundamental-cycle requirement into an arbitrary sample count without validating leakage/frequency behavior. A phasor sign convention error can interchange positive and negative sequence.

If the original extraction cannot be recovered, define a new reproducible extractor, rebuild training features from waveforms, retrain/re-export, and revalidate accuracy and latency. This is a model/input-contract alteration requiring ML approval, not a firmware shortcut. Transport validation can proceed while this is blocked; correct classification cannot.

If 20 kHz is required, the current frame needs 3.4 Mbit/s and cannot fit 921,600 baud. Either approve anti-alias filtering and decimation with detector revalidation, or revise the transport/encoding as a separate design change. No silent sample skipping.

## 4. Component hierarchy and file responsibilities

```text
Host reference processing / binary encoder / paced replay
    -> UART hardware FIFO -> ESP-IDF RX byte ring
    -> Communication: driver adapter + RX task + pure parser
    -> ordered, bounded decoded-sample queue
    -> Communication/data.c: processing task
         -> calibrated samples -> owned history ring
         -> complete contiguous window -> exact 21 features
         -> standardization -> model score -> result mailbox
    -> Communication/uart_buffer.c: display task -> existing LCD / LED drivers

Shared stream health: generation, readiness authorization, freshness, statistics
Debug/captures: separate console channel; not the baseline sample wire protocol
```

Keep `Communication`, `model`, `drivers`, and `fault_indicators` in their current roles. Leave the currently empty `inference/` and `aquisition/` components alone. Logical separation below is achieved with functions and explicit state ownership inside existing files, not a required proliferation of modules.

| Proposed file | Responsibility |
|---|---|
| `Communication/src/uart_buffer.c` | Final driver initialization, RX task, parser/CRC/sequence helpers, shared health and telemetry. Retain `lcd_prediction_task` here as the separate UI task; it must not run inside the receiver. Keep internal helpers `static` where possible. |
| `Communication/include/uart_buffer.h` | Existing public UART/task declarations; add the sample/health/config/result contracts needed across existing files. Include required types so the header is self-contained. Do not expose internal parser state unnecessarily. |
| `Communication/src/data.c` | Finish existing history/RMS code in place; add processing task, calibration, complete feature extraction and model invocation. Processing owns `g_window`. Retain `window_init` and `window_update` names. |
| `Communication/include/data.h` (new) | Small public interface for existing `data.c`: window types/functions needed for testing, processing initialization/task and result contracts not already in `uart_buffer.h`. One authoritative definition per shared type; avoid circular includes. |
| `Communication/src/uart_init.c`, `include/uart_drivers.h` | Preserve as legacy CSV/UART diagnostics, excluded from final streaming build. Keep only under an explicit legacy build selection; no parallel final driver owner. Do not add new final functionality here. |
| `components/drivers/include/board.h`, `peripherals.h` | Keep pin/port/baud/buffer configuration here; add approved stream settings as clearly grouped constants rather than a new configuration framework. |
| `model/include/model.h` | Retain generated model and scaler initially, included by `data.c` only. Move scorer definition to `model/src/model.c` only if multiple consumers/export tooling actually require it; that small change must be separately tested. |
| `main/main.c` | Resource construction and task startup/rollback only. |
| `tools/` and component `test/` directories | Host binary fixture sender, reference extractor, parser/window/integration tests and results. |

Retain the existing Communication dependencies on `drivers`, `model`, and `fault_indicators`; they match the current layout. Low-level driver/model/indicator components must not depend back on Communication. In the final build, Communication compiles `uart_buffer.c` and, starting at the history stage, `data.c`; it does not compile `uart_init.c`. Keep the legacy source unchanged where practical and select it instead of the binary sources only when deliberately reproducing the CSV test. `main.c` includes/selects the matching header and startup path using the same single build selection. No automatic wire-format detection and no duplicate global task symbols in either build.

Testability does not require moving the parser into another production module. Keep CRC/decode helpers free of UART side effects, use small functions, and test them through the component test build or an explicitly guarded internal test interface. Additional production files require a concrete size/testability justification and engineer approval, not blanket compliance with the earlier conceptual module names.

## 5. Data structures, ownership, and resource bounds

| Structure | Fields and owner | Choice / complexity |
|---|---|---|
| `stream_config_t` | Baud/rate, six scales, window N, stride H, nominal frequency, deadline/age limits, queue capacities, thresholds. Immutable after startup. | Validate once; O(1) lookup; avoid hot-path configuration races. |
| `uart_parser_t` | 17-byte candidate, used length, parser counters. RX-owned. | Fixed memory, no heap. Bounded scanning, O(B) over B bytes because frame size is constant. |
| `sequence_state_t` | `baseline_valid`, last accepted sequence. RX-owned. | O(1) classification. Separate from parser reset. |
| `raw_sample_t` | Six `int16_t` counts plus wire sequence. RX emits. | Preserve exact decode before calibration. |
| `sample_message_t` | Raw sample, uint64 generation, uint64 accepted ordinal, int64 receiver acceptance time in microseconds. | FreeRTOS queue copies complete records atomically; O(1) per enqueue/dequeue. Measure actual padded `sizeof`. |
| `sample_window_t` | Static/bounded `float samples[N][6]`, next-write index, valid count, generation, last ordinal, last acceptance time; optional double running sums. Processing-owned. | O(6N) storage; O(6) append; O(6N) chronological copy/extraction. No mutex needed for history. |
| `stream_health_t` | Current generation, link state, last newly accepted time, recovery reason, processing-ready generation/window end, ready flag. Shared behind short lock. | O(1) snapshot/transitions; never hold lock during queue, CRC, logs, model, or LCD calls. Use a proper ESP-IDF cross-core lock, not `volatile`. |
| `prediction_result_t` | Generation, window first/last ordinal, window-end acceptance time, completion time, class index, optional scores, validity/error reason. | Length-one overwrite mailbox; superseding UI results is allowed and is not a sample drop. |
| `stream_stats_t` | uint64 counters plus high-water marks and latency measurements. | Task-local aggregation or locked snapshots; 64-bit access is not assumed atomic on ESP32. |

At candidate 4 kHz: wire traffic is 68,000 B/s, wire occupancy 73.8%, serialization about 184 us/frame. The 1,024-byte RX ring covers about 15 ms average traffic or 11 ms at full line rate. These are upper capacity estimates, not scheduling guarantees.

N=80 requires 1,920 bytes of float sample storage before metadata. Start sample queue capacity Q at 128 records and UART event queue capacity at 32 **as tunable bring-up choices**, not proven requirements. Q=128 corresponds to 32 ms of 4 kHz samples; allocation cost is `128 * sizeof(sample_message_t)` plus queue overhead. Total budget must include driver ring, event/sample queues, history, extractor scratch, task stacks, model storage and UI mailbox.

No allocation per byte/sample/window. Allocate before starting reception. Use float history only after quantization/feature tolerance tests; preserve double model normalization/scoring. Prefer double accumulation or periodic exact recomputation of sums of squares to bound long-run drift. Clamp tiny negative round-off only, not arbitrary invalid results.

Choose Q from worst measured processing stall and burst, with explicit margin. Average throughput must still exceed 4,000 samples/s; buffering cannot fix sustained overload. At rate fs and stride H, inference frequency is fs/H. Profile total work per H/fs interval, queue occupancy, stack watermarks, and ISR load with LCD active.

First-result recovery is approximately N/fs plus bounded transport, queue, computation and display delay; later decisions add up to H/fs of stride delay. Measure actual fault-onset-to-decision latency rather than equating it with window length. The unavailable-display deadline must budget the freshness timeout plus timer/scheduling and LCD refresh delay; set these together to meet the approved external deadline.

## 6. Function inventory and contracts

Notation: pointer parameters refer to the structures above. New names below describe behavior, not a mandate to rename existing working functions. Keep the existing public names: `uart_stream_init` maps to `RX_RING_BUFFER_Init`, `sample_window_init` maps to `window_init`, `sample_window_push` maps to `window_update`, and `display_task` maps to `lcd_prediction_task`. Preserve `SampleWindow_t` as the window type. Extend signatures only where a required status/configuration cannot otherwise be represented, and update every caller/test in the same stage. Internal helpers may be consolidated, but all listed behaviors must be covered; no placeholder `extern` functions may remain.

### A. Configuration and system lifecycle

| Function | Contract |
|---|---|
| `stream_config_validate(config) -> esp_err_t` | Reject unsupported/invalid pins and baud, nonpositive/nonfinite scales/rate, invalid N/H, impossible memory/queue bounds, nonpositive deadlines, incompatible feature/model metadata. Check wire load and warn/reject against approved margin. |
| `pipeline_init(config, context) -> esp_err_t` | Construct queues, health, window/extractor/model contexts before driver/task startup; all failure paths release only owned resources. |
| `pipeline_start(context) -> esp_err_t` | Create UI and processing tasks before RX; check every task-create result. Start UART only after consumers exist. If startup loses source bytes, remain unavailable and reacquire. |
| `pipeline_stop(context)` | Signal cancellation, wake bounded waits, join/acknowledge task exits, uninstall UART, then free queues/resources. Never delete a queue under a blocked task. |
| `app_main()` | Initialize board/LCD, validate config, initialize/start pipeline, report initialization errors as unavailable; no LED test loop that overrides fault status. |

### B. Final UART hardware functions (`uart_buffer.c`)

| Function | Contract |
|---|---|
| `uart_stream_init(config, uart_context) -> esp_err_t` | Sole installer; configure 8N1/baud/pins, allocate 1,024 RX bytes initially, return UART event queue. Set threshold/timeout using supported IDF APIs without losing overflow/error interrupts. Roll back driver installation on later failure. |
| `uart_stream_deinit(context)` | Delete only this component's installed driver; idempotent with ownership tracking. |
| `uart_stream_read(context, dst, capacity, timeout_ticks) -> int` | Actual byte count, zero timeout, negative failure; never assumes read/frame alignment. |
| `uart_stream_wait_event(context, event, timeout_ticks) -> bool` | Bounded wait; silence timeout is normal, not an error. |
| `uart_stream_buffered_bytes(context, out_count) -> esp_err_t` | Driver occupancy for bounded draining and observed high-water measurement. Sampling may miss the actual peak; label it accordingly. |
| `uart_stream_discard_input(context) -> esp_err_t` | Explicit recovery discard; caller must create a generation break and reset parser. |

Use direct ESP-IDF calls inside `uart_buffer.c` or small static helpers for read/event/occupancy operations; do not introduce wrappers solely to match conceptual names in this table. `RX_RING_BUFFER_Init` remains the final initializer. The old `uart_init`, `uart_read` and `uart_write` stay in the excluded legacy diagnostic unless another supported final caller demonstrates a need. Baseline transport sends no `PRED` reply.

### C. Pure protocol helpers (inside `uart_buffer.c`)

| Function | Contract |
|---|---|
| `crc16_ibm3740(bytes, length) -> uint16_t` | Byte-oriented CRC initialized at 0xFFFF; no heap or IDF dependencies. |
| `decode_i16_le(two_bytes) -> int16_t` | Explicit portable two's-complement wire decoding. |
| `uart_frame_decode(candidate[17], out_raw) -> frame_status_t` | Validate header and CRC over exactly 15 bytes before emitting all six counts and sequence. No partially valid output. |
| `uart_parser_init(parser)` / `uart_parser_reset(parser)` | Empty candidate; reset must not silently reset sequence or lifetime statistics. |
| `uart_parser_feed(parser, bytes, length, on_frame, on_reject, user)` | Consume arbitrary chunks; synchronous nonblocking callbacks; callback may not retain transient candidate pointer. Preserve incomplete `A5` and overlapping headers. |
| `sequence_reset(state)` | Clear baseline after restart/stale or uncertain discarded stream. |
| `sequence_classify(state, seq) -> FIRST/CONTIGUOUS/DUPLICATE/GAP` | Classification without mutation; expected `(last+1) mod 256`. |
| `sequence_accept(state, seq)` | Update baseline only for newly accepted, nonduplicate CRC-valid frames, including valid frames later lost at application handoff. |

Parser algorithm: search for A5; accept following 5A; collect to 17; decode. On valid frame consume all 17 even if payload contains A5 5A. On failed candidate notify rejection, discard its first byte, and rescan retained suffix before consuming more input. Maintain `0 <= used <= 17`; a false second byte equal to A5 remains a possible first byte. Never skip an entire failed candidate.

### D. RX task and stream health

| Function | Contract |
|---|---|
| `uart_Ring_Buffer_task(context)` | Sole UART reader, parser and sequence owner. Wait for event or bounded deadline, handle errors, drain bounded chunks, check deadline during bursts and after timeout. No model/LCD/per-sample logging. |
| `rx_handle_event(context, event)` | Handle UART_DATA, FIFO_OVF, BUFFER_FULL, FRAME_ERR, PARITY_ERR and BREAK where supported. Treat buffer-full conservatively as uncertain continuity. Count, invalidate, discard if required, reset parser/baseline; do not assume queue reset is a complete hardware purge. |
| `rx_on_frame(user, raw_sample)` | Classify sequence; discard immediate duplicate; create break on GAP; record accepted time/ordinal; nonblocking enqueue current generation message. |
| `rx_on_reject(user, reason)` | Increment CRC/resync counters; conservatively invalidate continuity without destroying parser's rescan suffix. Baseline may remain for CRC-only resync; clear it after deliberate input discard. |
| `rx_submit_sample(context, message) -> bool` | `xQueueSend` with zero wait. On full queue, count dropped sample and break generation immediately. Do not force a reset marker into the same full queue. Next successful sample carries new generation. |
| `stream_health_init(health)` | Start unavailable with no sequence baseline or ready authorization. |
| `stream_health_note_sample(health, now_us) -> generation` | Record only new nonduplicate valid arrivals, return current generation under lock. Does not mark prediction ready. |
| `stream_health_break(health, reason, now_us) -> generation` | Increment monotonic generation, clear processing-ready authorization immediately, notify UI/processing; return generation. Repeated stale checks must not generate endless transitions. |
| `stream_health_check_deadline(health, now_us) -> bool` | Atomically transition to stale once when acceptance age exceeds deadline; RX then resets parser/baseline. Also called before accepting new data after a long sleep so stale state is not concealed by a late sample. |
| `stream_health_authorize_result(health, generation, last_ordinal, window_end_us) -> bool` | Permit ready only if generation is still current and data/result age constraints hold. A break racing inference makes this fail. |
| `stream_health_revoke_result(health, generation, reason)` | Clear ready authorization for a failure in the current generation without fabricating a transport gap; ignore obsolete-generation requests. Used for feature/model errors. |
| `stream_health_snapshot(health, out)` | Coherent bounded lock/copy; no pointer to mutable state escapes. |
| `stream_stats_snapshot(context, out)` | Coherent counters, occupancy estimates and latency distributions; debug output at bounded low rate. |

The UI also evaluates age from a snapshot independently; even if RX is delayed, it must expire old predictions. State authorization never gives a result permanent validity.

### E. Processing/history (inside existing `data.c`)

| Function | Contract |
|---|---|
| `sample_decode_units(raw, scales[6], out[6]) -> bool` | Physical values = signed counts * units/count; reject nonfinite result. Not model standardization. |
| `sample_window_init(window, backing_store, N)` | Validate capacity, set count/head to zero, no per-sample allocation. |
| `sample_window_reset(window, generation)` | Clear valid count, ordinal tracking and accumulators; old memory need not be zeroed if never read as valid. |
| `sample_window_push(window, sample[6], metadata) -> status` | O(6) overwrite/append; enforce current generation and consecutive accepted ordinals; report full readiness only after N new contiguous samples. |
| `sample_window_ready(window) -> bool` | Exactly N valid samples and coherent metadata. |
| `sample_window_copy_chronological(window, destination, capacity) -> bool` | Oldest-to-newest view; when full oldest is next-write index. No raw physical-order array passed as chronological data. |
| `sample_window_recompute_sums(window)` | Optional numerical maintenance for incremental RMS; reference O(6N) recomputation. |
| `processing_task(context)` | Bounded sample wait; inspect health on timeout and before each append. Drop obsolete-generation queue entries, reset on generation/ordinal break, decode, append, extract/infer every H new valid samples, recheck generation/age before publishing. |
| `processing_reset(context, generation, reason)` | Reset history, feature cadence and any phasor/filter state that cannot span gaps; withdraw readiness. |
| `processing_publish_result(context, result) -> bool` | Authorize against live health, then overwrite latest-result mailbox. UI still validates generation to cover races after authorization. |

Processing must never reset the producer's queue while it is live. Old messages can be drained/discarded by generation. If stale backlog fills the queue, generation breaks remain visible via shared health, not only queued messages. Processing cannot declare ready using N samples of an obsolete generation.

### F. Feature extraction and model

| Function | Contract |
|---|---|
| `feature_extractor_init(context, config, model_metadata) -> status` | Validate approved sample/window/frequency/preprocessing contract; precompute coefficients and allocate scratch once. |
| `feature_extractor_reset(context)` | Clear any incremental/filter state after discontinuity. |
| `feature_compute_rms(window, out_six)` | Approved RMS definition; normally sqrt(mean(x squared)), but training-reference parity is the authority. |
| `feature_compute_phasors(window, config, out_six_complex)` | Approved frequency, sign, normalization, alignment/windowing; no assumption that 80 samples equals a cycle. |
| `feature_compute_sequences(phasors, out_voltage, out_current)` | Approved ABC phase convention and positive/negative/zero transformations. |
| `feature_compute_impedance(voltage, current, out_three)` | Approved magnitude/RMS-versus-phasor definition and low-current guard; do not invent a guard to make invalid values finite. |
| `feature_compute_imbalance(values, out)` | Approved imbalance formula and denominator policy. |
| `feature_safe_ratio(numerator, denominator, policy, out)` | Explicit trained/reference policy for small denominators; returns status. |
| `feature_extract(context, chronological_window, out_features[21]) -> status` | Assemble exact order below, check finite values/domain, return failure rather than publish a prediction from invalid features. |
| `model_validate_metadata(metadata) -> status` | 21 features, 11 classes, matching extractor contract ID, finite means and strictly positive finite scales. |
| `model_standardize(features[21], out_scaled[21]) -> status` | Apply `(x-mean)/scale` exactly once, using exported model arrays. |
| `score(scaled, scores)` | Existing generated 11-score evaluator, defined in exactly one translation unit. Scores are not calibrated probabilities. |
| `model_predict(features, out_prediction) -> status` | Validate, standardize, score, finite-check, deterministic first-index argmax for ties, attach model identifier. |
| `model_class_name(index) -> const char *` | Bounds-checked exported class map; invalid index is error, never Healthy. |

**Required feature order, from `models/softmaxLR.py` (zero-based):**

| Index | Feature | Index | Feature |
|---|---|---|---|
| 0 | send_v_rms_a_v | 11 | send_z_magnitude_c_ohm |
| 1 | send_v_rms_b_v | 12 | send_z_magnitude_a_ohm |
| 2 | send_v_rms_c_v | 13 | send_z_magnitude_b_ohm |
| 3 | send_v1_rms_v | 14 | send_i0_rms_a |
| 4 | send_v2_rms_v | 15 | send_i_rms_imbalance_pct |
| 5 | send_v0_rms_v | 16 | send_v_rms_imbalance_pct |
| 6 | send_i_rms_a_a | 17 | send_i2_i1_ratio |
| 7 | send_i_rms_b_a | 18 | send_i0_i1_ratio |
| 8 | send_i_rms_c_a | 19 | send_v2_v1_ratio |
| 9 | send_i1_rms_a | 20 | send_v0_v1_ratio |
| 10 | send_i2_rms_a | | |

Impedance ordering is **C,A,B**, not A,B,C. CSV column order and notebook-selected order are not substitutes for this list. Current class mapping is `0 AB, 1 ABC, 2 ABG, 3 AG, 4 BC, 5 BCG, 6 BG, 7 CA, 8 CAG, 9 CG, 10 Healthy`; regenerate labels from `model.classes_` and verify fixtures before release.

Some exercise notebooks define phasors/imbalance/ratios, but they are not established as the original stage-4 training generator. Do not treat their formulas as confirmed model requirements. Mahalanobis thresholds appear in the constraints checklist but no such detector is part of this verified classifier path; add it only under a separate approved specification. Do not invent confidence thresholds for the current argmax classifier.

### G. Display and existing indicators

| Function | Contract |
|---|---|
| `display_task(context)` | Only runtime LCD writer; wake on notification/mailbox or finite UI period. Read health and latest result; prioritize unavailable/error over class; check generation and ages every refresh. |
| `display_select_state(health, result, now_us) -> ui_state` | Pure testable decision: STARTING/RECOVERING/STALE/ERROR => DATA UNAVAILABLE; READY only when result generation and window-end ordinal match health authorization, last accepted sample is fresh, and result/window ages meet their limits. |
| `display_render(state, result)` | Use existing `lcd_send_command`/`lcd_print`; overwrite/pad complete rows so old characters disappear. Never block RX. |
| `indicator_apply(state, class)` | Approved LED mapping; unavailable distinct from Healthy; no simulated blinking loop overriding it. |

Reuse existing `lcd_init`, `lcd_send_command`, `lcd_print`, `led_init` and existing low-level LED setters. Their I2C/GPIO implementations are not to be rewritten merely for this pipeline. Check driver failure handling; if the current void LCD APIs cannot report bus faults, document that limit or extend them deliberately. Retain `lcd_prediction_task` in `uart_buffer.c` and make it UI-only when processing is introduced; move its inference work into `data.c`, not its task name into a new file. The duplicate in `uart_init.c` remains legacy-only and is never linked with the final version.

### H. Host/reference and export tooling (proposed MATLAB/Python entry points)

| Function/tool | Contract |
|---|---|
| `encode_uart_frame(seq, values, scales)` | Round nearest with ties away from zero, clamp to signed limits, log clipping by channel, serialize exact frame, append CRC. Reject NaN/Inf before conversion. |
| `crc16_reference(bytes)` | Independent reference implementation/library and fixtures; avoid validating two copies of the same bug. |
| `stream_uart_recording(port, recording, config)` | Open at 921,600/8N1, filter/decimate only if approved, pace against source sample schedule with absolute-time/batch strategy, increment sequence for every intended sample including known transmit drops, log source index/count/time. No per-frame host sleep assumed accurate at 250 us. |
| `reference_extract_features(samples, config)` | Authoritative reproducible extractor matching training, writes window boundaries, feature vectors and prediction fixtures. |
| `export_model_bundle(training_config, output_dir)` | Update current exporter to use repository-relative/argument paths and emit scorer, scaler, feature names/order, class names, model/contract IDs and training/split provenance together. Never refit scaling on test or bench input. |
| `run_uart_validation(config)` | Fixture/corruption/rate/restart/pressure runs and machine-readable expected/observed results; telemetry captured on separate debug path. |

Retain `test_uart_prediction.m` only as an explicitly separate legacy diagnostic with matched firmware mode/baud/reply behavior, or replace it. Do not auto-detect CSV and binary in the streaming parser. No second reader may share the same UART.

## 7. Recovery, timing, and concurrency specification

### State model

- BOOT/STARTING: unavailable; parser empty, no sequence baseline, no history authorization.
- RECOVERING: accepting current-generation samples, fewer than N contiguous samples or no valid result yet; unavailable.
- READY: at least one authorized full-window prediction; new windows remain subject to generation and age checks.
- STALE: deadline since last newly accepted sample exceeded; break generation, reset parser/sequence/history authorization, unavailable.
- ERROR: startup/configuration/processing error; unavailable until explicit successful recovery. Invalid feature extraction suppresses results; repeated failures require an observable error, not silent Healthy.

### Event rules

| Event | Byte/parser handling | History/result handling |
|---|---|---|
| Contiguous valid frame | Consume 17; update sequence/time/ordinal | Append current generation. |
| Immediate duplicate | Consume 17; do not update baseline/time/ordinal | No additional sample; no stale deadline extension. |
| Sequence mismatch | Consume valid frame, accept as new baseline | Break generation before enqueue; arriving sample starts new history. |
| CRC failure | Reject candidate, slide/rescan suffix | Conservative generation break; next usable sample starts history. |
| FIFO overflow/discard or uncertain buffer-full | Break, discard pending uncertain data, reset parser and sequence | Clear readiness immediately; old queue entries/results rejected by generation. |
| Queue enqueue failure | Count valid arrival and dropped handoff; no producer-side queue reset | Break generation; resume new history with next successfully delivered sample. |
| Stale timeout, including mid-frame | Reset parser and sequence baseline; discard ambiguous old buffered input if needed and record it | One generation break on transition; UI unavailable even with no UART events. |
| Feature/model failure | Keep transport telemetry; no fabricated measurement | Withdraw authorization/publish error; recover only on a new valid result, still subject to full history/generation rules. |

Use `esp_timer_get_time()` or equivalent monotonic int64 microseconds. At 100 Hz tick rate, 5 ms may convert to zero ticks: all intended blocking waits must clamp to at least one tick. Account for tick granularity in deadline guarantees. Initial event waits may use one tick; if required detection/freshness latency is tighter than 10 ms, approve a finer timer/wakeup or tick configuration and measure it rather than claiming sub-tick precision.

Give RX higher priority than processing, and UI lower priority than both; choose exact priorities/core affinity by measurement, not by pinning everything at priority 10. Bound each drain pass and check deadlines/health during sustained input. No long critical sections, per-sample logs, LCD calls, or blocking queue sends in RX.

Freshness at receiver acceptance cannot prove source freshness: USB/UART backlog and the lack of a source timestamp are inherent limitations. Real-time pacing, bounded measured backlog, result-age checks and known source-index logs are required. If source-age guarantees or reliable restart identification are necessary, a wider sequence/session/timestamp protocol is a future approved revision, not a silent extension of 17 bytes.

## 8. Incremental delivery and Test Engineer gates

Implement in the stages below, not as one large rewrite. Each stage must build independently and run on the board without relying on unfinished later-stage functions. Do not leave unresolved externs, pretend-success stubs, or fabricated model outputs to make a partial stage compile. Implement only the calls/resources required by the delivered stage. Keep the last passed stage reproducible through saved source revisions and configurations; do not accumulate permanent production feature flags for every historical stage.

The numbered engineering checklist following this table is the detailed work breakdown; this table defines the delivery boundaries and overrides any implication that all checklist work should be delivered at once.

Before S1, the selected RX task is a safe blocking/idle bring-up task, not the unfinished parser loop. Before S6, exclude unfinished inference code from the selected binary path rather than inventing features/results. These are honest partial capabilities documented in each stage note, not runtime claims that the system is complete.

| Stage | Production changes and enabled behavior | Test Engineer usability/acceptance gate |
|---|---|---|
| S0: isolate final path | CMake selects `uart_buffer.c`, not `uart_init.c`; `main.c` calls `RX_RING_BUFFER_Init` and creates `uart_Ring_Buffer_task`. Correct header/includes/build errors. No processing references or model calls yet. LCD shows DATA UNAVAILABLE. | Clean build, boot and initialization-failure test. Provide port/pins/baud and a one-command/one-script setup. Confirm one installed driver, one reader, no duplicate symbols and no null queue access. Source changes are limited to final-path isolation, not a repository reorganization. |
| S1: byte reception | Implement bounded reads, event handling, RX occupancy/byte/error telemetry and deliberate blocking. Keep incomplete parser/model work out of execution. Existing `lcd_prediction_task` may show status only; do not create its old inference body with an uninitialized queue. | Send known byte counts at low rate and target wire rate; confirm counts and no idle busy loop, watchdog, crashes or unbounded logs. Interrupt/error handling can be exercised before full frame processing. No assertion of frame correctness yet. |
| S2: valid binary frames | Complete pure CRC, signed decoding, parser/resync and a matching host fixture tool inside the existing layout. Test observer receives decoded counts; detector remains disabled. | V01–V04: exact fixture, all chunk boundaries, signed channel order, garbage/bit corruption/insert/delete recovery. Engineer can see decoded values and reject counters through a guarded test observer/debug channel, without modifying production logic. No per-sample target-rate print loop. |
| S3: continuity and freshness | Add sequence checks, generation/ordinal, stale state and nonblocking queue handoff. Use an explicitly test-only draining/stalling consumer until real processing is ready. Such consumer is not compiled into the final detector build. | V05–V07 transport portion: rollover, duplicates, gaps, mid-frame silence, forced queue/FIFO pressure. Verify invalidation even when the queue is full, no duplicate deadline refresh, and recovery on resumed frames. LCD still reports unavailable because no detector exists. |
| S4: history and RMS | Repair/build `data.c`; replace test consumer with real processing task. Keep `SampleWindow_t`, `g_window`, `window_init`, `window_update`; add reset/readiness/chronological access and `data.h`. No 21-feature inference until reference contract is approved. | Verify calibrated samples, N-record warmup, RMS against reference, more than two history wraps, arbitrary supported N, gap/stale/drop resets. Inject processing delay and confirm RX remains responsive. Export selected windows using bounded test capture, not continuous LCD output. |
| S5: complete feature extractor | After ML contract approval, extend `data.c` with all 21 features and explicit invalid-input policies. Use real golden waveform windows; classifier may remain disabled until feature parity passes. | Compare every feature/order/unit to approved reference, including low denominator, signed values, sequence convention, offsets/harmonics and frequency variation. A missing reference is a reported blocker, not a reason to guess formulas. |
| S6: model and display | Call model from `data.c`; standardize once. Keep `lcd_prediction_task` in `uart_buffer.c` as UI-only, reading real result mailbox and health. Preserve existing indicator drivers and public task name. | Golden features/scores/classes; end-to-end normal/fault cases; invalid scaling/model output; breaks during inference; stale UI and obsolete result rejection. No stale class may replace unavailable status. |
| S7: integrated rate acceptance | Tune only after profiling with real processing and LCD active. Freeze approved configuration and remove temporary test execution paths from release selection. | Complete V01–V09, sustained counts and latency/recall/headroom limits. Repeat usability procedure from a clean environment and archive all artifacts. |

S0–S4 can proceed while feature provenance is unresolved. S5 and detector acceptance cannot. Header names and source placement should remain stable between stages; later stages add behavior rather than moving earlier working code.

### Required handoff with every stage

The Implementer supplies a short stage note under the existing test/documentation area (or alongside `tools/` if none exists):

1. Stage ID, source revision or identifiable patch, changed files, and build selection. No commits are required unless requested.
2. Exact toolchain/environment activation, build/flash commands, wiring, serial port and debug-channel instructions. Expected observables must be visible without reading private task memory.
3. Test script/fixture version, commands, expected bytes/counts/status and quantitative pass conditions. A beginner following these steps should know whether the stage works.
4. Explicit supported and unsupported behaviors; for example, S2 validates frames but does not make fault predictions. Test-only consumers, delay injection and capture hooks must be labeled and absent/disabled in release builds.
5. Timeout/failure/restart procedure, known issues, memory/task configuration and actual test results. Distinguish host-only results from physical-board results.
6. Test Engineer verdict: PASS, FAIL, or BLOCKED with reason. Do not advance dependent integration until the previous gate passes; fixes must rerun prior relevant regression tests.

Use a compile-time test selection or component test target for error/delay injection, not edits to production logic for each test. Keep test capture bounded in RAM and drain it off the receive path. Do not add acknowledgments, `PRED` replies, or debug text to the sample protocol for test convenience.

### Detailed engineering checklist

1. [ ] **Freeze contracts and capture baseline.** Record revision, existing local changes, IDF/toolchain, board/adapter. Fill decision table in section 3; allow transport work to proceed while feature provenance is unresolved. Remove stale report links or replace with real repository references.
2. [ ] **Restore clean build and single startup path.** Resolve draft syntax/types/missing includes, remove nonexistent `uart.h`, eliminate final-build duplicate functions/private queues and unresolved placeholder externs. Keep final initialization in `uart_buffer.c`; exclude legacy `uart_init.c`. Repair and extend `data.c` in place when its stage is reached; do not relocate it or just add the broken draft to CMake.
3. [ ] **Implement pure protocol library and host fixtures.** Pass CRC/reference frame, signed limits, every split boundary, multiple frames/chunk, overlap/sync-in-payload, garbage, insertion/deletion/bit corruption, and bounded-memory fuzz cases before hardware integration.
4. [ ] **Implement health, RX task, and nonblocking handoff.** Add UART events, deadline checks, generation/ordinal propagation, coherent counters and rollback. Inject duplicate/gap/overflow/queue-full/stale conditions with fake time/driver; verify no old generation can become ready.
5. [ ] **Implement sample history and calibration.** Tests cover N=80 and a power-of-two N, warmup, repeated wrap, chronological extraction, gap reset, count/scaling limits, numerical drift and invalid values. Verify no window spans any injected break.
6. [ ] **Recover/approve feature reference and model bundle.** Gate detector development on complete extraction definitions. Export scaler/feature/class metadata automatically. If reference is missing, perform approved re-extraction/retraining work; transport-only success is not detector sign-off.
7. [ ] **Implement feature extractor and model wrapper.** Compare every feature, standardized input, class score and class output against independent golden windows. Include low-current/zero denominators, unbalance, offsets/harmonics, nominal-frequency variation and fault transitions. Verify impedance C,A,B ordering.
8. [ ] **Integrate processing and UI.** Run inference every approved H samples after N samples, publish generation-tagged results. Test break-during-inference, obsolete backlog, stale-with-duplicate-traffic, LCD delay/failure and startup failure. Old predictions must never override newer unavailable state.
9. [ ] **Configure hardware/debug and host streaming.** Move application logs off the data UART (USB Serial/JTAG or dedicated verified UART); verify ROM/boot log behavior, baud, wiring and logic levels. Confirm reference frame on ESP32, then demonstrate dropped-byte recovery before raising traffic.
10. [ ] **Run V01–V09 at target rate.** Start detector disabled, then enabled with LCD active; run 4 kHz if approved, optional 5 kHz stress only. Force overflow/drop/stale/restart, wrap history, and compare detector windows to source reference. Save artifacts and unexplained-count checks.
11. [ ] **Profile and tune.** Record run duration, CPU timing distributions, RX/event/sample occupancy, ISR rate, stack/heap margin, UI freshness and fault latency. Tune threshold/timeout/queue/stride only with repeatable evidence; rerun regression tests after changes.
12. [ ] **Release review.** Update report with actual configuration, decisions, measured results and known limits. Freeze model/extractor/protocol IDs and archive reproducible captures. Do not report acceptance while any required tolerance, duration, latency or recall criterion remains undefined.

Build verification: from the ESP-IDF project directory and an activated, recorded IDF environment, run `idf.py build`; use `idf.py -p <verified-port> flash` only with board authorization. Run portable unit tests on host and target-relevant integration tests; do not infer current success from an existing `build/` directory. Keep monitor off the host streaming port.

## 9. Verification matrix and acceptance artifacts

| Report test | Implementation tests / additional evidence |
|---|---|
| V01 | Independent CRC check string and exact 17-byte fixture; UART capture and six decoded counts. |
| V02 | Distinct signed channel patterns, ties-away rounding, rails/overrange, scale/basis agreement, host clipping log. |
| V03 | All 16 internal split boundaries, one-byte reads, random chunks, multiple frames, split A5/5A. |
| V04 | Bit flips/insertions/deletions/garbage, overlapping headers, sync in valid payload; no out-of-bounds writes and recovery of next intact frame. |
| V05 | 254,255,0,1; 40,41,43; 40,41,41,42; duplicates do not refresh freshness; generation/window assertions. |
| V06 | Mid-frame silence, startup midstream, source/MCU restart, delayed RX task; unavailable deadline and recovery bounded by approved limits. |
| V07 | Driver FIFO/ring pressure, event-queue saturation, application queue full, break during inference/UI publication. Conservative recovery even if detailed error events are lost. |
| V08 | Approved-duration run with known independent sample pattern/count and processing/LCD active. No unexplained count/CRC/gap/overflow; agreed occupancy and latency margins. |
| V09 | Source-to-count-to-physical-to-window-to-feature-to-score comparison, repeated history wrap, normal/fault records, post-decimation recall and detection latency. |

Event-queue saturation must not silently bypass stream validation: drain promptly, retain enabled hardware error handling, count observable symptoms, and use sequence/age/occupancy checks. The 8-bit wire sequence still cannot detect loss in exact multiples of 256; sustained tests require independent host counts/patterns. If guaranteed detection of every hardware discard is a requirement, validate the chosen IDF driver's behavior and add a proven error latch/driver integration or revise the protocol; do not claim event-queue telemetry alone proves it.

Required counters: intended/transmitted/clipped host samples; received bytes, valid frames, accepted new samples, CRC rejects, resyncs, duplicates, sequence discontinuities, receive discards/FIFO overflows/buffer-full/errors, application sample drops, obsolete-generation discards, stale transitions, feature/model failures, predictions and result supersedes. Record observed queue/ring peaks, processing/model times, receiver-to-result age, recovery latency and stack/heap margins. Aggregate on debug path, not per sample.

Archive: source revision, tool versions, config and board/wiring, model/extractor metadata and hashes, exact vectors, captures, transmitted/accepted counts, tolerances, expected-versus-observed results, fault recall and latency distributions. A completed implementation requires passing evidence, not merely the presence of functions.

## 10. Definition of done

- One buildable and selected binary receive path; no unresolved placeholders or duplicate owners.
- Wire profile and reference bytes unchanged, or a separately approved protocol revision.
- Correct signed/calibrated six-channel data and complete, reference-matched 21-feature extraction.
- No prediction uses a partial, discontinuous, obsolete-generation or expired window/result.
- Bounded memory and nonblocking reception; measured target-rate operation with processing and UI active.
- V01–V09 passed against approved quantitative limits; startup/restart/overflow/drop/silence recover observably.
- Model provenance, feature/class order, scaling, host pacing and hardware setup are reproducible.
- All unresolved signal/latency/model decisions explicitly signed off; no claims of protective-relay readiness.
