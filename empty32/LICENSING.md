# Licensing

## EMPTY-32 Firmware, Synth Engine, and Sound Banks — GPL-2.0

All EMPTY-32 source code (`src/`, `tables/`, `firmware/fm1/`, `tools/`, `Makefile`) and compiled sound banks (`assets/bank/bank_qx.bin`, `assets/bank/gm_hybrid.bin`) are licensed under the **GNU General Public License, Version 2** (`GPL-2.0-only`). See [LICENSE](LICENSE) for the full license text.

Copyright (C) 2026 Mike Saarna (RevEng at AtariAge).

## Third-Party Components

### felucca-bsp — MPL-2.0

The FM-1 hardware board support package under `third_party/felucca-bsp/` is from [felucca-bsp](https://github.com/hugelton/felucca-bsp) by Leo Kuroshita (@kurogedelic, Hügelton Instruments), Charles Vestal, Kerem Kilic (Ellic Studio), and Adrien Tibi (Recursive Field Instruments), licensed under the **Mozilla Public License 2.0** (`MPL-2.0`).

Because `felucca-bsp` carries no "Incompatible With Secondary Licenses" notice, it is combined with this GPL-2.0 firmware in accordance with MPL-2.0 Section 3.3. See `third_party/felucca-bsp/LICENSE`, `third_party/felucca-bsp/LICENSING.md`, and `third_party/felucca-bsp/NOTICE` for full details and contributor attribution.

### JieLi AC79 SDK — Apache-2.0 (fetched at build time)

No JieLi SDK files are stored in this repository. When building an installable `.fwsc` package, `pack_fwsc.py` incorporates three pinned binary files (`uboot.boot`, `cfg_tool.bin`, and `cfg/eq_cfg_hw.bin`) from the [JieLi AC79 AIoT SDK](https://github.com/Jieli-Tech/fw-AC79_AIoT_SDK) (`AC79NN_SDK_V1.2.1_2023-12-13`, Apache License 2.0).

`package_fwsc.sh` copies `LICENSE-Apache-2.0.txt` into `firmware/fm1/build/release/` alongside `empty32.fwsc`. Always include `LICENSE-Apache-2.0.txt` when redistributing built `.fwsc` packages.

### GeneralUser GS

Select acoustic instrument and percussion waves in the compiled sound bank are derived from **GeneralUser GS** by S. Christian Collins, alongside original synthesized waveforms. No Roland ROM data is included or required.

## Trademarks

Roland, MT-32, Sound Canvas, SC-55, and GS are trademarks of Roland Corporation. M-VAVE and FM-1 are trademarks of their respective owners. EMPTY-32 is an independent, clean-room community project and is not affiliated with or endorsed by Roland, M-VAVE, or JieLi.
