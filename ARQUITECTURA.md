# Arquitectura

[English](ARCHITECTURE.md) · **Español**

## Hardware

HackRF One (LPC4320) + PortaPack H2/H2+:
- **M4** (204 MHz, FPU de precisión simple): banda base, imágenes `PTDV` (modo red), `PTDM` (receptor de modo
  directo) y `PTDT` (transmisor de modo directo).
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
| `common/tetra_demod.hpp` | I/Q a 48 kHz → NCO → RRC 0,35 → recuperación de reloj de Gardner → detección diferencial π/4-DQPSK → dibits blandos (cada bit con lo seguro que es). AFC por decisiones y saltos de frecuencia si no aparecen secuencias de entrenamiento. Sin heap ni libm. |
| `common/tetra_voice.hpp` | Ráfagas y entrenamientos, BSCH (TN/FN/MN y célula), AACH, canales de tráfico TCH/S y robo de trama. |
| `common/tetra_speech.hpp` | Decodificador de canal de voz (desentrelazado, Viterbi, CRC), Viterbi con decisión blanda; mismos resultados que el código de referencia de ETSI en tramas limpias. |
| `common/tetra_mac.hpp` | Señalización: SCH/F, SCH/HD, STCH → MAC-RESOURCE → LLC/MLE/CMCE (D-SETUP, D-CONNECT, D-TX-GRANTED, D-RELEASE…), SYSINFO, vecinas (D-NWRK-BROADCAST), SDS y posiciones LIP. Marcador de uso → GSSI para filtrar por grupo. |
| `common/tetra_dual.hpp` | Control y voz a la vez: un receptor alterna por ranura entre la portadora de la llamada y la de control (TN1). |
| `common/tetra_tone.hpp` | Ecualización para el altavoz, nivel automático por interlocutor y limitador. |
| `common/tetra_nettime.hpp` | Hora de la red (D-NWRK-BROADCAST) → fecha y hora local (la usa el M0). |
| `baseband/proc_tetra_dv.cpp` | Une lo anterior: hilo de banda base (demodulador, BSCH) y hilo de voz (señalización, decodificación de canal, ACELP de mbelib-neo, interpolación a 24 kHz). Publica el estado en `common/tetra_status.hpp`. |

Las llamadas cifradas se detectan y se señalan con un candado; sin la clave del usuario no se reproducen.

### Modo directo (DMO, EN 300 396)

| Fichero | Qué hace |
|---|---|
| `common/tetra_burst_demod.hpp` | Demodulador por ráfagas: en DMO las ráfagas van y vienen, así que en vez de un lazo de reloj continuo cada ráfaga se busca por su secuencia de entrenamiento (primero las de sincronismo, luego una rejilla de slots), con temporización y desviación de portadora estimadas sobre la propia ráfaga (cuarta potencia de los símbolos diferenciales). |
| `common/tetra_dmo.hpp` | Capa 2/3 DMO: DMAC-SYNC, DMAC-DATA, fragmentos, DM-SETUP / OCCUPIED / TX-CEASED / RELEASE / RESERVED / INFO, DM-SDS; enlaces directos, por repetidor y por pasarela; slots de tráfico para el decodificador de voz. Mismos eventos que el receptor DMO de libtetra con sus señales de prueba. |
| `baseband/proc_tetra_dmo.cpp` | Imagen `PTDM`: filtros de canal → FIFO de muestras → hilo DMO (demodulador por ráfagas + capa 2) → hilo de voz (como en modo red). Modo espectro para el scan por banda. |
| `common/tetra_dmo_tx.hpp` | Capa 2 y codificación de canal del transmisor: DM-SDS UDATA (texto o estado) en DMAC-SYNC + DMAC-FRAG/END, CRC-16, código convolucional 2/3, entrelazado, aleatorización. |
| `common/tetra_dmo_mod.hpp`, `baseband/proc_tetra_dmotx.cpp` | Imagen `PTDT`: π/4-DQPSK, RRC 0,35, 2,304 MS/s, fs/4 por encima del oscilador local (su fuga queda fuera del canal). El M0 escribe en su cola los slots a enviar. |

## Interfaz (M0)

`application/tetra_dv/ui_tetra_dv.cpp`:
- Tarjetas de célula, señal (nivel y calidad), llamada (grupo, nombre, timeslot, duración, quién habla, nivel de voz),
  grupos activos e historial.
- **Buscar**: barrido de potencia por FFT en la banda elegida y BSCH en las portadoras más fuertes. Salta a la portadora
  principal que anuncia SYSINFO, reselecciona a una vecina si la célula se debilita y sigue las asignaciones de canal
  (seguimiento troncal).
- **Grupos**: filtro de hasta 32 grupos, por páginas.
- **Info**: célula, cifrado, vecinas, canal, SDS, llamadas privadas y posiciones LIP; mapa con el GeoMap de Mayhem.
- **Ajustes**: ganancias, banda, privadas, volumen; **DMO** pasa a la pantalla de modo directo (llamada, eventos,
  scan por banda o memorias, MEM+, TX de mensajes cortos solo en 430-440 MHz).

## Ficheros en la SD

| Ruta | Contenido |
|---|---|
| `SETTINGS/tetra_dv.ini` | Frecuencia, ganancias, volumen, grupos elegidos y vistos, historial de células, zoom del mapa. |
| `/TETRA/grupos.txt` | Nombres de grupo, `GSSI=nombre` por línea. |
| `/TETRA/celulas.txt` | Nombres por zona de localización, `LA=nombre` por línea. |
| `/TETRA/sds.txt`, `posiciones.txt`, `privadas.txt` | Registro de SDS, posiciones LIP y llamadas privadas (rotan a `.old`). |
| `/TETRA/viaje.txt` | Registro de señal, células y llamadas. |
| `/TETRA/claves.txt` | Claves TEA del usuario. |
| `/OSM/z/x/y.bmp` | Teselas del mapa (BMP de 16 bits), generadas con `tools/render_tiles.py` desde datos de OpenStreetMap (Geofabrik). |

## Herramientas

- `tools/ppsd.py`: consola USB de Mayhem (`get`, `put`, órdenes). Subir en trozos de 64 B y no tocar la SD desde el
  aparato mientras se escribe por USB.
- `tools/dbg_read.py`, `tetra_status_find.py`, `tetra_status_log.py`: leer contadores y el estado del M4 por la consola.
- `tools/check_m4_images.py`: comprueba que las imágenes del M4 caben al descomprimirse (lo llama la compilación).
- `tools/tetra_tables.py`: pone las tablas de voz de ETSI en el hueco del firmware (`application/tetra_dv/tetra_tables_room.hpp`);
  `webflasher/tables.js` hace lo mismo en el navegador. El M0 las copia a la RAM del M4 al arrancar.
- `tools/tetra/pi4dqpsk_file.py` y `tools/tetra-kit/`: demodular capturas del HackRF con la cadena de tetra-kit y
  parche de robo de trama para tetra-kit y TetraLab.
- `tetra-host/`: validación en el ordenador con capturas (I/Q del HackRF o bits de tetra-kit).

## Compilador

Mayhem exige el Arm GNU Toolchain 9-2019-q4-major; con versiones más nuevas de GCC no enlaza.
