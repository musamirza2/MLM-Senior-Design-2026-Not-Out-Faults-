# Experimental prediction test

## Scope

The user requested completion/testing before retraining compatible models. Inference now runs without an approval flag or a model-configuration structure. This supersedes the earlier disabled-contract handoff. It is an integration prototype, not validated fault-detection accuracy.

Existing RX/processing/LCD tasks and the 17-byte UART format are unchanged. CRC, generation/ordinal continuity, finite-value checks, stale/result expiry, and safe shutdown remain; they prevent corrupt or old input from authorizing a prediction.

## Fixed values

Essential signal values are grouped in `components/Communication/include/data.h`, not an adjustable settings framework:

| Value | Prototype |
|---|---|
| Source rate / fundamental | 960 samples/s / 60 Hz |
| Mahalanobis window | Latest 16 samples (one cycle) |
| Feature window | Latest 80 samples (five cycles, 83.33 ms) |
| Evaluation stride | 16 new samples; at most 60 gate evaluations/s after warmup |
| Counts | 4096 per instantaneous pu |
| Synthetic voltage base | 115000 V RMS, phase-to-neutral |
| Synthetic current base | 1000 A RMS |
| Result maximum input age | 100 ms |
| UART stale deadline | Existing 5-second visual-test value, shared in `board.h` |

MATLAB generates `sqrt(2) * RMS_pu * sin(phase)`, then quantizes/clamps to int16. Firmware converts voltage counts with `115000/4096` V/count and current counts with `1000/4096` A/count. Thus the Healthy fixture has 115 kV RMS and **800 A RMS** per phase (its current amplitude is 0.8 pu). The bases are synthetic test choices, not recovered sensor calibration or LR training metadata.

Both numerical paths now use **negative-exponent phasors with ABC phase order**. Mahalanobis previously used the notebook's positive exponent; its mean/covariance/threshold have NOT been retrained. The convention change makes prototype waveform processing consistent, but invalidates claims of original notebook parity. Preserve this convention when retraining or explicitly update and revalidate both paths.

The gate remains real: no anomaly skips LR; an anomaly runs the 21-feature extractor and LR only when 80 contiguous samples are available. No forced predictions or gate bypass were added. The existing provisional fundamental-RMS feature formulas and LR scaler/weights/class order are retained.

## Build and flash

From `hardware/firmware/esp-idf/` (the existing `/tmp/opencode` parent is writable):

```bash
bash tools/idf-build.sh -B /tmp/opencode/gated-build -D SDKCONFIG=/tmp/opencode/gated-sdkconfig -D SDKCONFIG_DEFAULTS=sdkconfig.defaults build
```

This avoids the old Makefiles/Ninja cache mismatch and does not overwrite project sdkconfig. With the board connected, use the matching build/config and the **native USB** port:

```bash
bash tools/idf-build.sh -B /tmp/opencode/gated-build -D SDKCONFIG=/tmp/opencode/gated-sdkconfig -p <NATIVE_USB_PORT> flash monitor
```

Replace the placeholder before running. Do not use the CH343 sample port for the native USB console. No board was flashed during implementation.

## MATLAB test

1. Open `hardware/firmware/esp-idf/tools/` in MATLAB.
2. Identify the CH343 sample port, for example COM15. Close other software using that port.
3. Optionally capture MATLAB's injected-scenario log with `diary("prototype_sender.log")`.
4. Run:

   ```matlab
   stream_transmission_line("COM15")
   ```

5. Reset the ESP32 when prompted; confirm startup on native USB, then press Enter in MATLAB.
6. Focus the control window and hold each scenario for several seconds:

   | Key | Injected scenario |
   |---|---|
   | 0 | Healthy waveform |
   | 1 | AG waveform |
   | 2 | BC waveform |
   | 3 | Balanced ABC sag/current surge |
   | Q / Esc | Stop and release serial port |

7. Compare injected scenario messages in MATLAB with predictions on native USB/LCD. Scenario labels are never represented as observed predictions.
8. Stop transmission. The old class must expire after the 100 ms result-age limit plus bounded UI refresh/render time, even though the UART stale message appears later (5 s plus refresh).

The optional historical `fs` argument accepts only 960; other values error rather than silently changing the model sampling basis. Frames are sent in 16-sample/272-byte cycle batches. Source time is index/960; observed host delivery timing is not exact waveform timing. Large host delays resynchronize pacing instead of sending an unbounded catch-up burst. The final log reports mean delivered frame rate and clipped-sample count. A slow/jittery host is a transport finding, not a model result.

Expected observables:

- Startup announces `EXPERIMENTAL predictions` and the synthetic unit bases; no `MODEL CONTRACT` block remains.
- Low-rate `MODEL EXPERIMENTAL` logs include gate/anomaly/LR counters, current-result validity, state, distance, class and input age. `class=-` means no currently valid classified output, not Healthy.
- LCD shows warmup, classifying, no anomaly, a class, or unavailable/error as appropriate. Keep queue drops and UART/CRC errors at zero in an ordinary run.
- Before 16 samples, no gate evaluation. On an early anomaly, no classifier call until sample 80. Steady inference cadence is every 16 samples.

## Host observations, not accuracy expectations

The quantized synthetic fixture equivalents produced these results in host C tests:

| Injected fixture | Distance (approximately) | Gate | LR label |
|---|---:|---|---|
| Healthy | 9.691 | Anomaly | ABC |
| AG | 4244.018 | Anomaly | ABG |
| BC | 3686.476 | Anomaly | BCG |
| ABC | 9.659 | Anomaly | ABC |

These are **known model disagreements**, not a passing accuracy test and not guaranteed target results at transitions. All four fixtures currently exercise LR. A separate constructed near-mean waveform in the host suite verifies that the non-anomaly path makes zero LR calls. Do not raise thresholds or force classes merely to make the fixture names match the LCD.

Ratios discard absolute magnitude: a balanced ABC sag/surge can have nearly the same gate ratios as Healthy. Retraining alone may not solve that observability issue; amplitude features or a separately approved gate change may eventually be needed.

## Verification

From the repository root:

```bash
python3 hardware/firmware/esp-idf/tools/test_gated_processing.py
python3 hardware/firmware/esp-idf/tools/test_lcd_errors.py
git diff --check
```

Observed: host tests PASS with UBSan; full ESP32-S3 binary and isolated legacy builds PASS (ESP-IDF 6.2). The waveform tests include quantization, fixed-unit conversion, all four scenarios, gate bypass/refill/error paths and result expiry. LCD host failure tests still pass. MATLAB/Octave is not installed in the implementation environment, so the actual MATLAB GUI/serial run and physical LCD/UART predictions are **not tested**. Training parity, target throughput/stack margins and accuracy remain open.

The old `test_uart_s4.m` count fixtures are transport/history diagnostics, not realistic model input. Their raw-count RMS expectations now require the V/count and A/count conversion above; the stale case now waits 6 seconds to exceed the current 5-second UART deadline.
