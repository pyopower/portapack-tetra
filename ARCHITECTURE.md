# Architecture

**English** · [Español](ARQUITECTURA.md)

## Hardware

HackRF One (LPC4320) + PortaPack H2/H2+:
- **M4** (204 MHz, single precision FPU): baseband, images `PTDV` (network mode), `PTDM` (direct mode receiver)
  and `PTDT` (direct mode transmitter).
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
| `common/tetra_demod.hpp` | I/Q at 48 kHz → NCO → RRC 0.35 → Gardner clock recovery → π/4-DQPSK differential detection → soft dibits (each bit with how sure it is). Decision-directed AFC and frequency steps when no training sequences show up. No heap, no libm. |
| `common/tetra_voice.hpp` | Bursts and training sequences, BSCH (TN/FN/MN and cell), AACH, TCH/S traffic channels and frame stealing. |
| `common/tetra_speech.hpp` | Speech channel decoder (deinterleaving, Viterbi, CRC), soft Viterbi; the same results as the ETSI reference code on clean frames. |
| `common/tetra_mac.hpp` | Signalling: SCH/F, SCH/HD, STCH → MAC-RESOURCE → LLC/MLE/CMCE (D-SETUP, D-CONNECT, D-TX-GRANTED, D-RELEASE…), SYSINFO, neighbours (D-NWRK-BROADCAST), SDS and LIP positions. Usage marker → GSSI to filter by talkgroup. |
| `common/tetra_dual.hpp` | Control and voice at once: one receiver alternates by timeslot between the call's carrier and the control one (TN1). |
| `common/tetra_tone.hpp` | Speaker equalisation, automatic level per talker and limiter. |
| `common/tetra_nettime.hpp` | Network time (D-NWRK-BROADCAST) → local date and time (used by the M0). |
| `baseband/proc_tetra_dv.cpp` | Ties it together: baseband thread (demodulator, BSCH) and voice thread (signalling, channel decoding, mbelib-neo ACELP, interpolation to 24 kHz). Publishes its state in `common/tetra_status.hpp`. |

Encrypted calls are detected and shown with a padlock; without the user's key they are not played.

### Direct mode (DMO, EN 300 396)

| File | What it does |
|---|---|
| `common/tetra_burst_demod.hpp` | Burst demodulator: DMO bursts come and go, so instead of a continuous clock loop each burst is found by its training sequence (sync bursts first, then a slot grid), with timing and carrier offset estimated on the burst itself (fourth power of the differential symbols). |
| `common/tetra_dmo.hpp` | DMO layer 2/3 receiver: DMAC-SYNC, DMAC-DATA, fragments, DM-SETUP / OCCUPIED / TX-CEASED / RELEASE / RESERVED / INFO, DM-SDS; direct, repeater and gateway links; traffic slots for the speech decoder. Same events as libtetra's DMO receiver on its test signals. |
| `baseband/proc_tetra_dmo.cpp` | Image `PTDM`: channel filters → sample FIFO → DMO thread (burst demodulator + layer 2) → voice thread (as in the network mode). Spectrum mode for the band scan. |
| `common/tetra_dmo_tx.hpp` | Transmitter layer 2 and channel coding: DM-SDS UDATA (text or status) in DMAC-SYNC + DMAC-FRAG/END, CRC-16, rate 2/3 convolutional code, interleaving, scrambling. |
| `common/tetra_dmo_mod.hpp`, `baseband/proc_tetra_dmotx.cpp` | Image `PTDT`: π/4-DQPSK, RRC 0.35, 2.304 MS/s, fs/4 above the LO (the LO leakage stays out of the channel). The M0 writes the slots to send into its queue. |

## User interface (M0)

`application/tetra_dv/ui_tetra_dv.cpp` (texts in Spanish):
- Cards for cell, signal (level and quality), call (talkgroup, name, timeslot, duration, talker, voice level),
  active talkgroups and history.
- **Buscar** (search): FFT power sweep over the chosen band and BSCH on the strongest carriers. Jumps to the main
  carrier announced by SYSINFO, reselects a neighbour when the cell gets weak and follows channel assignments
  (trunk following).
- **Grupos** (talkgroups): filter of up to 32 talkgroups, in pages.
- **Info**: cell, encryption, neighbours, channel, SDS, private calls and LIP positions; map with Mayhem's GeoMap.
- **Ajustes** (settings): gains, band, private calls, volume; **DMO** switches to the direct mode screen (call,
  events, band / memory scan, MEM+, TX of short data on 430-440 MHz only).

## Files on the SD card

| Path | Contents |
|---|---|
| `SETTINGS/tetra_dv.ini` | Frequency, gains, volume, chosen and seen talkgroups, cell history, map zoom. |
| `/TETRA/grupos.txt` | Talkgroup names, `GSSI=name` per line. |
| `/TETRA/celulas.txt` | Names per location area, `LA=name` per line. |
| `/TETRA/sds.txt`, `posiciones.txt`, `privadas.txt` | Log of SDS, LIP positions and private calls (rotated to `.old`). |
| `/TETRA/viaje.txt` | Log of signal, cells and calls. |
| `/TETRA/claves.txt` | The user's TEA keys. |
| `/OSM/z/x/y.bmp` | Map tiles (16-bit BMP), generated with `tools/render_tiles.py` from OpenStreetMap data (Geofabrik). |

## Tools

- `tools/ppsd.py`: Mayhem's USB console (`get`, `put`, commands). Upload in 64 B chunks and do not touch the SD card
  from the device while writing over USB.
- `tools/dbg_read.py`, `tetra_status_find.py`, `tetra_status_log.py`: read counters and the M4 state over the console.
- `tools/check_m4_images.py`: checks that the M4 images fit once unpacked (called by the build).
- `tools/tetra_tables.py`: puts ETSI's speech tables into the firmware's room (`application/tetra_dv/tetra_tables_room.hpp`);
  `webflasher/tables.js` does the same in the browser. The M0 copies them to the M4's RAM at start.
- `tools/tetra/pi4dqpsk_file.py` and `tools/tetra-kit/`: demodulate HackRF captures with the tetra-kit chain, and a
  frame stealing patch for tetra-kit and TetraLab.
- `tetra-host/`: validation on a PC with captures (HackRF I/Q or tetra-kit bits).

## Compiler

Mayhem requires Arm GNU Toolchain 9-2019-q4-major; newer GCC versions do not link it.
