# portapack-tetra

**English** · [Español](README.es.md) · Web flasher: https://pyopower.github.io/portapack-tetra/

Custom firmware for **HackRF One + PortaPack H2/H2+** dedicated to **TETRA**: listen to clear (unencrypted) calls
from the touch screen, with cell search, trunk following, talkgroups, private calls, SDS and LIP positions on a map.

## Legal notice

This project is for **research and learning** about the TETRA standard.

- Listening to communications not addressed to you, or disclosing or making use of their content, **may be a crime**
  depending on your country (in Spain, for example, secrecy of communications and article 197 of the Criminal Code).
  Check the law of your country before using it: **you alone are responsible for how you use it**.
- Receive only. **It does not decrypt**: encrypted calls (TEA) are detected and not played.
- Do not disclose what you hear or the positions of terminals, and do not use it to interfere with any service.
- Provided as is, without warranty of any kind (see [LICENSE](LICENSE)). Flashing a custom firmware to the HackRF
  is at your own risk; keep a copy of the one you have first.
- Not affiliated with ETSI, with TETRA equipment manufacturers or with any network operator.

## Receive chain

Own π/4-DQPSK demodulator → bursts, BSCH, AACH and MAC signalling → TCH/S voice → channel decoder (identical to
ETSI) → mbelib-neo ACELP → speaker. Everything runs on the HackRF (M4 for baseband, M0 for the user interface), on
top of Mayhem's hardware layer. More detail in [ARCHITECTURE.md](ARCHITECTURE.md).

The user interface of the firmware is in Spanish.

## Layout

| Path | What it is |
|---|---|
| `firmware-dv/` | Own code: Tetra DV app (`application/tetra_dv`), baseband processor (`baseband/proc_tetra_dv.cpp`), TETRA decoders (`common/tetra_*.hpp`), patches to Mayhem (`patches/`) and SD card files (`sdcard/`). |
| `tetra-host/` | The same decoders built on a PC to validate them against captures (`make`). |
| `tools/` | Build (`fw_build_tetra.sh`), the device's USB console (`ppsd.py`), debugging and map tiles (`render_tiles.py`). |
| `webflasher/` | Page to flash the firmware from Chrome/Edge (Web Serial), published at https://pyopower.github.io/portapack-tetra/. |
| `mayhem/`, `mbelib-neo/` | Submodules pinned to one version: hardware layer and ACELP vocoder. |

## Build

```bash
git clone --recurse-submodules https://github.com/pyopower/portapack-tetra.git
# the official compiler Mayhem requires (Arm GNU Toolchain 9-2019-q4-major) unpacked in toolchain/, and lz4
firmware-dv/setup.sh                        # applies the Mayhem patches and generates the ACELP tables (once)
tools/fw_build_tetra.sh                     # → mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin
```

It is flashed like any Mayhem firmware: copy the `.bin` to `/FIRMWARE` on the SD card and open
*Utilities → Flash Utility*, or use the [web flasher](https://pyopower.github.io/portapack-tetra/) (experimental).
To go back, do the same with a Mayhem `.bin`.

GitHub Actions builds it on every push (the `.bin` is in the run's artifacts). Pushing a tag `v*` also creates the
release and publishes the version in the web flasher.

## Tests on a PC

`tetra-host/` builds `tetra_iq` (I/Q → bits) and `tetra_sig_host` (signalling) with no dependencies. To compare the
voice against the ETSI reference (`speech_cmp`, `tetra_voice_host`) download its code first with
`tools/get_etsi_codec.sh`: it is copyright ETSI and is not included in this repository.

## License

GPL-3.0-or-later (it uses mbelib-neo, which is GPL-3.0-or-later; Mayhem is GPL-2.0-or-later).

The ACELP tables (LSP and gain codebooks) are ETSI EN 300 395-2 data, copyright ETSI, and are not covered by the
GPL. This repository does not include them: `firmware-dv/setup.sh` generates them from the mbelib-neo submodule (see
its `LICENSES/LicenseRef-ETSI-EN-300-395-2-data.txt`). A compiled firmware does contain them.

Map tiles generated with `tools/render_tiles.py` come from OpenStreetMap data (© OpenStreetMap contributors, ODbL).
