# Instalador offline de recrec

Hay dos formas de instalar, con el mismo contenido:

| Formato | Arranque en frío | Para qué |
|---|---|---|
| `recrec_<ver>.zip` → `recrec-setup.exe` + `payload\` | **~2 s** | **recomendado**: el setup es de 2,7 MB y los archivos grandes van aparte |
| `setup-recrec_<ver>.exe` | ~20 s | un solo archivo, por comodidad de envío |

El contenido es el mismo; solo cambia si los 134 MB de `payload` van dentro del
`.exe` o al lado.

## Por qué el setup de un solo archivo tarda en abrir

El `.exe` no está firmado, así que **Microsoft Defender lo analiza entero antes
de arrancarlo**. Medido en este PC con una copia “fría” (nunca vista por el
antivirus):

| Tamaño del setup | Primer arranque |
|---|---|
| 252,8 MB (1.0.5) | **31 s** |
| 123,3 MB (1.0.6) | **21 s** |
| 2,7 MB + carpeta payload (1.0.6) | **2 s** |

En las siguientes ejecuciones el antivirus ya lo tiene en caché y tarda ~1,5 s.
La solución definitiva sería **firmar el setup** con un certificado de code
signing.

## Contenido

| Componente | Dónde va | Notas |
|---|---|---|
| `recrec.exe` | `%LOCALAPPDATA%\Programs\recrec` | app + actualizador |
| Whisper + `ggml-base-q5_1.bin` | `{app}\assets\whisper` | **opcional**: casilla “Transcripción local con Whisper” (66 MB) |
| `recrec-audiocheck.exe` | `{app}\tools\audiocheck` | diagnóstico de audio independiente |
| Windows App Runtime 1.7 | `payload\WindowsAppRuntimeInstall-x64.exe` | se ejecuta **solo si falta**; pide UAC una vez |

`ffmpeg` **ya no se incluye** (eran 217 MB): la transcripción decodifica el audio
con Media Foundation (MP4, MOV, AVI, MP3, WAV, M4A, WMA). Si el usuario instala
ffmpeg, la app lo usa como respaldo para FLAC/OGG/Opus.

## Instalación

1. **Recomendado**: descomprime `recrec_<ver>.zip` en una carpeta (por ejemplo en
   el escritorio o un USB) y ejecuta `recrec-setup.exe`. No separes el `.exe` de
   la carpeta `payload`.
   O ejecuta `setup-recrec_<ver>.exe` si prefieres un solo archivo.
2. En **Tareas adicionales** deja marcada **Transcripción local con Whisper** si
   quieres convertir audio en texto; si la desmarcas, el setup instala solo la
   grabadora (la app mostrará *Audio a texto…* deshabilitado y una nota).
3. Si el PC no tiene el **Windows App Runtime 1.7**, el setup lanza su instalador
   oficial (UAC una vez). Si ya está, se omite.
4. La app se instala por usuario (sin admin) y se abre al terminar.

`UsePreviousTasks=yes` recuerda la elección al actualizar. Si desmarcas Whisper
en una actualización, el archivo `[InstallDelete]` borra el motor que hubiera
instalado una versión anterior, de modo que la UI vuelve a mostrarlo
deshabilitado.

Para añadirlo después basta con ejecutar el setup otra vez y marcar la casilla
(no hace falta desinstalar).

Requisitos: Windows 10 1809+ / 11, x64. SmartScreen puede avisar (“Más
información → Ejecutar de todas formas”) porque el instalador no está firmado.

## Verificar que usa sus propias herramientas

Al arrancar, la app escribe en `%LOCALAPPDATA%\Recrec\recrec.log`:

```
Transcription: ffmpeg= whisper=...\Programs\recrec\assets\whisper\whisper-cli.exe model=...\ggml-base-q5_1.bin
```

`ffmpeg=` vacío es normal: solo se rellena si hay un ffmpeg junto a la app o en
el PATH. Si Whisper no está instalado, `whisper=` y `model=` salen vacíos y la
sección TRANSCRIPCIÓN aparece deshabilitada.

## Tamaños

| Parte | Tamaño |
|---|---|
| app + bootstrap + iconos + audiocheck | ~5 MB |
| Windows App Runtime (solo si falta) | 68 MB |
| Whisper opcional (CLI + DLLs + modelo q5_1) | 66 MB |
| **zip completo** | **127 MB** |
| **setup de un solo archivo** | **123 MB** |
