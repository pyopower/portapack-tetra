# Arquitectura

[English](ARCHITECTURE.md) · **Español**

## Hardware

HackRF One (LPC4320) + PortaPack H2/H2+:
- **M4** (204 MHz, FPU de precisión simple): banda base, imagen `PTDV`.
- **M0**: interfaz (pantalla, táctil, SD, ajustes).
- Sin flash interna: firmware de 1 MB en la SPIFI. La capa de hardware (ChibiOS, LCD, táctil, códec de audio, SD,
  radio, carga de imágenes del M4, mensajes M0↔M4) es la de [Mayhem](https://github.com/portapack-mayhem/mayhem-firmware),
  con los parches de `firmware-dv/patches/`.

## Firmware dedicado (`-DTETRA_FIRMWARE=ON`)

- Arranca directamente en TETRA. El menú solo tiene TETRA, *Utilities* (SD over USB, File Manager, Debug,
  Flash Utility) y *Settings*.
- Testigo `/TETRA/arranque.flag`: si la app falla tres arranques seguidos, el siguiente se queda en el menú, para
  poder volver a otro firmware sin ordenador.
- La rueda controla el volumen también con la pantalla apagada. La pantalla se enciende cuando hay llamada.

## Banda base (M4)

| Fichero | Qué hace |
|---|---|
| `common/tetra_demod.hpp` | I/Q a 48 kHz → NCO → RRC 0,35 → recuperación de reloj de Gardner → detección diferencial π/4-DQPSK → dibits. AFC por decisiones y saltos de frecuencia si no aparecen secuencias de entrenamiento. Sin heap ni libm. |
| `common/tetra_voice.hpp` | Ráfagas y entrenamientos, BSCH (TN/FN/MN y célula), AACH, canales de tráfico TCH/S y robo de trama. |
| `common/tetra_speech.hpp` | Decodificador de canal de voz (desentrelazado, Viterbi, CRC), con los mismos resultados que el código de referencia de ETSI. |
| `common/tetra_mac.hpp` | Señalización: SCH/F, SCH/HD, STCH → MAC-RESOURCE → LLC/MLE/CMCE (D-SETUP, D-CONNECT, D-TX-GRANTED, D-RELEASE…), SYSINFO, vecinas (D-NWRK-BROADCAST), SDS y posiciones LIP. Marcador de uso → GSSI para filtrar por grupo. |
| `baseband/proc_tetra_dv.cpp` | Une lo anterior: hilo de banda base (demodulador, BSCH) y hilo de voz (señalización, decodificación de canal, ACELP de mbelib-neo, interpolación a 24 kHz). Publica el estado en `common/tetra_status.hpp`. |

Las llamadas cifradas se detectan y no se reproducen.

## Interfaz (M0)

`application/tetra_dv/ui_tetra_dv.cpp`:
- Tarjetas de célula, señal (nivel y calidad), llamada (grupo, nombre, timeslot, duración, quién habla, nivel de voz),
  grupos activos e historial.
- **Buscar**: barrido de potencia por FFT en la banda elegida y BSCH en las portadoras más fuertes. Salta a la portadora
  principal que anuncia SYSINFO, reselecciona a una vecina si la célula se debilita y sigue las asignaciones de canal
  (seguimiento troncal).
- **Grupos**: filtro de hasta 32 grupos, por páginas.
- **Info**: célula, cifrado, vecinas, canal, SDS, llamadas privadas y posiciones LIP; mapa con el GeoMap de Mayhem.
- **Ajustes**: ganancias, banda, privadas, volumen.

## Ficheros en la SD

| Ruta | Contenido |
|---|---|
| `SETTINGS/tetra_dv.ini` | Frecuencia, ganancias, volumen, grupos elegidos y vistos, historial de células, zoom del mapa. |
| `/TETRA/grupos.txt` | Nombres de grupo, `GSSI=nombre` por línea. |
| `/TETRA/celulas.txt` | Nombres por zona de localización, `LA=nombre` por línea. |
| `/TETRA/sds.txt`, `posiciones.txt`, `privadas.txt` | Registro de SDS, posiciones LIP y llamadas privadas (rotan a `.old`). |
| `/OSM/z/x/y.bmp` | Teselas del mapa (BMP de 16 bits), generadas con `tools/render_tiles.py` desde datos de OpenStreetMap (Geofabrik). |

## Herramientas

- `tools/ppsd.py`: consola USB de Mayhem (`get`, `put`, órdenes). Subir en trozos de 64 B y no tocar la SD desde el
  aparato mientras se escribe por USB.
- `tools/dbg_read.py`, `tetra_status_find.py`, `tetra_status_log.py`: leer contadores y el estado del M4 por la consola.
- `tools/tetra_lsp_bin.py`: genera las tablas LSP del ACELP desde mbelib-neo.
- `tools/tetra/pi4dqpsk_file.py` y `tools/tetra-kit/`: demodular capturas del HackRF con la cadena de tetra-kit y
  parche de robo de trama para tetra-kit y TetraLab.
- `tetra-host/`: validación en el ordenador con capturas (I/Q del HackRF o bits de tetra-kit).

## Compilador

Mayhem exige el Arm GNU Toolchain 9-2019-q4-major; con versiones más nuevas de GCC no enlaza.
