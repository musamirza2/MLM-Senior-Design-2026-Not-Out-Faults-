# Simulink to ESP32-S3 UART data transfer

**Status:** Design and bench validation plan. The binary profile below proposes values where the design sketch left them open. Hardware performance and measurement scaling still need validation.

## 1. Purpose and system boundary

The host sends one synchronized set of three phase voltages and three phase currents per application frame. The ESP32-S3 reconstructs the measurements, checks sample continuity, and supplies the samples to the fault detector. The transfer must preserve channel order, signed values, and the sample spacing used by the detector. The receiver must also tell the display when the input data can no longer support a current prediction.

```mermaid
flowchart LR
    S["Simulink: six channels"] --> P["Select stream rate<br/>Scale and encode"]
    S --> L["Reference log"]
    P -->|"17-byte frames over UART"| F["ESP32-S3 UART RX FIFO"]
    F -->|"Driver interrupt handler"| R["Software RX ring buffer"]
    R --> T["UART task: parse, check CRC<br/>and sequence, decode"]
    T -->|"Validated six-channel samples"| W["Sample-history ring buffer<br/>Owned by processing task"]
    W -->|"Contiguous sample window"| D["Fault detector"]
    T --> H["Link health"]
    D --> O["Display status"]
    H --> O
```

The [existing MATLAB serial example](../matlab/Send_to_esp32.m) writes 21 comma-separated values at 115,200 baud followed by a newline. It is a separate bench example. Both endpoints must switch to the binary profile to run this test. The [Stage 5 deployment specification](stage_5_mcu_deployment_spec.md) evaluates candidate classifier feature sets. The UART interface carries raw samples, so its six-channel layout is independent of which classifier feature set is selected.

## 2. Proposed binary interface

The link is one-way from host to ESP32-S3. Use **921,600 baud, 8N1** (eight data bits, no parity, one stop bit) for target-rate bring-up. The baseline has no flow control, acknowledgments, or retransmissions. Send exactly 17 binary bytes per sample with no line terminator. Use a dedicated UART or route debug output through a separate channel. Record the board, interface or USB adapter, UART port, GPIO assignments, wiring, and logic levels in the bench setup.

| Byte offset, zero-based | Size | Field | Encoding |
|---|---:|---|---|
| 0–1 | 2 B | Sync header | Literal bytes `A5 5A`, in that order |
| 2 | 1 B | Sequence | Unsigned counter, modulo 256 |
| 3–4 | 2 B | Va | Signed 16-bit, little-endian |
| 5–6 | 2 B | Vb | Signed 16-bit, little-endian |
| 7–8 | 2 B | Vc | Signed 16-bit, little-endian |
| 9–10 | 2 B | Ia | Signed 16-bit, little-endian |
| 11–12 | 2 B | Ib | Signed 16-bit, little-endian |
| 13–14 | 2 B | Ic | Signed 16-bit, little-endian |
| 15–16 | 2 B | CRC | CRC-16/IBM-3740, low byte first |

The CRC covers bytes **0–14**, including the header and sequence byte. Use polynomial `0x1021`, initial value `0xFFFF`, no input or output reflection, and final XOR `0x0000`. The ASCII check string `123456789` produces `0x29B1`.

**Reference frame.** Sequence `42` and raw channel counts `[0, 1, -1, 32767, -32768, 4660]` produce CRC `0x5C5D` and these exact wire bytes:

```text
A5 5A 2A 00 00 01 00 FF FF FF 7F 00 80 34 12 5D 5C
```

For each channel, divide the measurement in engineering units by the agreed units per count, round to nearest with ties away from zero, and clamp to the signed 16-bit range `[-32768, 32767]`. Decode by multiplying the signed count by the same units per count. Without clipping, the quantization error is at most half a count, subject to arithmetic tolerance. Before physical-value tests, record the per-channel units and scales, primary versus secondary measurement basis, expected fault extrema, and acceptable error. Log clipping at the transmitter. This frame has no clipping flag, and a rail value alone cannot distinguish a clipped value from a legitimate endpoint.

## 3. Sample rate and timing

8N1 uses ten wire bits per byte, including the start and stop bits. The 17-byte frame costs **170 bits per six-channel sample**. At 921,600 baud the theoretical ceiling is about **5,421 samples/s**, and one frame takes about **184 µs** to serialize.

| Sample rate | Required wire rate | Load at 921,600 baud | Use |
|---|---:|---:|---|
| 4,000 samples/s | 680,000 bit/s | 73.8% | Proposed bench target with headroom |
| 5,000 samples/s | 850,000 bit/s | 92.2% | Optional stress point |
| 20,000 samples/s | 3,400,000 bit/s | 369% | Stage 1 simulation rate, exceeds this UART profile |

The [default simulation case](../matlab/config/default_case.m) uses 20 kHz. If the detector's required bandwidth allows a 4 kHz stream, filter before decimating by five and confirm feature values, fault recall, and detection latency using data processed at 4 kHz. If 20 kHz must reach the ESP32, revisit the transport or encoding and measure sustained delivery before selecting it.

Sample time comes from the source schedule. USB buffering and task scheduling can deliver several frames together. Compute spacing within a contiguous sample window from the configured stream rate, and use receiver wall time for freshness checks. This frame carries no source timestamp. When replaying recorded samples, pace the transmitter in real time or document the replay speed. Measure actual throughput on the chosen host path.

## 4. Receiver behavior

1. **Receive bytes.** Use the ESP-IDF UART driver and start with a 1,024-byte software RX ring buffer. FIFO byte threshold and RX idle timeout cause the driver to service incoming bytes. The UART task reads available bytes with `uart_read_bytes()`. A read can end anywhere in a frame or span several frames. Choose the byte threshold and idle timeout by measuring delivery latency and overhead. [ESP32-S3 UART driver reference](https://docs.espressif.com/projects/esp-idf/en/release-v5.4/esp32s3/api-reference/peripherals/uart.html)
2. **Find and validate a frame.** Search for `A5 5A` and keep partial headers and frames across reads. Once 17 bytes are available, verify the CRC. On failure, advance one byte from that candidate and resume searching so a real header inside the rejected candidate is still eligible. On success, consume the whole frame.
3. **Check sample continuity.** Accept the first valid frame as the sequence baseline. For later frames, compare with `(last_accepted + 1) mod 256`. Drop an immediate duplicate of the last accepted sequence under normal continuous operation. Treat other mismatches as discontinuities, invalidate the prior window, and use the valid arriving sample as the start of a new window. Schedule the counter per intended stream sample, so a known transmit-side drop consumes a sequence number. Use a link restart or stale-data event to clear the baseline and accept the next valid frame anew.
4. **Deliver measurements.** Decode all six channels together. Pass each sample and any discontinuity indication to the processing task in order. Treat drops between the parser and processing task as discontinuities too. The processing task appends each accepted sample to its sample-history ring buffer.
5. **Handle receive errors and stale data.** Treat FIFO overflow or deliberate buffer discard as a stream break. Reset parser state for discarded data and invalidate the window. Use an application deadline measured from the last newly accepted sample to detect silence, even when no UART events arrive. On expiry, clear any partial frame and invalidate the window. During stale data or window recovery, report `DATA UNAVAILABLE`. Resume predictions when the required contiguous window has been rebuilt. Keep LCD updates outside reception.

**Sequence example.** At 4 kHz, samples are 250 µs apart. The ESP32 receives `40, 41, 43`, and all three CRCs pass. It expected `42`, so it records a discontinuity and starts a fresh window at `43`. Samples `41` and `43` were 500 µs apart on the source schedule. Treating them as adjacent 250 µs samples would distort time-dependent features. The sequence wraps normally from `255` to `0`. A one-byte counter cannot distinguish losses in multiples of 256 frames from a continuous sequence, and a transmitter restart can resemble either a gap or normal rollover. Use the stale-data deadline for stopped streams and record restarts during tests.

At 4 kHz the application produces **68,000 bytes/s**. An empty 1,024-byte ring therefore represents about **15 ms** of average traffic before overhead, or about **11 ms** if bytes arrive continuously at line rate. These are capacity estimates. Measure the high-water mark with realistic USB bursts and with processing and display active.

### Sample-history ring buffer

The UART RX ring holds incoming bytes for the parser. The separate sample-history ring holds one decoded record `[Va, Vb, Vc, Ia, Ib, Ic]` per accepted sample, keeping all six channels aligned. A queue between tasks, if used, hands off records in order. The processing task owns the history ring and updates it continuously so the detector has samples from before an anomaly.

Size the history for the longest contiguous interval the detector needs. At 4,000 samples/s, a 20 ms window requires 80 records and 1,920 bytes for six `float32` values per record, before metadata. Once full, each new record replaces the oldest. Read the window from oldest to newest even when it crosses the physical end of the ring. After a sequence gap, stale-data timeout, or handoff drop, invalidate the old history before building a new contiguous window.

## 5. Validation plan

Validate the encoder and parser against exact byte fixtures first. Then run the same checks over the physical UART, with the detector disabled initially and again with normal processing and display load.

| Test | Procedure | Pass condition |
|---|---|---|
| V01 Frame encoding | Send the reference frame and compare against an independent CRC calculation and a byte capture. | All 17 bytes and all six decoded counts match. |
| V02 Scaling and channel order | Give each channel a distinct signed value. Include half-count cases, signed limits, and overrange values. | Channel order and signs match. Unclipped values meet the half-count bound. Overrange values saturate and are logged. |
| V03 Arbitrary read boundaries | Split a frame at every byte boundary, including between sync bytes. Then deliver multiple frames in one chunk. | Every valid frame is decoded once and in order. |
| V04 Corruption and resync | Flip a covered bit, insert or delete one byte, or prefix garbage. Include sync bytes within a legitimate payload and send intact frames after each error. | Corrupted test frames yield no samples. The next intact frame is recovered. Embedded sync bytes do not split a valid frame. |
| V05 Continuity and rollover | Exercise `254, 255, 0, 1`, `40, 41, 43`, and `40, 41, 41, 42`. | Rollover is continuous. The gap invalidates the old window. The duplicate produces no extra sample. |
| V06 Silence and restart | Stop mid-frame, wait past the freshness deadline, then restart the transmitter. Reset the ESP32 while the transmitter is running in a separate run. | Display reports unavailable by the agreed deadline when input is stale. Parser reacquires alignment and predictions resume after a contiguous window is available. |
| V07 Buffer pressure | Delay the receiver or processing task enough to force a known overflow or queue drop. | Drop or overflow is recorded, the affected window is invalidated, and the receive path recovers. |
| V08 Sustained throughput | Stream a known pattern at the selected rate with processing and LCD active. Record run duration, transmitted and accepted samples, peak buffer fill, and latency. | No unexplained count mismatch, CRC failures, sequence gaps, or overflows. Buffer fill and latency meet agreed limits. |
| V09 Detector input agreement | Compare source samples, decoded samples, and detector windows against the reference path at the chosen stream rate. Include normal and fault recordings, and stream past the history ring's capacity to exercise wraparound. | Channel values and window boundaries agree within tolerance. Samples stay in chronological order across ring wraparound, and no window spans a known gap. Fault recall and detection latency meet the deployment targets. |

Log source sample index and transmit counts, received bytes, accepted samples, CRC failures, resynchronizations, sequence discontinuities, duplicates, FIFO/ring overflows, sample queue drops, peak buffer fill, and stale transitions. Save the reference vectors, firmware revision, test configuration, captures, and expected versus observed results. Use an independent sample count or known data pattern in sustained tests because the 8-bit counter alone cannot prove zero loss.

## 6. Decisions needed before target-rate acceptance

| Owner | Record before sign-off |
|---|---|
| Signal processing | Required stream rate and bandwidth, per-channel scales and units, window length, and acceptable quantization and detection errors. |
| Firmware and hardware | Board and adapter, UART port and pins, measured baud and throughput, FIFO threshold, idle timeout, queue sizes, and required buffer margin. |
| Systems and validation | Freshness deadline, time to recover, maximum detection latency, sustained test duration, and acceptance results for V01–V09. |

The first bench milestone is to send the exact reference frame from the host, decode all six counts on the ESP32-S3, and demonstrate recovery when a byte is dropped. Target-rate sign-off follows after sustained streaming and detector-input validation.
