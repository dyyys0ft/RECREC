# Actualizaciones de recrec

La app incluye un **botón de actualizar** (icono de flecha circular en la
cabecera, junto a la campana/refresco) y un actualizador integrado:

1. Pulsa el botón → descarga `latest.json` por HTTPS.
2. Compara la versión del manifiesto con `RECREC_VERSION_WIDE` (`src/app/Version.h`).
3. Si hay una versión nueva, muestra un diálogo con la versión y las notas.
4. Al aceptar, descarga el instalador a `%TEMP%`, **verifica su SHA-256** y lo
   ejecuta en modo silencioso:
   `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS`
5. La app se cierra; Inno Setup reemplaza los archivos (misma carpeta y mismo
   `AppId`) y vuelve a abrir recrec con la versión nueva.

El instalador ya estaba preparado para actualizar sin desinstalar; ahora
`RestartApplications=no` evita dobles lanzamientos y `[Run]` relanza la app
también en modo silencioso.

## Configuración inicial (una vez)

En `src/app/Updater.cpp`, cambia la constante:

```cpp
constexpr wchar_t kDefaultManifestUrl[] =
    L"https://github.com/OWNER/recrec/releases/latest/download/latest.json";
```

Pon tu usuario/organización y el nombre del repositorio. Esa URL debe servir
**el manifiesto de la última release** (GitHub la resuelve automáticamente si el
asset se llama `latest.json`).

También puedes usar cualquier hosting HTTPS (tu web, S3, Cloudflare R2…) con una
URL fija al `latest.json`.

## Formato del manifiesto

`latest.json`:

```json
{
  "version": "1.0.1",
  "url": "https://github.com/OWNER/recrec/releases/download/v1.0.1/recrec-setup-1.0.1.exe",
  "size": 134520832,
  "sha256": "0123456789abcdef...",
  "notes": "Arregla el consumo de CPU de la camara y el recorte de pestanas."
}
```

- `version`: semántica `major.minor.patch`.
- `url`: descarga directa del instalador.
- `size`: tamaño en bytes (para la barra de progreso).
- `sha256`: hash del instalador (obligatorio; si no coincide se borra y se
  muestra un error).
- `notes`: texto opcional que se enseña en el diálogo.

## Publicar una versión nueva

Requisitos: Inno Setup (ya instalado) y, si publicas en GitHub, `gh` autenticado.

```powershell
# compila, crea el instalador y sube la release + manifiesto a GitHub
powershell -ExecutionPolicy Bypass -File tools\release.ps1 `
    -Version 1.0.1 `
    -Repo tuusuario/recrec `
    -Notes "Arreglos de camara y audio"
```

El script:

1. actualiza `src/app/Version.h` y `installer/recrec.iss`;
2. compila y copia a `dist`;
3. genera `dist\installer\recrec-setup-1.0.1.exe`;
4. calcula tamaño y SHA-256 y escribe `dist\latest.json`;
5. crea la release `v1.0.1` y sube **primero el instalador** y **después el
   manifiesto** (para que nunca apunte a un asset que aún no existe).

Si no usas GitHub:

```powershell
powershell -ExecutionPolicy Bypass -File tools\release.ps1 `
    -Version 1.0.1 -BaseUrl "https://tudominio.com/recrec"
```

…y sube a mano el instalador y `latest.json` a esa URL.

## Primera actualización

Las versiones instaladas **antes** de este cambio no tienen el botón. Esas
personas tienen que instalar una vez la versión con actualizador (la actual).
A partir de ahí, todas las siguientes se hacen desde la app.

## Probarlo en local (sin publicar)

La app acepta dos variables de entorno:

- `RECREC_UPDATE_URL`: manifiesto alternativo (p. ej. `http://127.0.0.1:8765/latest.json`).
- `RECREC_UPDATE_DRYRUN=1`: descarga y **verifica** el SHA-256, pero **no**
  ejecuta el instalador (la app no se cierra). Ideal para pruebas.

```powershell
# 1) sirve dist en local
cd dist
python -m http.server 8765

# 2) lanza la app apuntando al manifiesto local
$env:RECREC_UPDATE_URL = "http://127.0.0.1:8765/latest.json"
$env:RECREC_UPDATE_DRYRUN = "1"
.\recrec.exe
```

Pulsa el botón de actualizar: verás el diálogo, la descarga con progreso y el
mensaje “Actualización verificada (simulación)” en la barra de estado.

> Para probar la instalación real, quita `RECREC_UPDATE_DRYRUN`. El instalador
> se ejecutará en silencio y reemplazará la copia instalada
> (`%LOCALAPPDATA%\Programs\recrec`).

## Notas de seguridad

- El manifiesto y el instalador se descargan por **HTTPS**; el instalador se
  verifica con **SHA-256** antes de ejecutarlo.
- Si tu cuenta de GitHub se ve comprometida, un atacante podría publicar una
  release maliciosa. Activa 2FA y protege las releases.
- El ejecutable sigue siendo un instalador Inno Setup sin firma Authenticode.
  Para producción sería recomendable firmar el instalador (`SignTool` en Inno
  Setup) y el `.exe`.

## Limitaciones actuales

- Cada actualización descarga el **instalador completo** (~128 MB, incluye el
  motor de whisper). Para actualizaciones pequeñas se puede:
  - generar un instalador **solo de la app** (sin whisper) y usar ese en el
    manifiesto, dejando el motor en la carpeta de instalación; o
  - migrar a un sistema de parches delta (Velopack/Squirrel).
- No hay rollback automático: para volver atrás, instala manualmente el
  instalador de la versión anterior.
