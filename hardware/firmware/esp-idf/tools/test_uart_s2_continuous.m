function test_uart_s2_continuous(comPort)
%TEST_UART_S2_CONTINUOUS Validate S2 freshness and readable LCD output.
% Keep the inter-frame interval below the 50 ms freshness deadline.

if nargin < 1
    comPort = "COM15";
end

counts = int16([0, 1, -1, 32767, -32768, 4660]);
s = serialport(comPort, 921600, ...
    "DataBits", 8, "Parity", "none", "StopBits", 1);
cleanup = onCleanup(@() delete(s)); %#ok<NASGU>

pause(2);
fprintf("Zero counters on the USB monitor, then press Enter.\n");
input("Press Enter to stream 20 frames: ", "s");

for sequence = 100:119
    write(s, encode_frame(sequence, counts), "uint8");
    pause(0.01);
end

fprintf("Sent 20 frames at approximately 10 ms intervals.\n");
fprintf("Expected: accepted=20, duplicates=0, uart_err=0, input_discards=0.\n");
fprintf("The LCD should remain on raw data while streaming, then become unavailable after 50 ms.\n");

% A partial frame must not be completed with bytes that arrive after timeout.
partial = encode_frame(200, counts);
write(s, partial(1:8), "uint8");
pause(0.10);
write(s, partial(9:end), "uint8");
pause(0.20);

% Recovery after the timeout accepts a new sequence as a fresh baseline.
write(s, encode_frame(201, counts), "uint8");
pause(0.10);
fprintf("Partial-frame recovery complete. Expected accepted total: 21.\n");
fprintf("The delayed remainder must not form seq 200; seq 201 must be accepted.\n");
end

function frame = encode_frame(sequence, counts)
unsignedCounts = uint16(mod(double(counts(:).'), 65536));
frame = zeros(1, 17, "uint8");
frame(1:2) = uint8([hex2dec('A5'), hex2dec('5A')]);
frame(3) = uint8(mod(sequence, 256));
frame(4:2:14) = uint8(bitand(unsignedCounts, uint16(255)));
frame(5:2:15) = uint8(bitshift(unsignedCounts, -8));

crc = uint16(hex2dec('FFFF'));
for byte = frame(1:15)
    crc = bitxor(crc, bitshift(uint16(byte), 8));
    for bit = 1:8
        if bitand(crc, uint16(hex2dec('8000'))) ~= 0
            crc = bitxor(bitshift(crc, 1), uint16(hex2dec('1021')));
        else
            crc = bitshift(crc, 1);
        end
    end
end
frame(16) = uint8(bitand(crc, uint16(255)));
frame(17) = uint8(bitshift(crc, -8));
end
