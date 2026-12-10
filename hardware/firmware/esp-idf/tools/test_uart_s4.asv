function test_uart_step(comPort, val1, val2)
% TEST_UART_STEP Sends val1 for 10s, then switches to val2 for 30s (40s total).
% Example: test_uart_step("COM15")

    if nargin < 1 || isempty(comPort)
        comPort = "COM15";
    end
    if nargin < 2 || isempty(val1)
        val1 = int16([0 1 -1 32767 -32768 4660]);
    end
    if nargin < 3 || isempty(val2)
        val2 = int16([100 -200 300 -400 500 -600]);
    end

    val1 = int16(val1);
    val2 = int16(val2);

    Ts = 0.01;              % 100 Hz frame rate (matches pause(0.01) in test_uart_s4)
    tSwitch = 10.0;         % Switch to val2 after 10 seconds
    tTotal = 40.0;          % 10s + 30s = 40 seconds total duration
    totalFrames = round(tTotal / Ts);

    s = serialport(comPort, 921600, ...
        "DataBits", 8, "Parity", "none", "StopBits", 1);
    cleanup = onCleanup(@() delete(s)); %#ok<NASGU>

    pause(2);
    input("Reset ESP32, confirm startup, then press Enter: ", "s");

    fprintf("Sending first value set for 10 s...\n");
    switched = false;
    tStart = tic;

    for seq = 0:(totalFrames - 1)
        targetTime = seq * Ts;
        while toc(tStart) < targetTime
        end

        if targetTime < tSwitch
            point = val1;
        else
            if ~switched
                fprintf("10 s elapsed: switching to second value set for 30 s...\n");
                switched = true;
            end
            point = val2;
        end

        write(s, encode_frame(seq, point), "uint8");
    end

    pause(1.5);
    fprintf("Finished 40 s step test (%.2f s actual). Save the complete ESP32 console output.\n", ...
            toc(tStart));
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