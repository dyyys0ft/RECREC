# recrec E2E tests

`e2e.ps1` graba con la app real y valida los MP4 con `ffprobe`/`ffmpeg`.

## Uso

```powershell
# build de desarrollo (build\Release\recrec.exe)
powershell -ExecutionPolicy Bypass -File tests\e2e.ps1

# exe publicado
powershell -ExecutionPolicy Bypass -File tests\e2e.ps1 -AppExe dist\recrec.exe

# duraciones a medida
powershell -ExecutionPolicy Bypass -File tests\e2e.ps1 -ScreenSeconds 10 -CutSeconds 8
```

Opciones:

| Parámetro | Por defecto | Descripción |
|---|---|---|
| `-AppExe` | `build\Release\recrec.exe` | ejecutable a probar |
| `-ScreenSeconds` | 6 | duración de la prueba de pantalla |
| `-RegionSeconds` | 5 | duración de la prueba de región |
| `-CutSeconds` | 6 | segundos antes de matar la app |
| `-KeepSettings` | off | no restaurar `settings.json` al terminar |

> El script cierra cualquier instancia de recrec, cambia temporalmente los
> ajustes (audio/HUD off) y los restaura al final. Necesita `ffmpeg` y
> `ffprobe` en el `PATH`.

## Qué comprueba

1. **Pantalla** — vídeo 1920×1080, contenido a pantalla completa.
2. **Ventana** — vídeo 1920×1080 con la ventana centrada; se redimensiona la
   ventana durante la grabación y el contenido debe crecer.
3. **Región** — vídeo 1920×1080 con la región (600×400) ajustada y centrada.
4. **Corte** — se mata el proceso a mitad de grabación: el MP4 fragmentado debe
   seguir siendo reproducible; se informa de segundos grabados vs reproducibles.
5. **Audio** — pista AAC 48 kHz estéreo, paquetes > 0, longitud ≈ vídeo y sin
   errores de decodificación.

Cada archivo se valida además con:

- resolución, códec `h264`, `yuv420p`
- 0 errores de decodificación (`ffmpeg -v error ... -f null -`)
- DTS estrictamente crecientes (0 no crecientes)
- duración y número de fotogramas
- contenido de imagen no negro (media y desviación)

## Resultados

Se escriben en `test-results\`:

- `e2e-<fecha>.txt` — informe legible
- `e2e-<fecha>.json` — resultados en JSON
- `frames\` — fotogramas extraídos para inspección

Código de salida `0` si todo pasa, `1` si algo falla.

## Subidas y recuperación (tests\e2e-upload-history.ps1)

Prueba el historial local, la cola de subida y las tareas de recuperación sin
tocar los ajustes reales ni Cloudflare:

1. Arranca un servidor HTTPS local que imita a R2 y confía en su certificado
   solo durante la prueba (se borra al terminar).
2. Siembra dos vídeos pendientes y comprueba que ambos llegan a **Subido**.
3. Fuerza un error 500 en el servidor y comprueba que el tercer vídeo queda
   como **Error** con intentos, mensaje y hora de reintento.
4. Recupera el servidor, reinicia la app y comprueba que el reintento sube el
   tercer vídeo.

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-upload-history.ps1
```

La app usa `RECREC_SETTINGS_PATH` y `RECREC_UPLOAD_HISTORY_PATH` para trabajar
con archivos temporales; tus `settings.json` y `uploads.json` no se modifican.
El test necesita `ffmpeg` y OpenSSL (incluido con Git for Windows). No lo
ejecutes mientras RECREC está grabando: el script lo detecta y se detiene.

## Rendimiento / CPU

`e2e-perf.ps1` mide el **% de CPU del proceso** (tiempo de CPU / transcurrido /
núcleos lógicos) en cinco fases:

| Fase | Qué mide |
|---|---|
| `idle` | preview en vivo, cámara apagada |
| `record` | grabando pantalla, cámara apagada |
| `preview+cam` | overlay de cámara encendido, sin grabar |
| `record+cam` | grabando pantalla **con cámara** |
| `record2` | grabando de nuevo, cámara apagada |

Además calcula el **sobrecoste de la cámara** (`record+cam` menos la media de
`record`/`record2`).

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-perf.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-perf.ps1 -MaxCamera 3.5 -CameraSeconds 8
```

Límites por defecto: `idle ≤ 2 %`, grabación `≤ 4 %`, grabación con cámara
`≤ 4 %` y sobrecoste de cámara `≤ 2 puntos`. Se pueden cambiar con
`-MaxIdle`, `-MaxRecording`, `-MaxCamera`.

El informe incluye el formato de cámara elegido y la media/pico de cada fase
(`test-results\perf-<fecha>.txt`).

## Cámara / audio / micrófono (tests\e2e-av.ps1)

Ocho pruebas E2E que combinan cámara, audio del sistema, micrófono,
movimiento del overlay y cierre inesperado de la app:

| Test | Combinación |
|---|---|
| T1 | cámara ON + mover overlay (2 posiciones) + micrófono + audio del sistema |
| T2 | cámara ON + sin audio |
| T3 | cámara OFF + solo micrófono |
| T4 | cámara OFF + solo audio del sistema (loopback) |
| T5 | cámara ON + mover overlay + **matar la app** |
| T6 | cámara OFF + micrófono + **matar la app** |
| T7 | cámara ON/OFF **en vivo** durante la grabación + mover |
| T8 | micrófono y audio del sistema **en vivo desde el HUD** |

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-av.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-av.ps1 -Only T1,T5
```

Comprueba en cada archivo:

- resolución de lienzo (1920×1080), códec, 0 errores de decodificación,
  DTS crecientes y duración
- pista de audio presente/ausente según la combinación (AAC 48 kHz estéreo)
- **posición del anillo morado de la cámara dentro del vídeo** (detecta que
  el overlay está y que se ha movido a la posición esperada)
- en los cierres inesperados, **% de grabación recuperada** (duración del MP4
  frente al tiempo transcurrido)

Para el audio del sistema la prueba reproduce un tono de 440 Hz; así el
loopback entrega paquetes reales aunque el escritorio esté en silencio.

## Estrés del motor (tests\e2e-stress.ps1)

Graba mientras 8–12 ventanas animadas se mueven (y algunas se redimensionan)
a la vez, con el encoder a 30 fps, y evalúa:

| Test | Carga |
|---|---|
| S1 | 8 ventanas en movimiento, sin cámara/audio |
| S2 | 8 ventanas + cámara + micrófono + audio del sistema |
| S3 | 12 ventanas, movimiento más rápido + redimensionado + cámara + audio |

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-stress.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-stress.ps1 -Only S1,S3
```

Comprueba por cada prueba:

- **CPU de la app** media y pico
- **responsiveness de la UI** (`SendMessageTimeout` cada segundo): 0 fallos
- duración vs tiempo grabado, fps y **mayor hueco entre fotogramas**
  (detecta congelaciones)
- 0 errores de decodificación, pista de audio presente
- tiempo de finalizado, escrituras lentas del encoder, `WATCHDOG` y
  paradas inesperadas en el log

Las ventanas de estrés las crea la propia prueba (WinForms animado) y se
destruyen al terminar.


## Bloqueos / atascos (tests\e2e-stall.ps1)

Comprueba que la app **nunca se congela en silencio**, usando los ganchos de
prueba compilados dentro del exe:

| Test | Qué hace |
| --- | --- |
| S1 | `RECREC_TEST_ENCODER_STALL_MS` detiene el hilo de vídeo 15 s: la UI debe mostrar el aviso visible de atasco (segundos sin fotogramas, fotogramas guardados y qué sigue grabando), anunciar la recuperación y finalizar bien |
| S2 | `RECREC_TEST_FINALIZE_HANG` hace que `Finalize()` no vuelva nunca: a los 10 s el loader avisa de que sigue guardando, la ventana sigue respondiendo (`SendMessageTimeout`), y a los 45 s la UI se libera indicando dónde está el archivo; el MP4 fragmentado queda reproducible |

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-stall.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-stall.ps1 -Only S2 -StallMs 12000
```

## Calidad de audio (tests\e2e-audio.ps1)

Graba un **tono continuo de 440 Hz** y detecta cortes en el audio con
`silencedetect`, en seis configuraciones:

| Test | Configuración |
|---|---|
| A | solo audio del sistema (loopback) |
| B | solo micrófono (tono por los altavoces) |
| C | micrófono + sistema |
| D | micrófono + sistema con el encoder bajo carga |
| E | igual que D a **60 fps** |
| F | solo sistema **en silencio** (el loopback no entrega paquetes) |

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-audio.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-audio.ps1 -Only A,C,E
```

Para cada endpoint comprueba, leyendo el resumen que la app escribe en el log:

```
Audio: mic session 9.4 s, 945 packets, 453600 frames, 0 discontinuities, 0 gaps filled
```

es decir **0 discontinuities**, **0 huecos rellenados** y una duración de
captura igual a la de la grabación. Además valida códec AAC 48 kHz estéreo,
paquetes, duración audio ≈ vídeo, nivel del tono y **0 huecos de silencio
≥ 40 ms** dentro del tono (el umbral se calcula 15 dB por debajo del nivel real
medido, para que un micrófono que capta el tono bajo no se confunda con cortes).

El test F es el que cubre el caso de Windows 11 donde el loopback no entrega
nada mientras el equipo está en silencio: exige que se rellene silencio y que el
audio tenga la misma duración que el vídeo.

## Notas de automatización

- `Get-MainElement` localiza la ventana con `EnumWindows` +
  `AutomationElement.FromHandle`. Nunca se recorre el árbol UIA del escritorio
  completo (`RootElement.FindAll`): si otra aplicación está ocupada, esa llamada
  tarda o expira y hace fallar la prueba sin que recrec tenga un problema.
- Botones que abren una ventana modal (**Elegir fuente…**) se pulsan con el
  ratón: `InvokePattern.Invoke()` no vuelve hasta que el selector se cierra y
  la llamada UIA expira. Iniciar/Detener sí usan `Invoke`, que no depende del
  foco de la ventana.
- El selector de fuentes enumera y captura miniaturas de pantallas/ventanas
  antes de mostrarse (≈200 ms) y escanea las pestañas del navegador en un hilo
  aparte, así que la ventana responde desde el primer instante.

## Audio del ordenador y suspensión (tests\e2e-audio-suspend.ps1)

Comprueba que el audio del sistema **se guarda de verdad** y que sigue guardándose
cuando lo suspendes a mitad de grabación:

| Test | Qué hace |
|---|---|
| S1 | graba 10 s solo con audio del ordenador y un tono sonando |
| S2 | a los 3,9 s apaga **Audio del ordenador** desde el HUD y a los 6,9 s lo vuelve a encender |
| S3 | a los 4 s deja de sonar el tono (la fuente se queda en silencio) |

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-audio-suspend.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-audio-suspend.ps1 -Only S2
```

Para cada MP4 se valida: pista AAC 48 kHz estéreo, paquetes, **duración del audio
= duración del vídeo**, nivel RMS de cada segundo, 0 discontinuidades en la
captura y que la pista **no tenga huecos**: en S2 la traza típica es

```
per-second RMS (dB): -37 -27 -27 -27 -40 -123 -38 -27 -27 -27 -34
                                  ^^^^^^^  ^^ silencio mientras está apagado
```

Los test S1/S2/S3 fallan si el hueco se convierte en "silencio al principio" en
lugar de un corte en su sitio, que es lo que pasaba antes de escribir silencio
cuando una fuente se desactiva.

## Estrés de conmutación de audio (tests\e2e-audio-toggle-stress.ps1)

Apaga y enciende **aleatoriamente** el micrófono y el audio del ordenador desde
el HUD mientras se graba:

```powershell
powershell -ExecutionPolicy Bypass -File tests\e2e-audio-toggle-stress.ps1
powershell -ExecutionPolicy Bypass -File tests\e2e-audio-toggle-stress.ps1 -Seed 4242 -Duration 20 -Toggles 6
```

- Fase 1: 30 conmutaciones aleatorias separadas 700-2500 ms, **leyendo el
  estado real del HUD** (la raya roja) después de cada clic para detectar clics
  perdidos.
- Fase 2: 12 conmutaciones rápidas (80-150 ms), solo estrés.
- Validación determinista: ambos apagados 2 s, ambos encendidos 1,5 s. Los
  niveles se localizan en la traza del audio, sin depender de retardos de UIA.
- `-Seed` fija la secuencia para poder reproducir un fallo; se guarda la línea
  de tiempo completa en el informe.

Comprobaciones: AAC 48 kHz estéreo, duración del audio = vídeo, 0 overflow de la
cola, 0 paradas inesperadas, 0 discontinuidades en las dos capturas y que el
nivel RMS concuerde con el estado esperado (ambos encendidos > −35 dB, ambos
apagados < −50 dB, diferencia > 25 dB) y que la raya del HUD coincide con el
estado en cada conmutación (0 desajustes). El desfase entre la línea de tiempo
del vídeo y la del test se mide desde el log, no se supone.

El HUD tacha con una línea roja el icono del micrófono o del altavoz mientras
esa fuente está desactivada.







