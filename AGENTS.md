# AGENTS.md

## What this repo is

- ESP-IDF v6.1.1 firmware for ESP32-C3 + Python PC client.
- GPS 1PPS/NMEA is the **only** time source; the system does not use NTP.
- Firmware entrypoint: `main/main.c`. PC entrypoint: `pc/gps_timesync.py`.
- Read `README.md`, `SPEC.md`, and `pc/README.md` before changing timing,
  protocol, or Windows deployment behavior.

## Commands

```bash
# Firmware
. ~/.espressif/tools/activate_idf_v6.1.1.sh
idf.py set-target esp32c3     # first build only; sdkconfig is generated/ignored
idf.py build
idf.py -p /dev/ttyACM0 flash

# PC tests (ESP-IDF venv has pyserial)
PY=~/.espressif/tools/python/v6.1.1/venv/bin/python
$PY pc/test_time_protocol.py
$PY pc/test_serial_link.py

# Windows offline bundle; output dist/ is gitignored
$PY pc/build_bundle.py
```

Host tests (pure logic, no board). Current baseline: **161 PASS**:

```bash
set -e
run() { gcc -std=c11 -Wall -Wextra -Werror -Imain "$@" -o /tmp/t && /tmp/t; }
run test/nmea_host_test.c main/nmea.c
run test/nmea_time_host_test.c main/nmea_time.c main/nmea.c
run test/time_anchor_host_test.c main/time_anchor.c
run test/fix_gate_host_test.c main/fix_gate.c
run test/usb_protocol_host_test.c main/usb_protocol.c
```

PC tests: **44 PASS** total. There is no CI; run tests manually.

## Firmware gotchas

- `APP_ENABLE_LOGS=0` in `main/app_config.h` is intentional. Enabling logs injects
  text into the USB binary stream and breaks timing measurements. With logs off,
  `idf.py monitor` only shows ROM/bootloader text.
- Do **not** use `cat /dev/ttyACM0`; it drops data. Use pyserial or the PC client.
- If opening/flashing `/dev/ttyACM0` fails with EACCES while `test -w` passes, suspect
  the agent sandbox, not Linux permissions. Retry with full access; `sudo` is unavailable.
- PC writes to `/dev/ttyACM0` go to the ESP32 USB-CDC, **not** the GPS UART.
  GPS configuration can only be sent by firmware.
- `sdkconfig` is generated and ignored. Edit `sdkconfig.defaults` and
  `main/app_config.h` instead. Pins/baud are in `main/app_config.h`.
- `GPS_DIAG_SATELLITES=0` is production. Setting 1 rewrites GPS output to add
  GGA/GSV; do not use it for timing validation.
- GPS module has **no real non-volatile storage**. Config lives in the backup
  domain; a 3-second power cycle is not a factory reset. Use `$PCAS10,3` for a
  real reset. Firmware must keep both the 115200 fast path and the 9600 fallback.
- `$PCAS01,5` (baud switch) must be sent **last**; later commands go nowhere.
- NMEA talker is `GN` in practice. The parser must accept any 2-character talker,
  not just `GP`.
- PPS is GPIO3, **rising edge**, high-active, 100ms pulse. The falling edge is
  100ms late and must never be used as the second boundary.
- ZDA is trusted only if `RMC,A` was seen within the last 2 seconds; `RMC,V`
  closes the gate immediately. Unfixed modules still emit plausible RTC-based ZDA.
- State thresholds: `0x01` = >10 unbound PPS or PPS silence >2s; `0x02` = >100
  unbound PPS or silence >10s; `0x03` = never locked. `0x03` returns `T2=T3=0`.
  ESP32 reset with GPS powered/locked goes `0x03 -> 0x00` in ~1.75s.

## PC / Windows gotchas

- `Offset = [(T2-T1_wall)+(T3-T4_wall)]/2`. Positive means ESP32/GPS is ahead of
  the PC; the PC should set its clock to `host_now + Offset`.
- `Delay` uses `time.perf_counter()`; `Offset` uses `time.time()`.
- `SetSystemTime` takes **UTC** `SYSTEMTIME`, not local time. It requires
  `SE_SYSTEMTIME_NAME`; the service runs as LocalSystem.
- On Linux only `--dry-run` is valid. Real `--once` on Windows changes the clock.
- Opening the serial port can reset/re-enumerate the ESP32. The first request
  often times out, then several `0x03` samples appear; this is normal.
- Discover the port by VID:PID `303A:1001`; do not hardcode COM numbers.
- Windows bundle must use **Python 3.13+**. Python <=3.12 has ~15.6ms
  `time.time()` resolution on Windows, which corrupts `Offset`. The bundle pins
  3.13.12.
- Embeddable Python's `python313._pth` enables isolated mode: it **ignores
  `PYTHONPATH`** and does not add the script directory. `build_bundle.py` adds
  `..\app`; `gps_timesync.py` also inserts its own directory. Keep app modules in
  `app/` or update both mechanisms.
- Do not run the foreground client and the NSSM service at the same time; they
  fight over the serial port.
- `--serve-ntp` uses w32time as the NTP server and toggles firewall rules. It
  sets w32time `Type=NoSync`, requires admin/LocalSystem, and cannot be combined
  with `--dry-run` or `install_service.ps1 -DisableW32Time`. It starts with UDP
  123 blocked, only opens after a valid `0x00` round, and re-blocks on graceful
  exit. Uninstall does not remove the firewall rules or restore w32time. NTP
  serving itself is not yet verified on Windows hardware.
- Unverified on real hardware: NSSM service mode, NTP server mode, physical
  `0x01/0x02` PPS disconnect, 9600 slow configuration path, Windows COM
  re-enumeration. Do not describe these as proven.

## Repo hygiene

- Ignored/generated: `build/`, `sdkconfig`, `dist/`, `pc/logs/`, `__pycache__/`.
- `SPEC.md` is the normative spec; `README.md` is the overview; `pc/README.md`
  holds PC/deployment details. If they disagree with code, verify against
  `main/time_anchor.c`, `main/usb_protocol.c`, and the host tests.
