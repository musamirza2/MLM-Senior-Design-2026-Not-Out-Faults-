function stream_transmission_line(comPort, fs)
% STREAM_TRANSMISSION_LINE Continuously streams 3-phase 60 Hz waveforms over UART.
%
% Examples:
%   stream_transmission_line()              % COM15, fixed 960 samples/s
%   stream_transmission_line("COM15")       % 16 samples per 60 Hz cycle
%   stream_transmission_line("COM15", 960)  % Retained calling convention
% Experimental integration, not a validated fault-classification benchmark.
% Synthetic bases: phase-to-neutral 115 kV RMS, current 1 kA RMS.
% Instantaneous physical value = counts/4096 * the corresponding RMS base.
% Injected scenario names are NOT predictions. Read predictions on native USB/LCD.
%
% Exit controls while running:
%   - Press 'Q' or 'Esc' (or close the control window) for a clean stop
%   - Press 'Ctrl+C' in the MATLAB Command Window (port still closes safely)
%
% Live fault injection keys (in the control window):
%   '0' = Healthy 3-phase line (default)
%   '1' = Phase-A-to-Ground (AG) fault
%   '2' = Phase-B-to-Phase-C (BC) fault
%   '3' = Three-Phase (ABC) symmetrical fault

    if nargin < 1 || isempty(comPort)
        comPort = "COM15";
    end
    if nargin < 2 || isempty(fs)
        fs = 960;
    end
    validateattributes(fs, {'numeric'}, {'scalar', 'real', 'finite'});
    if fs ~= 960
        error('Prototype firmware expects 960 samples/s. Use stream_transmission_line("COM15").');
    end

    Ts       = 1 / fs;
    f_grid   = 60;          % 60 Hz nominal system frequency
    w        = 2 * pi * f_grid;
    PU_SCALE = 4096.0;      % 1 instantaneous pu = 4096 counts
    batchSamples = 16;     % One source cycle per serial write (272 bytes)

    expected = uint8(sscanf('A5 5A 2A 00 00 01 00 FF FF FF 7F 00 80 34 12 5D 5C', '%x').');
    assert(isequal(encode_frame(42, int16([0 1 -1 32767 -32768 4660])), expected), ...
        'Binary encoder self-test failed.');

    % Open serial port with automatic cleanup on exit or Ctrl+C
    s = serialport(comPort, 921600, ...
        "DataBits", 8, "Parity", "none", "StopBits", 1);
    cleanupSerial = onCleanup(@() delete(s)); %#ok<NASGU>

    pause(2);
    input("Reset ESP32, confirm startup, then press Enter: ", "s");

    % Shared state for live keyboard exit and fault switching
    isRunning = true;
    faultMode = "HEALTHY";

    % Lightweight control window so 'Q'/'Esc' or closing stops the loop cleanly
    fig = figure( ...
        "Name", "Transmission Line Streamer", ...
        "NumberTitle", "off", ...
        "MenuBar", "none", ...
        "ToolBar", "none", ...
        "Position", [300, 300, 380, 140], ...
        "KeyPressFcn", @onKeyPress, ...
        "CloseRequestFcn", @onCloseWindow);
    cleanupFig = onCleanup(@() closeIfValid(fig)); %#ok<NASGU>

    fmt = "Streaming 60 Hz 3-phase sine on %s (%d Hz)\n" + ...
          "Injected: %s (not prediction)\n\n" + ...
          "Keys: [0] Healthy  [1] AG  [2] BC  [3] ABC  |  [Q / Esc] Quit";

    statusText = uicontrol(fig, "Style", "text", ...
        "Units", "normalized", ...
        "Position", [0.05, 0.15, 0.90, 0.70], ...
        "FontSize", 10, ...
        "HorizontalAlignment", "left", ...
        "String", sprintf(fmt, comPort, fs, faultMode));
    drawnow;

    fprintf("Streaming infinite 60 Hz signal on %s at %d Hz...\n", comPort, fs);
    fprintf("EXPERIMENTAL: phase RMS base = 115000 V; current RMS base = 1000 A.\n");
    fprintf("Healthy fixture = 115000 V RMS and 800 A RMS per phase.\n");
    fprintf("Injecting HEALTHY at source sample 0. Read predictions on the LCD/native USB.\n");
    fprintf("Press 'Q' in the control window (or Ctrl+C here) to stop.\n");

    seq    = 0;
    tStart = tic;
    pacingOffset = 0;
    clippedSamples = 0;

    while isRunning
        % Absolute cycle pacing, not one MATLAB write/pause per sample.
        % A very late host is resynchronized rather than flooding old batches.
        targetTime = pacingOffset + (seq + batchSamples - 1) * Ts;
        while toc(tStart) < targetTime
        end
        if toc(tStart) - targetTime > 0.1
            pacingOffset = toc(tStart) - (seq + batchSamples - 1) * Ts;
            fprintf("Host pacing late at sample %d; resumed without a catch-up burst.\n", seq);
        end

        batch = zeros(17, batchSamples, 'uint8');
        for k = 1:batchSamples
            theta = w * seq * Ts;
            pu_vec = sqrt(2) * waveform_sample(theta, faultMode);
            rawCounts = round(pu_vec * PU_SCALE);
            clippedSamples = clippedSamples + any(rawCounts > 32767 | rawCounts < -32768);
            counts = int16(max(min(rawCounts, 32767), -32768));
            batch(:, k) = encode_frame(seq, counts).';
            seq = seq + 1;
        end
        write(s, batch(:), "uint8");

        % Service fault/exit keys once per cycle. UI is not in the sample loop.
        drawnow limitrate;
    end

    elapsed = toc(tStart);
    fprintf("Stopped cleanly after %d frames (%.2f s). Serial port %s closed.\n", ...
            seq, elapsed, comPort);
    fprintf("Observed mean rate %.1f samples/s; clipped samples %d.\n", seq / elapsed, clippedSamples);
    fprintf("After stopping, the result expires at 100 ms; UART stale timeout is 5 s.\n");

    % --- Nested UI Callbacks ---
    function onKeyPress(src, event)
        switch lower(event.Key)
            case {'q', 'escape'}
                isRunning = false;
                delete(src);
            case {'0', 'numpad0'}
                faultMode = "HEALTHY";
                updateLabel();
            case {'1', 'numpad1'}
                faultMode = "AG_FAULT";
                updateLabel();
            case {'2', 'numpad2'}
                faultMode = "BC_FAULT";
                updateLabel();
            case {'3', 'numpad3'}
                faultMode = "ABC_FAULT";
                updateLabel();
        end
    end

    function onCloseWindow(src, ~)
        isRunning = false;
        delete(src);
    end

    function updateLabel()
        fprintf("Injected %s at source sample %d (%.3f s); not a predicted class.\n", ...
                faultMode, seq, seq * Ts);
        if isvalid(statusText)
            statusText.String = sprintf(fmt, comPort, fs, faultMode);
        end
    end
end

function point = waveform_sample(theta, faultMode)
    % RMS-per-unit amplitudes. The caller supplies sqrt(2) for instantaneous samples.
    switch faultMode
        case "HEALTHY"
            v = [1.00, 1.00, 1.00];
            i = [0.80, 0.80, 0.80];
            currentLag = pi/6;
        case "AG_FAULT"
            v = [0.25, 0.97, 0.97];
            i = [2.15, 0.82, 0.82];
            currentLag = pi/6;
        case "BC_FAULT"
            v = [0.99, 0.45, 0.45];
            i = [0.80, 2.10, 2.10];
            currentLag = pi/6;
        case "ABC_FAULT"
            v = [0.20, 0.20, 0.20];
            i = [2.15, 2.15, 2.15];
            currentLag = pi/3;
        otherwise
            error('Unknown waveform scenario.');
    end
    phase = [0, -2*pi/3, 2*pi/3];
    voltage = v .* sin(theta + phase);
    current = i .* sin(theta + phase - currentLag);
    if faultMode == "AG_FAULT"
        current(1) = i(1) * sin(theta - pi/3);
    elseif faultMode == "BC_FAULT"
        current(2) = i(2) * sin(theta - pi/2);
        current(3) = -current(2);
    end
    point = [voltage, current];
end

function closeIfValid(h)
    if ~isempty(h) && isvalid(h)
        delete(h);
    end
end

function frame = encode_frame(sequence, counts)
    raw = uint16(mod(double(counts), 65536));

    frame = zeros(1, 17, "uint8");
    frame(1:2) = uint8([hex2dec('A5'), hex2dec('5A')]);
    frame(3) = uint8(mod(sequence, 256));
    frame(4:2:14) = uint8(bitand(raw, uint16(255)));
    frame(5:2:15) = uint8(bitshift(raw, -8));

    crc = uint16(hex2dec('FFFF'));
    for byte = frame(1:15)
        crc = bitxor(crc, bitshift(uint16(byte), 8));
        for bit = 1:8
            if bitand(crc, uint16(hex2dec('8000'))) ~= 0
                crc = bitxor(bitshift(crc, 1), ...
                             uint16(hex2dec('1021')));
            else
                crc = bitshift(crc, 1);
            end
        end
    end

    frame(16) = uint8(bitand(crc, uint16(255)));
    frame(17) = uint8(bitshift(crc, -8));
end
