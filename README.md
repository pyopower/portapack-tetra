# portapack-tetra

**English** · [Español](README.es.md) · Web flasher: https://pyopower.github.io/portapack-tetra/

Custom firmware for **HackRF One + PortaPack H2/H2+** dedicated to **TETRA**: listen to clear (unencrypted) calls
from the touch screen, with cell search, trunk following, talkgroups, private calls, SDS and LIP positions on a map.
Also **direct mode (DMO)**: calls between terminals without a network, with a band scan and memories, and a short
data transmitter for a lab.

## Legal notice

This project is for **research and learning** about the TETRA standard.

- Listening to communications not addressed to you, or disclosing or making use of their content, **may be a crime**
  depending on your country (in Spain, for example, secrecy of communications and article 197 of the Criminal Code).
  Check the law of your country before using it: **you alone are responsible for how you use it**.
- **Encryption**: it decrypts air interface encryption (TEA1, TEA2, TEA3) only **with a key you have** and put in
  yourself (Settings → Keys). It never searches for, recovers or guesses a key. Without a key, or with end-to-end
  encryption, encrypted calls are flagged on the screen and not played.
- **Transmitting**: only short data (SDS) in direct mode and **only between 430 and 440 MHz** (amateur band; the
  firmware refuses outside it). **Only for licensed amateur radio operators with their own callsign**, and only as
  far as the law of your country allows: **check it before transmitting**. The firmware asks you to accept this notice
  before the first transmission. Use low power, preferably by cable with an attenuator to the terminal, and never
  transmit on the emergency services' bands.
- Do not disclose what you hear or the positions of terminals, and do not use it to interfere with any service.
- Provided as is, without warranty of any kind (see [LICENSE](LICENSE)). Flashing a custom firmware to the HackRF
  is at your own risk; keep a copy of the one you have first.
- Not affiliated with ETSI, with TETRA equipment manufacturers or with any network operator.

## Receive chain

Own π/4-DQPSK demodulator → bursts, BSCH, AACH and MAC signalling → TCH/S voice → channel decoder (identical to
ETSI on clean signals) → mbelib-neo ACELP → speaker. The Viterbi decoders use soft decisions: how sure each bit is, not
only its value. Everything runs on the HackRF (M4 for baseband, M0 for the user interface), on
top of Mayhem's hardware layer. More detail in [ARCHITECTURE.md](ARCHITECTURE.md).

The user interface of the firmware is in Spanish.

## Cell search

**Settings → Search band** offers the TETRA downlink bands: 380-390 and 390-400 (emergency and civil), 410-430,
450-470, 915-921 (870-876 to hear terminals), 851-866 (Americas) and 350-380, or a range typed in. The search sweeps
the spectrum in 12.5 kHz steps, so it also finds carriers half a channel off the grid.

When the cell is lost, or is still heard but its signalling comes almost all with errors for 5 s, the neighbours
heard strongest are tried first, then the band is swept.

The cell is chosen by level **and quality**: a strong carrier that reads badly does not hold the receiver, and those
that fail when tried are left alone for 20 minutes. If the new cell turns out worse than the one left, it goes back after
8 s. **Ajustes → Cambiar celula** says when to change: if there is a better one (*si es mejor*), only when the cell is lost
(*si se pierde*) or never (*nunca*). This is meant for use in a vehicle. Cell changes, signal and calls
are logged in `/TETRA/viaje.txt` on the SD card (an activity log: delete it if you do not want it).

When a call goes on another carrier of the same cell, within some 1.6 MHz, the receiver keeps reading the control
channel too. If the network sends the time, the device's clock is set from it, in local time.

## Sound

Speech is equalised for the PortaPack's small speaker (less of the bass that makes it rattle, more midrange), with an
automatic level per talker and a limiter, so that people far from the microphone and right on it sound alike.

## Frequency calibration

The HackRF's crystal can be off by tens of kHz and drifts with temperature. On the main carrier the cell announces,
with a good signal and no call, it measures its own error with the AFC and corrects the HackRF's clock little by
little: every 30 s while off, every 5 minutes after. The correction is kept (Mayhem's own) and shown in
**INFO → CELULA**, next to the AFC. When the HackRF runs on an external 10 MHz reference (as some PortaPacks provide),
the correction has no effect; it is seldom needed then.

## TEA keys

**Settings → Keys** adds, changes and deletes keys: the network (MCC and MNC), the cipher (TEA1, TEA2 or TEA3) and
the network's static or common cipher key, 20 hex digits, typed with the on-screen keyboard. They are kept in
`/TETRA/claves.txt` on the SD card (one per line: `214 1 TEA2 0123456789ABCDEF0123`), which can also be written on a
PC. With the network's key the signalling (groups, private calls, allocations) and the voice are decrypted.
**INFO → SEGUR** says whether the key decrypts or is wrong.

## Screen

**Ajustes → Pantalla** turns the main screen to landscape for a stand (wheel on the right or on the left); touch and
D-pad turn with it, the other screens stay portrait. With **Encender en llamada** the screen comes on for a call and
also for a cell search or a change to a better cell. The wheel sets the volume from the start.

## Direct mode (DMO)

**Ajustes → DMO** switches the receiver to direct mode (EN 300 396): terminals talking without the network, directly
or through a DMO repeater or gateway. It shows the call (group or private, who talks, encrypted or not), plays clear
speech, and lists the events and short data (log in `/TETRA/dmo.txt`). **RED** goes back to the network mode.

- **SCAN** over a band: spectrum sweeps, each channel with a signal is listened to, and the scan stops on the first
  DMO call (network carriers and other signals are skipped for a while). DMO channels found go to the memories.
- **MEM+ / MEM-** keeps or removes the channel; the **memorias** scan goes through them.
- **TX**: sends a text or status SDS (own ISSI, destination, MCC/MNC: a terminal only listens to its own MNI).

Direct mode is tested with generated signals (libtetra) on a PC; **it still needs testing with real terminals**:
reports are welcome.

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
firmware-dv/setup.sh                        # applies the Mayhem patches (once)
tools/fw_build_tetra.sh                     # → mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin
```

It is flashed like any Mayhem firmware: copy the `.bin` to `/FIRMWARE` on the SD card and open
*Utilities → Flash Utility*, or use the [web flasher](https://pyopower.github.io/portapack-tetra/) (experimental).
To go back, do the same with a Mayhem `.bin`.

GitHub Actions builds it on every push (the `.bin` is in the run's artifacts). Pushing a tag `v*` also creates the
release and publishes the version in the web flasher.

## Voice tables

Voice needs the tables of ETSI's codec, which are **not in the firmware** nor in this repository: each user takes them
from [ETSI's free archive](https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.03_60/en_30039502v010303p0.zip). Without them everything else works and the screen says "Sin voz: faltan tablas".

- **With the web flasher**: download the `.zip` from the page's link and choose it; the tables are put into the firmware
  on your computer and the browser remembers them. It also gives the filled `.bin`, to flash it from the SD card.
- **With the script**: `tools/tetra_tables.py en_30039502v010303p0.zip --image firmware.bin -o with-voice.bin`

The filled firmware is for your own device: do not pass it on.

## Tests on a PC

`tetra-host/` builds `tetra_iq` (I/Q → bits), `tetra_sig_host` (signalling) and `tea_host` (TEA decryption of
signalling and voice with a test key) with no dependencies. To compare the
voice against the ETSI reference (`speech_cmp`, `tetra_voice_host`) download its code first with
`tools/get_etsi_codec.sh`: it is copyright ETSI and is not included in this repository.

Direct mode: `dmo_tx_test` (no dependencies) codes and modulates an SDS as the HackRF's transmitter does and writes it
at 48 kHz; `make dmo` builds `dmo_oracle` and `dmo_host`, which compare our DMO receiver with
[libtetra](https://github.com/sp5wwp/libtetra)'s (in `ref/libtetra`).

## License

GPL-3.0-or-later (it uses mbelib-neo, which is GPL-3.0-or-later; Mayhem is GPL-2.0-or-later). The TEA ciphers
(`firmware-dv/common/tetra_tea.c`, the same code as M17Forge's) come from Midnight Blue's
[TETRA_crypto](https://github.com/MidnightBlueLabs/TETRA_crypto), Apache-2.0.

The ACELP tables (LSP and gain codebooks) are ETSI EN 300 395-2 data, copyright ETSI, and are not covered by the
GPL. Neither this repository nor the published firmware includes them: each user puts them in (see "Voice tables").
The mbelib-neo submodule has its own in a file that is not built here.

Map tiles generated with `tools/render_tiles.py` come from OpenStreetMap data (© OpenStreetMap contributors, ODbL).
