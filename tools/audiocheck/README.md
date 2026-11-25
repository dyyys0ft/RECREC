# recrec-audiocheck — diagnóstico de audio

Herramienta independiente (un solo `.exe`, sin instalador) que recoge la
información del equipo y **graba audio real** con la misma configuración que
usa recrec, para encontrar la causa de un audio cortado sin tener el PC delante.

No necesita .NET, ni Python, ni instalar nada. No envía datos a ningún sitio:
solo escribe archivos en su propia carpeta.

## Uso

1. Copia la carpeta `recrec-audiocheck` al PC donde se corta el audio.
2. Doble clic en **`run-audiocheck.cmd`**.
3. Durante los 10 segundos de la prueba se reproduce un **tono de 440 Hz**
   (para que el audio del sistema tenga contenido real). Si quieres probar con
   tu música o un vídeo, arráncalo antes de pulsar una tecla.
4. Al terminar se abre la carpeta `recrec-audiocheck-report`:
   - `report.txt` — informe legible
   - `system.wav` — lo que se capturó del audio del sistema
   - `mic.wav` — lo que se capturó del micrófono
   - `mix.wav` — la mezcla como la guarda recrec
5. Envía `report.txt` y los tres `.wav` al desarrollador.

> Antes de la prueba: sube el volumen del sistema y del micrófono, y cierra
> cualquier app que esté usando el micrófono en modo exclusivo.

### Opciones

```text
recrec-audiocheck.exe [--seconds N] [--out DIR] [--native] [--tone] [--list]

  --seconds N   duración de la captura (por defecto 10)
  --out DIR     carpeta del informe
  --native      captura en el formato nativo del dispositivo en vez de 48 kHz estéreo
  --tone        reproduce el tono de 440 Hz durante la captura (lo usa el .cmd)
  --list        solo lista dispositivos y formatos, sin capturar
```

## Qué comprueba

| Dato | Por qué importa |
|---|---|
| Windows, build, CPU, núcleos, RAM | builds de Windows 11 y equipos lentos son los que fallan |
| Endpoints de salida y entrada, dispositivo predeterminado | detecta "micrófono equivocado" |
| Formato de mezcla de cada dispositivo y periodo del motor | 44.1 kHz, float, 6 canales, periodos de 3 ms… |
| Paquetes y frames capturados por segundo | si faltan frames, el audio se corta |
| `discontinuities` | WASAPI avisa cuando se pierden muestras |
| `lost frames` (posición del dispositivo) | huecos reales en el flujo |
| hueco máximo entre paquetes | stalls de planificación (CPU ocupada) |
| pico y RMS por segundo | un segundo más bajo = corte audible |
| % de frames frente a los segundos reales | si es < 98 %, el equipo no da abasto |

## Cómo interpretar el informe

- **`discontinuities > 0` o `lost frames > 0`** → el sistema/driver pierde
  muestras. Suele ser CPU saturada, aislamiento de núcleos, antivirus, o un
  driver de audio antiguo (Realtek/Bluetooth).
- **`max packet gap` > 80 ms** → el hilo de captura no se planifica a tiempo:
  equipo al límite, modo ahorro de energía, o "audio enhancements" del driver.
- **`quiet seconds > 0`** con un tono continuo → cortes reales.
- **`captured only NN % of the expected frames`** → el dispositivo entrega
  menos de lo que debería (drivers de micrófono USB/Bluetooth, o buffer del
  motor demasiado pequeño).
- **Microphone completely silent** → silenciado, deshabilitado, o el
  predeterminado no es el que esperas.
- **System audio completely silent** (sin `--tone`) → no había nada sonando;
  es normal en loopback.

## Compilar

```powershell
powershell -ExecutionPolicy Bypass -File tools\audiocheck\build.ps1
```

Genera `recrec-audiocheck.exe` (≈ 92 KB) y `run-audiocheck.cmd`. Requiere
Visual Studio 2022 con las herramientas de C++.
