function test_uart_s4(comPort, testName)
% Physical S4 tests. Reset ESP32 before each independent test.
% Example: test_uart_s4("COM15", "constant")
% Legacy count fixtures, not prediction-accuracy tests. Prototype firmware now
% converts counts to V/A, so old raw-count RMS expectations must be scaled.

if nargin < 1
    comPort = "COM15";
end
if nargin < 2
    testName = "constant";
end

reference = int16([0 1 -1 32767 -32768 4660]);

s = serialport(comPort, 921600, ...
    "DataBits", 8, "Parity", "none", "StopBits", 1);
cleanup = onCleanup(@() delete(s)); %#ok<NASGU>

pause(2);
input("Reset ESP32, confirm startup, then press Enter: ", "s");

switch lower(string(testName))
    case "warmup79"
        send_frames(0:78, reference, false);

    case "warmup80"
        send_frames(0:79, reference, false);

    case "constant"
        send_frames(0:499, reference, false);

    case "alternating"
        % All values are safe to negate as int16.
        pattern = int16([100 -200 300 -400 500 -600]);
        send_frames(0:499, pattern, true);

    case "stale"
        % First 40 samples must not survive the silence.
        send_frames(0:39, reference, false);
        pause(6.0); % Current visual-test UART stale deadline is 5 seconds.
        send_frames(40:119, reference, false);

    case "gap"
        % Skip sequence 40 after 40 accepted frames.
        send_frames(0:39, reference, false);
        send_frames(41:120, reference, false);

    case "duplicate"
        % Duplicate seq 39 must not fill slot 41.
        send_frames(0:39, reference, false);
        send_frames(39, reference, false);
        send_frames(40:79, reference, false);

    otherwise
        error("Unknown test name.");
end

pause(1.5);
fprintf("Finished %s. Save the complete ESP32 console output.\n", ...
        string(testName));

    function send_frames(sequences, values, alternate)
        for k = 1:numel(sequences)
            point = values;
            if alternate && mod(k, 2) == 0
                point = -point;
            end

            write(s, encode_frame(sequences(k), point), "uint8");
            pause(0.01);
        end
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
