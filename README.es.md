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
- **Cifrado**: solo descifra el cifrado de aire (TEA1, TEA2, TEA3) **con una clave que tengas tú** y metas tú
  (Ajustes → Claves). No busca, recupera ni adivina claves. Sin clave, o con cifrado de extremo a extremo, las
  llamadas cifradas se señalan en pantalla y no se reproducen.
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
(idéntico a ETSI con señal limpia) → ACELP de mbelib-neo → altavoz. Los decodificadores de Viterbi usan decisión
blanda: cuánto de seguro es cada bit, no solo su valor. Todo corre en el HackRF (M4 para la banda base, M0 para la
interfaz), sobre la capa de hardware de Mayhem. Más detalle en [ARQUITECTURA.md](ARQUITECTURA.md).

## Búsqueda de células

**Ajustes → Banda de búsqueda** ofrece las bandas TETRA de recepción: 380-390 y 390-400 (emergencias y civil),
410-430, 450-470, 915-921 (870-876 para oír terminales), 851-866 (América) y 350-380, o un rango a mano. La búsqueda
barre el espectro en pasos de 12,5 kHz, así que también encuentra portadoras desplazadas medio canal.

Si la célula deja de oírse, o se sigue oyendo pero su señalización llega casi toda con errores durante 5 s, prueba
primero las vecinas que mejor se oyeron y luego barre la banda.

La célula se elige por nivel **y calidad**: una portadora fuerte que se lee mal no se queda con el receptor, y las que
fallan al probarlas no se repiten durante 20 minutos. Si la nueva resulta peor que la que dejó, vuelve a los 8 s. En
**Ajustes → Cambiar celula** se elige cuándo cambiar: si hay otra mejor, solo si se pierde la actual, o nunca. Está pensado para usarlo en un vehículo. Los cambios de célula,
la señal y las llamadas quedan en `/TETRA/viaje.txt` de la SD (es un registro de actividad: bórralo si no lo quieres).

Cuando la llamada va por otra portadora de la misma célula, a menos de unos 1,6 MHz, el receptor sigue leyendo también
el canal de control. Si la red envía la hora, el reloj del aparato se pone solo, en hora local.

## Sonido

La voz se ecualiza para el altavoz pequeño del PortaPack (menos graves que lo hacen vibrar, más medios), con nivel
automático por interlocutor y limitador, para que quien habla lejos del micro y quien habla pegado suenen parecido.

## Calibración de frecuencia

El cristal del HackRF puede desviarse decenas de kHz y deriva con la temperatura. Cuando está en la portadora
principal que anuncia la célula, con buena señal y sin llamada, mide su propio error con el AFC y corrige el reloj
del HackRF poco a poco: cada 30 s mientras haya error y cada 5 minutos después. La corrección se guarda (la misma de
Mayhem) y se ve en **INFO → CELULA**, junto al AFC. Si el HackRF usa una referencia externa de 10 MHz (como la que
aportan algunos PortaPack), la corrección no tiene efecto; tampoco suele hacer falta.

## Claves TEA

En **Ajustes → Claves** se añaden, cambian y borran claves: la red (MCC y MNC), el cifrado (TEA1, TEA2 o TEA3) y la
clave estática o común de la red, de 20 cifras hexadecimales, con el teclado en pantalla. Se guardan en
`/TETRA/claves.txt` de la SD (una por línea: `214 1 TEA2 0123456789ABCDEF0123`), que también se puede escribir en el
ordenador. Con la clave de la red se descifran la señalización (grupos, llamadas privadas, asignaciones) y la voz.
**INFO → SEGUR** dice si la clave descifra o si no vale.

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
firmware-dv/setup.sh                        # aplica los parches a Mayhem (una vez)
tools/fw_build_tetra.sh                     # → mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin
```

Se graba como cualquier firmware de Mayhem: copiar el `.bin` a `/FIRMWARE` de la SD y abrir
*Utilities → Flash Utility*, o con el [flasher web](https://pyopower.github.io/portapack-tetra/) (experimental). Para volver atrás, lo mismo con el `.bin` de Mayhem.

GitHub Actions lo compila en cada push (el `.bin` queda en los *artifacts* de la ejecución). Al subir una etiqueta
`v*` crea además la release y publica la versión en el flasher web.

## Tablas de voz

La voz necesita las tablas del códec de ETSI, que **no van en el firmware** ni en este repositorio: cada uno las toma
del [archivo gratuito de ETSI](https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.03_60/en_30039502v010303p0.zip). Sin ellas funciona todo lo demás y la pantalla avisa «Sin voz: faltan tablas».

- **Con el flasher web**: descarga el `.zip` desde el enlace de la página y elígelo; las tablas se ponen en el firmware
  en tu ordenador y el navegador las recuerda. También da el `.bin` ya relleno, para grabarlo desde la SD.
- **Con el script**: `tools/tetra_tables.py en_30039502v010303p0.zip --image firmware.bin -o con-voz.bin`

El firmware relleno es para tu aparato: no lo redistribuyas.

## Pruebas en el ordenador

`tetra-host/` compila sin dependencias `tetra_iq` (I/Q → bits), `tetra_sig_host` (señalización) y `tea_host`
(descifrado TEA de la señalización y la voz con una clave de prueba). Para comparar
la voz con la referencia de ETSI (`speech_cmp`, `tetra_voice_host`) hace falta descargar antes su código con
`tools/get_etsi_codec.sh`: tiene copyright de ETSI y no se incluye en este repositorio.

Modo directo: `dmo_tx_test` (sin dependencias) codifica y modula un SDS como el transmisor del HackRF y lo deja a
48 kHz; `make dmo` compila `dmo_oracle` y `dmo_host`, que comparan nuestro receptor DMO con el de
[libtetra](https://github.com/sp5wwp/libtetra) (en `ref/libtetra`).

## Licencia

GPL-3.0-or-later (usa mbelib-neo, que es GPL-3.0-or-later; Mayhem es GPL-2.0-or-later). Los cifrados TEA
(`firmware-dv/common/tetra_tea.c`, el mismo código que M17Forge) parten de
[TETRA_crypto](https://github.com/MidnightBlueLabs/TETRA_crypto) de Midnight Blue, con licencia Apache-2.0.

Las tablas del ACELP (*codebooks* LSP y de ganancia) son datos de ETSI EN 300 395-2 con copyright de ETSI y no
están cubiertas por la GPL. Ni este repositorio ni el firmware publicado las incluyen: las pone cada usuario (ver
«Tablas de voz»). El submódulo mbelib-neo trae las suyas en un fichero que aquí no se compila.

Las teselas generadas con `tools/render_tiles.py` salen de datos de
OpenStreetMap (© colaboradores de OpenStreetMap, ODbL).
