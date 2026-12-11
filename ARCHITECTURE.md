# Architecture

**English** · [Español](ARQUITECTURA.md)

## Hardware

HackRF One (LPC4320) + PortaPack H2/H2+:
- **M4** (204 MHz, single precision FPU): baseband, image `PTDV`.
- **M0**: user interface (screen, touch, SD card, settings).
- No internal flash: 1 MB firmware in the SPIFI. The hardware layer (ChibiOS, LCD, touch, audio codec, SD card,
  radio, M4 image loading, M0↔M4 messages) is [Mayhem](https://github.com/portapack-mayhem/mayhem-firmware)'s,
  with the patches in `firmware-dv/patches/`.

## Dedicated firmware (`-DTETRA_FIRMWARE=ON`)

- Boots straight into TETRA. The menu only has TETRA, *Utilities* (SD over USB, File Manager, Debug,
  Flash Utility) and *Settings*.
- Boot marker `/TETRA/arranque.flag`: if the app fails three boots in a row, the next one stays in the menu, so
  another firmware can be flashed without a PC.
- The wheel sets the volume also with the screen off. The screen turns on when there is a call.

## Baseband (M4)

| File | What it does |
|---|---|
| `common/tetra_demod.hpp` | I/Q at 48 kHz → NCO → RRC 0.35 → Gardner clock recovery → π/4-DQPSK differential detection → dibits. Decision-directed AFC and frequency steps when no training sequences show up. No heap, no libm. |
| `common/tetra_voice.hpp` | Bursts and training sequences, BSCH (TN/FN/MN and cell), AACH, TCH/S traffic channels and frame stealing. |
| `common/tetra_speech.hpp` | Speech channel decoder (deinterleaving, Viterbi, CRC), with the same results as the ETSI reference code. |
| `common/tetra_mac.hpp` | Signalling: SCH/F, SCH/HD, STCH → MAC-RESOURCE → LLC/MLE/CMCE (D-SETUP, D-CONNECT, D-TX-GRANTED, D-RELEASE…), SYSINFO, neighbours (D-NWRK-BROADCAST), SDS and LIP positions. Usage marker → GSSI to filter by talkgroup. |
| `baseband/proc_tetra_dv.cpp` | Ties it together: baseband thread (demodulator, BSCH) and voice thread (signalling, channel decoding, mbelib-neo ACELP, interpolation to 24 kHz). Publishes its state in `common/tetra_status.hpp`. |

Encrypted calls are detected and not played.

## User interface (M0)

`application/tetra_dv/ui_tetra_dv.cpp` (texts in Spanish):
- Cards for cell, signal (level and quality), call (talkgroup, name, timeslot, duration, talker, voice level),
  active talkgroups and history.
- **Buscar** (search): FFT power sweep over the chosen band and BSCH on the strongest carriers. Jumps to the main
  carrier announced by SYSINFO, reselects a neighbour when the cell gets weak and follows channel assignments
  (trunk following).
- **Grupos** (talkgroups): filter of up to 32 talkgroups, in pages.
- **Info**: cell, encryption, neighbours, channel, SDS, private calls and LIP positions; map with Mayhem's GeoMap.
- **Ajustes** (settings): gains, band, private calls, volume.

## Files on the SD card

| Path | Contents |
|---|---|
| `SETTINGS/tetra_dv.ini` | Frequency, gains, volume, chosen and seen talkgroups, cell history, map zoom. |
| `/TETRA/grupos.txt` | Talkgroup names, `GSSI=name` per line. |
| `/TETRA/celulas.txt` | Names per location area, `LA=name` per line. |
| `/TETRA/sds.txt`, `posiciones.txt`, `privadas.txt` | Log of SDS, LIP positions and private calls (rotated to `.old`). |
| `/OSM/z/x/y.bmp` | Map tiles (16-bit BMP), generated with `tools/render_tiles.py` from OpenStreetMap data (Geofabrik). |

## Tools

- `tools/ppsd.py`: Mayhem's USB console (`get`, `put`, commands). Upload in 64 B chunks and do not touch the SD card
  from the device while writing over USB.
- `tools/dbg_read.py`, `tetra_status_find.py`, `tetra_status_log.py`: read counters and the M4 state over the console.
- `tools/tetra_lsp_bin.py`: generates the ACELP LSP tables from mbelib-neo.
- `tools/tetra/pi4dqpsk_file.py` and `tools/tetra-kit/`: demodulate HackRF captures with the tetra-kit chain, and a
  frame stealing patch for tetra-kit and TetraLab.
- `tetra-host/`: validation on a PC with captures (HackRF I/Q or tetra-kit bits).

## Compiler

Mayhem requires Arm GNU Toolchain 9-2019-q4-major; newer GCC versions do not link it.
