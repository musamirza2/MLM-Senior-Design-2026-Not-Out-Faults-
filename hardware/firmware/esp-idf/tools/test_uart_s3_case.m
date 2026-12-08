function test_uart_s3_case(comPort, sequences)
% Send one case. Reset the receiver before each independent case.
% Observe results through the separate native USB console.

counts = [0, 1, -1, 32767, -32768, 4660];

s = serialport(comPort, 921600, ...
    "DataBits", 8, "Parity", "none", "StopBits", 1);
cleanup = onCleanup(@() delete(s)); %#ok<NASGU>

pause(2);
input("Reset ESP32, confirm zero counters, then press Enter: ", "s");

for sequence = sequences(:).'
    frame = zeros(1, 17, "uint8");
    frame(1:2) = uint8([hex2dec('A5'), hex2dec('5A')]);
    frame(3) = uint8(mod(sequence, 256));

    raw = uint16(mod(counts, 65536));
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

    write(s, frame, "uint8");
    pause(0.01);
end

fprintf("Sent %d frames. Inspect receiver counters.\n", numel(sequences));
pause(2);
end