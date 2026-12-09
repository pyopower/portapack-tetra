# Frame stealing en tetra-kit y TetraLab

Cuando la red roba media ráfaga de voz para señalización (ráfaga NDB_SF en tráfico), el decodificador de
tetra-kit descartaba también la otra mitad, que sigue siendo voz, y el recorder llamaba siempre al códec
ETSI con FS=0. Resultado: 60 ms perdidos por robo y la grabación «encogida».

- `framestealing_tetrakit.py`: se ejecuta en la raíz de tetra-kit. El MAC guarda las dos mitades
  desaleatorizadas y entrega TCH_S con `frame stealing` 1 (primera mitad robada) o 2 (las dos); el
  U-plane lo añade al JSON; el recorder usa el modo FS del cdecoder ETSI o rellena 60 ms con
  ocultación de trama mala. Añade la línea de registro `FRAME STEALING`.
- `framestealing_tetralab.py`: lo mismo en `app/src/main/cpp` de TetraLab (callback de voz y
  `TetraAudio::processVoiceSlot`).

Prueba con 30 min de captura real: 12 robos de 7214 ráfagas de voz, voz recuperada, resto idéntico.
