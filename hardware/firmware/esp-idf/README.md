# ESP-IDF Firmware

Place the ESP-IDF microcontroller firmware project here.

Recommended tracked files once the firmware starts:

- `CMakeLists.txt`
- `main/`
- `components/`
- `sdkconfig.defaults`
- `partitions.csv`
- firmware-specific `README.md`

Generated files such as `build/`, `managed_components/`, `.bin`, `.elf`, and `.map` outputs are ignored by the root `.gitignore`.

```bash
. $HOME/esp/esp-idf/export.sh
```

## Testing without an LCD

The normal build uses the real I2C LCD driver. For board testing without the
screen, use the isolated test configuration below. It selects a compatible
`lcd_*` backend that writes display text to the native USB Serial/JTAG console;
application code and the default LCD build are unchanged.

```bash
idf.py -B /tmp/fault-no-lcd-build \
    -D SDKCONFIG=/tmp/fault-no-lcd-sdkconfig \
    -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;tools/sdkconfig.no-lcd-test' \
    -D IDF_TARGET=esp32s3 build

python3 tools/check_s0_build.py \
    --build-dir /tmp/fault-no-lcd-build \
    --no-lcd
```

Monitor the native USB Serial/JTAG port. The LCD rows appear as `lcd_stub`
log messages. Do not use this configuration to validate physical LCD wiring.
