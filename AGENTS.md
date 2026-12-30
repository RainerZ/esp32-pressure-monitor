# ESP32 Pressure Monitor — agent guidance

## Context to load

- `README.md` for hardware, configuration, build and A2L generation.
- `xcplite/VERSION` for the vendored XCPlite snapshot in use.
- `platformio.ini` and the two extra scripts are the authoritative build
  configuration. There is no CMake build in this project.

## Invariants

- Build with `pio run` from the project root.
- Propose a commit message but let the user commit and push upstream
- Ask before modifing the XCPlite and xcp-lite repositories
- Keep the XCPlite `rtos` configuration: `_FREE_RTOS`,
  `XCPLITE_CONFIGURATION=rtos`, `XCPLIB_CFG_OVERRIDE="xcplib_rtos_cfg.h"`.
- Never edit files under `xcplite/` by hand. They are a snapshot; change them
  upstream and re-run `scripts/update_xcplite.sh`.
- Keep `XCPLITE_SOURCES` in `extra_script.py` in sync with the manifest in
  `scripts/update_xcplite.sh`.
- The manifest is minimal: all 22 files in it are opened by the compiler on a
  real build, verified against the dependency data. After an upstream bump, re-derive the set from the dependency files
  rather than guessing:

  ```bash
  cat .pio/build/*/**/*.d | tr ' \\' '\n\n' \
    | grep -o "xcplite/\(inc\|src\)/[A-Za-z0-9_.]*" | sed 's|^xcplite/||' | sort -u
  ```

  Compare against `find xcplite/inc xcplite/src -type f`. Anything vendored but
  not listed is dead weight; a missing file breaks the build immediately.
- `xcp_cals`, `xcp_evts`, `xcp_epk` and `xcp_meta` carry the metadata for offline
  A2L generation. Keep them in flash and retained by the linker. `xcpclient`
  locates `xcp_epk` and `xcp_meta` by ELF section name, but `xcp_cals` and
  `xcp_evts` are merged into `.flash.rodata` and are found only through the
  `__start_*` / `__stop_*` boundary symbols. Dropping those symbols breaks event
  ID derivation and therefore A2L generation.
- `platform` is pinned in `platformio.ini` because `extra_linker_script.py`
  patches that release's ESP-IDF `sections.ld`, whose layout differs between
  releases. After changing the version, re-check the markers and boot the board.
- ESP-IDF requires `.flash.appdesc`, `.flash.rodata` and `.eh_frame` to be
  adjacent, so `xcp_epk` and `xcp_meta` follow `.flash.tdata`. All of these must
  be exactly contiguous and precede `.flash.rodata_noload`, so the image has a
  single DROM segment. A gap makes the bootloader map only the last
  segment and the board resets on every boot. `extra_linker_script.py` pads the
  named sections and asserts contiguity after linking. Do not remove either.
- Never commit `src/wlan.h` or credentials in build flags.

## Verification

After changing build flags, source selection or linker behaviour:

1. `pio run`, confirm `firmware.elf` and `firmware.bin` are produced.
2. Regenerate the A2L with `xcpclient` and confirm both DAQ events and the
   `parameters` segment appear.



