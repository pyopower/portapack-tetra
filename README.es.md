# portapack-tetra

[English](README.md) · **Español** · Flasher web: https://pyopower.github.io/portapack-tetra/

Firmware propio para **HackRF One + PortaPack H2/H2+** dedicado a **TETRA**: escuchar llamadas en claro
desde la pantalla táctil, con búsqueda de células, seguimiento troncal, grupos, llamadas privadas,
SDS y posiciones LIP en mapa. También **modo directo (DMO)**: llamadas entre terminales sin red, con scan por banda
y memorias, y un transmisor de mensajes cortos para laboratorio.

## Aviso legal

Este proyecto es para **investigación y aprendizaje** sobre el estándar TETRA.

- Escuchar comunicaciones que no van dirigidas a ti, o difundir o aprovechar su contenido, **puede ser delito**
  según el país (en España, por ejemplo, el secreto de las comunicaciones y el artículo 197 del Código Penal).
  Infórmate de la ley de tu país antes de usarlo: **la responsabilidad del uso es solo tuya**.
- **No descifra**: las llamadas cifradas (TEA o de extremo a extremo) se señalan en pantalla y no se reproducen.
- **Transmisión**: solo mensajes cortos (SDS) en modo directo y **solo entre 430 y 440 MHz** (banda de
  radioaficionado; el firmware se niega fuera de ella). **Solo para radioaficionados con licencia en vigor e
  indicativo propio**, y dentro de lo que permita la ley de tu país: **consúltala antes de transmitir**. El firmware
  pide aceptar este aviso antes del primer envío. Usa poca potencia, mejor con cable y atenuador hacia el terminal,
  y nunca transmitas en las bandas de los servicios de emergencia.
- No difundas lo que oigas ni las posiciones de los terminales, y no lo uses para entorpecer a ningún servicio.
- Se ofrece tal cual, sin garantía de ningún tipo (ver [LICENSE](LICENSE)). Grabar un firmware propio en el
  HackRF lo haces bajo tu responsabilidad; guarda antes una copia del que tengas.
- Sin relación con ETSI, con los fabricantes de equipos TETRA ni con ningún operador de red.

## Cadena de recepción

Demodulador π/4-DQPSK propio → ráfagas, BSCH, AACH y señalización MAC → voz TCH/S → decodificador de canal
(idéntico a ETSI) → ACELP de mbelib-neo → altavoz. Todo corre en el HackRF (M4 para la banda base, M0 para la
interfaz), sobre la capa de hardware de Mayhem. Más detalle en [ARQUITECTURA.md](ARQUITECTURA.md).

## Pantalla

En **Ajustes → Pantalla** la pantalla principal se pone en horizontal para usar el aparato en un soporte (rueda a la
derecha o a la izquierda); el táctil y la cruceta giran con ella y el resto de pantallas siguen en vertical. Con
**Encender en llamada** la pantalla se enciende con una llamada y también al buscar célula o cambiar a otra mejor.
La rueda ajusta el volumen desde el arranque.

## Modo directo (DMO)

En **Ajustes → DMO** el receptor pasa al modo directo (EN 300 396): terminales que se hablan sin pasar por la red,
directamente o a través de un repetidor o pasarela DMO. Muestra la llamada (grupo o privada, quién habla, cifrada o
no), la voz en claro, los eventos y los SDS (registro en `/TETRA/dmo.txt`). **RED** vuelve al modo de red.

- **SCAN** por banda: barre el rango por espectro, escucha cada canal con señal y se para en la primera llamada DMO
  (las portadoras de red y otras señales se descartan un rato). Los canales DMO encontrados se guardan en memorias.
- **MEM+ / MEM-** guarda o borra el canal; el scan por **memorias** pasa por ellas.
- **TX**: envía un SDS de texto o de estado (ISSI propio, destino, MCC/MNC: el terminal solo escucha su MNI).

El modo directo está probado con señales generadas (libtetra) en el ordenador; **falta probarlo con terminales
reales**: cualquier informe es bienvenido.

## Estructura

| Ruta | Qué es |
|---|---|
| `firmware-dv/` | Código propio: app Tetra DV (`application/tetra_dv`), procesador de banda base (`baseband/proc_tetra_dv.cpp`), decodificadores TETRA (`common/tetra_*.hpp`), parches a Mayhem (`patches/`) y ficheros de la SD (`sdcard/`). |
| `tetra-host/` | Los mismos decodificadores compilados en el ordenador para validarlos con capturas (`make`). |
| `tools/` | Compilación (`fw_build_tetra.sh`), consola USB del aparato (`ppsd.py`), depuración y teselas de mapa (`render_tiles.py`). |
| `webflasher/` | Página para grabar el firmware desde Chrome/Edge (Web Serial), publicada en https://pyopower.github.io/portapack-tetra/. |
| `mayhem/`, `mbelib-neo/` | Submódulos fijados a una versión: capa de hardware y vocoder ACELP. |

## Compilar

```bash
git clone --recurse-submodules https://github.com/pyopower/portapack-tetra.git
# compilador oficial que pide Mayhem (Arm GNU Toolchain 9-2019-q4-major) descomprimido en toolchain/, y lz4
firmware-dv/setup.sh                        # aplica los parches a Mayhem y genera las tablas del ACELP (una vez)
tools/fw_build_tetra.sh                     # → mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin
```

Se graba como cualquier firmware de Mayhem: copiar el `.bin` a `/FIRMWARE` de la SD y abrir
*Utilities → Flash Utility*, o con el [flasher web](https://pyopower.github.io/portapack-tetra/) (experimental). Para volver atrás, lo mismo con el `.bin` de Mayhem.

GitHub Actions lo compila en cada push (el `.bin` queda en los *artifacts* de la ejecución). Al subir una etiqueta
`v*` crea además la release y publica la versión en el flasher web.

## Pruebas en el ordenador

`tetra-host/` compila sin dependencias `tetra_iq` (I/Q → bits) y `tetra_sig_host` (señalización). Para comparar
la voz con la referencia de ETSI (`speech_cmp`, `tetra_voice_host`) hace falta descargar antes su código con
`tools/get_etsi_codec.sh`: tiene copyright de ETSI y no se incluye en este repositorio.

Modo directo: `dmo_tx_test` (sin dependencias) codifica y modula un SDS como el transmisor del HackRF y lo deja a
48 kHz; `make dmo` compila `dmo_oracle` y `dmo_host`, que comparan nuestro receptor DMO con el de
[libtetra](https://github.com/sp5wwp/libtetra) (en `ref/libtetra`).

## Licencia

GPL-3.0-or-later (usa mbelib-neo, que es GPL-3.0-or-later; Mayhem es GPL-2.0-or-later).

Las tablas del ACELP (*codebooks* LSP y de ganancia) son datos de ETSI EN 300 395-2 con copyright de ETSI y no
están cubiertas por la GPL. Este repositorio no las incluye: `firmware-dv/setup.sh` las genera desde el submódulo
mbelib-neo (ver su `LICENSES/LicenseRef-ETSI-EN-300-395-2-data.txt`). Si vas a distribuir el firmware ya compilado,
ten en cuenta que las lleva dentro.

Las teselas generadas con `tools/render_tiles.py` salen de datos de
OpenStreetMap (© colaboradores de OpenStreetMap, ODbL).
