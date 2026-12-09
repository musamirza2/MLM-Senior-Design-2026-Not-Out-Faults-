function stream_transmission_line(comPort, fs)
% STREAM_TRANSMISSION_LINE Continuously streams 3-phase 60 Hz waveforms over UART.
%
% Examples:
%   stream_transmission_line()               % Defaults to "COM15" at 1920 Hz (32 samples/cycle)
%   stream_transmission_line("COM15", 1920)  % 1920 Hz real-time 60 Hz simulation
%   stream_transmission_line("COM15", 100)   % Slower 100 Hz rate for serial log inspection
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
        fs = 1920; % 32 samples per 60 Hz cycle (Ts = 520.8 us)
    end

    Ts       = 1 / fs;
    f_grid   = 60;          % 60 Hz nominal system frequency
    w        = 2 * pi * f_grid;
    PU_SCALE = 4096.0;      % Q3.12 fixed-point scaling (1.0 pu = 4096)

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
          "State: %s\n\n" + ...
          "Keys: [0] Healthy  [1] AG  [2] BC  [3] ABC  |  [Q / Esc] Quit";

    statusText = uicontrol(fig, "Style", "text", ...
        "Units", "normalized", ...
        "Position", [0.05, 0.15, 0.90, 0.70], ...
        "FontSize", 10, ...
        "HorizontalAlignment", "left", ...
        "String", sprintf(fmt, comPort, fs, faultMode));
    drawnow;

    fprintf("Streaming infinite 60 Hz signal on %s at %d Hz...\n", comPort, fs);
    fprintf("Press 'Q' in the control window (or Ctrl+C here) to stop.\n");

    seq    = 0;
    tStart = tic;

    while isRunning
        % Sub-millisecond pacing (avoids Windows pause() ~15 ms timer jitter)
        targetTime = seq * Ts;
        while toc(tStart) < targetTime
        end

        t     = seq * Ts;
        theta = w * t;

        % Generate instantaneous 3-phase per-unit waveforms
        switch faultMode
            case "HEALTHY"
                va = 1.00 * sin(theta);
                vb = 1.00 * sin(theta - 2*pi/3);
                vc = 1.00 * sin(theta + 2*pi/3);

                ia = 0.80 * sin(theta - pi/6);
                ib = 0.80 * sin(theta - pi/6 - 2*pi/3);
                ic = 0.80 * sin(theta - pi/6 + 2*pi/3);

            case "AG_FAULT"
                va = 0.25 * sin(theta);                  % Phase A voltage sag
                vb = 0.97 * sin(theta - 2*pi/3);
                vc = 0.97 * sin(theta + 2*pi/3);

                ia = 2.15 * sin(theta - pi/3);           % Phase A fault current surge
                ib = 0.82 * sin(theta - pi/6 - 2*pi/3);
                ic = 0.82 * sin(theta - pi/6 + 2*pi/3);

            case "BC_FAULT"
                va = 0.99 * sin(theta);
                vb = 0.45 * sin(theta - 2*pi/3);         % Phase B & C sag
                vc = 0.45 * sin(theta + 2*pi/3);

                ia = 0.80 * sin(theta - pi/6);
                ib = 2.10 * sin(theta - pi/2);           % High B-C fault loop current
                ic = -ib;

            case "ABC_FAULT"
                va = 0.20 * sin(theta);                  % Symmetrical 3-phase sag
                vb = 0.20 * sin(theta - 2*pi/3);
                vc = 0.20 * sin(theta + 2*pi/3);

                ia = 2.15 * sin(theta - pi/3);           % Symmetrical 3-phase surge
                ib = 2.15 * sin(theta - pi/3 - 2*pi/3);
                ic = 2.15 * sin(theta - pi/3 + 2*pi/3);
        end

        % Convert per-unit doubles to Q3.12 int16 counts and clamp to int16 limits
        pu_vec = [va, vb, vc, ia, ib, ic];
        counts = int16(max(min(round(pu_vec * PU_SCALE), 32767), -32768));

        % Encode 17-byte frame and transmit over UART
        write(s, encode_frame(seq, counts), "uint8");
        seq = seq + 1;

        % Service UI key presses and Ctrl+C once per 60 Hz cycle (every 32 frames)
        if mod(seq, 32) == 0
            drawnow limitrate;
        end
    end

    elapsed = toc(tStart);
    fprintf("Stopped cleanly after %d frames (%.2f s). Serial port %s closed.\n", ...
            seq, elapsed, comPort);

    % --- Nested UI Callbacks ---
    function onKeyPress(~, event)
        switch lower(event.Key)
            case {'q', 'escape'}
                isRunning = false;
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

    function onCloseWindow(~, ~)
        isRunning = false;
    end

    function updateLabel()
        if isvalid(statusText)
            statusText.String = sprintf(fmt, comPort, fs, faultMode);
        end
    end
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