function test_uart_s2(comPort)
%TEST_UART_S2 Physical UART fixtures for the S2 receiver.
% Observe ESP32 counters through the separate native USB console.
% This script does not automatically read or approve receiver results.
%
% The 1.2 second pause between cases intentionally causes S2 freshness
% timeouts. That is expected. Use test_uart_s2_continuous for LCD timing.

if nargin < 1
    comPort = "COM15";
end

reference = uint8([ ...
    hex2dec('A5'), hex2dec('5A'), hex2dec('2A'), ...
    0, 0, 1, 0, 255, 255, 255, 127, ...
    0, 128, 52, 18, hex2dec('5D'), hex2dec('5C')]);

referenceCounts = int16([0, 1, -1, 32767, -32768, 4660]);

assert(crc16_reference(uint8('123456789')) == uint16(hex2dec('29B1')));
assert(isequal(encode_frame(42, referenceCounts), reference));

s = serialport(comPort, 921600, ...
    "DataBits", 8, "Parity", "none", "StopBits", 1);
cleanup = onCleanup(@() delete(s)); %#ok<NASGU>

pause(2);
fprintf("Wait for S2 started and zero counters on the USB monitor.\n");
input("Press Enter to begin sending test packets: ", "s");

expectedValid = 0;

send_case("V01 exact reference", {reference}, 1);
fprintf("Expected counts: [0 1 -1 32767 -32768 4660]\n");

pattern = int16([-1234, 2345, -3456, 4567, -5678, 6789]);
send_case("V02 signed channel pattern", ...
          {encode_frame(43, pattern)}, 1);
fprintf("Expected counts: [-1234 2345 -3456 4567 -5678 6789]\n");

unitsPerCount = 1 / 4096;
values = [0.5, -0.5, 32767.5, -32768.5, 1.49, -1.49] ...
         * unitsPerCount;
unclipped = round(values / unitsPerCount);
clipped = unclipped < -32768 | unclipped > 32767;
quantized = int16(max(min(unclipped, 32767), -32768));

assert(isequal(quantized, int16([1, -1, 32767, -32768, 1, -1])));
fprintf("Quantization test clipped %d channels, expected 2.\n", nnz(clipped));
send_case("V02 rounding/saturation", ...
          {encode_frame(44, quantized)}, 1);

for split = 1:16
    frame = encode_frame(50 + split, referenceCounts);
    send_case(sprintf("V03 split after byte %d", split), ...
              {frame(1:split), frame(split + 1:end)}, 1);
end

f1 = encode_frame(80, int16([1, 2, 3, 4, 5, 6]));
f2 = encode_frame(81, int16([-1, -2, -3, -4, -5, -6]));
f3 = encode_frame(82, referenceCounts);
send_case("V03 three frames in one write", {[f1, f2, f3]}, 3);

embedded = encode_frame(90, int16([hex2dec('5AA5'), -1, 2, -3, 4, -5]));
send_case("V04 embedded payload sync", {embedded}, 1);
send_case("V04 garbage prefix", ...
          {[uint8([0, 17, 34, 51]), reference]}, 1);
send_case("V04 overlapping header", ...
          {[uint8(hex2dec('A5')), reference]}, 1);

bad = reference;
bad(4) = bitxor(bad(4), uint8(1));
send_case("V04 corrupted frame: no valid increment", {bad}, 0);
send_case("V04 intact frame after corruption", {reference}, 1);

deleted = reference([1:6, 8:17]);
send_case("V04 deleted byte then intact frame", ...
          {[deleted, reference]}, 1);

inserted = [reference(1:6), uint8(51), reference(7:17)];
send_case("V04 inserted byte then intact frame", ...
          {[inserted, reference]}, 1);

send_case("Final reference display", {reference}, 1);

fprintf("\nExpected final valid-frame increment: %d\n", expectedValid);
fprintf("Expected: 29, if starting from zero with no other sender.\n");
fprintf("UART/API/mailbox errors should remain zero.\n");
fprintf("Input discards should remain zero for this fixture; stale transitions are separate.\n");
fprintf("CRC failures should increase during deliberate corruption tests.\n");
fprintf("Compare receiver logs; this script alone does not establish PASS.\n");

    function send_case(name, chunks, validIncrement)
        fprintf("\n%s\n", name);

        for n = 1:numel(chunks)
            write(s, chunks{n}, "uint8");
            pause(0.01); % Keep split fragments below the 50 ms deadline.
        end

        expectedValid = expectedValid + validIncrement;
        fprintf("Expected cumulative valid increment: %d\n", expectedValid);
        pause(1.2); % Intentionally exercises stale detection between cases.
    end
end

function frame = encode_frame(sequence, counts)
assert(numel(counts) == 6);

unsignedCounts = uint16(mod(double(counts(:).'), 65536));
frame = zeros(1, 17, "uint8");
frame(1:2) = uint8([hex2dec('A5'), hex2dec('5A')]);
frame(3) = uint8(mod(sequence, 256));
frame(4:2:14) = uint8(bitand(unsignedCounts, uint16(255)));
frame(5:2:15) = uint8(bitshift(unsignedCounts, -8));

crc = crc16_reference(frame(1:15));
frame(16) = uint8(bitand(crc, uint16(255)));
frame(17) = uint8(bitshift(crc, -8));
end

function crc = crc16_reference(data)
crc = uint16(hex2dec('FFFF'));
polynomial = uint16(hex2dec('1021'));

for byte = data(:).'
    crc = bitxor(crc, bitshift(uint16(byte), 8));

    for bit = 1:8
        if bitand(crc, uint16(hex2dec('8000'))) ~= 0
            crc = bitxor(bitshift(crc, 1), polynomial);
        else
            crc = bitshift(crc, 1);
        end
    end
end
end
