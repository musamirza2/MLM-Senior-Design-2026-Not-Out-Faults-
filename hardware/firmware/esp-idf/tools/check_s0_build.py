#!/usr/bin/env python3
"""Check the selected binary pipeline source and compiled global symbols.

Run in the activated ESP-IDF environment; this does not flash or test hardware.
"""

import argparse
from collections import Counter
import json
from pathlib import Path
import shutil
import subprocess


def main():
    project = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=project / "build")
    parser.add_argument("--no-lcd", action="store_true",
                        help="Expect the test-only LCD console backend")
    args = parser.parse_args()
    build = args.build_dir.resolve()

    try:
        config = json.loads((build / "config/sdkconfig.json").read_text())
        commands = json.loads((build / "compile_commands.json").read_text())
        sources = {
            Path(entry["file"]).name for entry in commands
            if "/components/Communication/src/" in entry["file"]
        }
        assert sources == {"uart_buffer.c", "data.c"}, f"Wrong Communication sources: {sources}"
        assert config["IDF_TARGET"] == "esp32s3", "Wrong target"
        assert bool(config.get("LCD_TEST_MODE", False)) == args.no_lcd, "Wrong LCD mode"
        assert config.get("ESP_CONSOLE_USB_SERIAL_JTAG"), "Primary console is not native USB"
        assert config.get("ESP_CONSOLE_SECONDARY_NONE"), "Console duplication still enabled"
        assert not config.get("ESP_CONSOLE_UART", False), "UART console still enabled"
        assert not config.get("BOOTLOADER_APP_ROLLBACK", False), "Boot rollback policy changed"

        nm = shutil.which("xtensa-esp32s3-elf-nm") or shutil.which("xtensa-esp-elf-nm")
        assert nm, "Activate ESP-IDF before running this check"
        archive = build / "esp-idf/Communication/libCommunication.a"
        output = subprocess.check_output([nm, "-g", "--defined-only", str(archive)], text=True)
        symbols = Counter(
            parts[-1] for line in output.splitlines()
            if len(parts := line.split()) == 3 and parts[1] == "T"
        )
        final = {"RX_RING_BUFFER_Init", "pipeline_init", "pipeline_start", "pipeline_stop",
                 "uart_Ring_Buffer_task", "lcd_prediction_task"}
        assert all(symbols[name] == 1 for name in final), f"Missing/duplicate globals: {symbols}"
        assert not any(symbols[name] for name in ("uart_init", "uart_read", "uart_write", "uart_rx_task")), \
            f"Legacy UART symbols remain: {symbols}"
    except (AssertionError, OSError, KeyError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"FAIL: {error}\n")

    print("PASS: binary pipeline sources, ESP32-S3/config, no legacy UART symbols")
    print("Build metadata/object check only; no boot, physical console or UART validation.")


if __name__ == "__main__":
    main()
