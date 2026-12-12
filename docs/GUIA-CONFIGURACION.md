# Guía de configuración de RECREC (Cloudflare + Hex)

Esta guía es para alguien que descarga RECREC desde GitHub, lo instala y
todavía no tiene Cloudflare configurado. Al terminar tendrás:

- Tus grabaciones subidas automáticamente a **Cloudflare R2**.
- Un **panel de administración** con contraseña para ver, compartir, desactivar
  o borrar vídeos.
- Un **visor web** con contador de visitas, botón para copiar el enlace y la
  transcripción agrupada en bloques de tiempo con búsqueda.
- Transcripción local con **Hex** (sin subir el audio a ningún servidor).

Hay dos caminos:

1. **Automático (recomendado)**: la app crea el bucket, el panel y la contraseña
   con un token de Cloudflare que pegas una vez.
2. **Manual (avanzado)**: creas el bucket, el token S3 y el panel tú mismo.

---

## 1. Instalar RECREC

1. Descarga el instalador desde
   <https://github.com/dyyys0ft/RECREC/releases/latest>.
2. Ejecuta `recrec-setup-<versión>.exe` y sigue el asistente.
3. Abre RECREC. La app se instala por usuario, no necesita administrador.

> **Nota:** el instalador ya no incluye Whisper. La transcripción usa Hex, que
> se instala aparte (paso 4).

---

## 2. Configuración automática de Cloudflare (recomendada)

La app crea por ti el bucket de R2, el proyecto de Pages, la conexión entre
ambos y la contraseña del panel. Solo necesitas un token de API de Cloudflare
con permisos limitados.

### Paso 1: abrir la sección CLOUD

En RECREC, desplázate hasta **CLOUD** y pulsa
**Create admin site automatically** (Crear panel de administración
automáticamente).

![Sección CLOUD con el botón de creación automática](screenshots/recrec-cloud.png)

### Paso 2: crear el token de Cloudflare

En el diálogo, pulsa **Create token...**. Se abrirá la página de Cloudflare con
los permisos ya marcados:

- **Workers R2 Storage: Edit**
- **Cloudflare Pages: Edit**
- **Account Settings: Read**

![Diálogo de RECREC para crear el panel](screenshots/recrec-setup.png)

En Cloudflare:

1. Inicia sesión (si no lo has hecho).
2. Elige tu cuenta.
3. Comprueba que los permisos son los tres de arriba.
4. Pulsa **Continue to summary** y luego **Create token**.
5. Copia el token. **Solo se muestra una vez.**

![Permisos del token en Cloudflare (documentación oficial)](screenshots/cloudflare-token-template.png)

![Resumen del token en Cloudflare (documentación oficial)](screenshots/cloudflare-token-summary.png)

![Token creado en Cloudflare (documentación oficial)](screenshots/cloudflare-token-complete.png)

> Usa el enlace que abre la app. Ese enlace crea un **token de usuario**. Si
> creas un token de cuenta, la app no podrá leer su ID y fallará con
> “Could not read the token ID”.

### Paso 3: pegar el token y crear todo

1. Vuelve al diálogo de RECREC.
2. Pega el token en **API token**.
3. Pulsa **Create**.

La app:

- Crea un bucket R2 llamado `recrec-xxxxxx`.
- Crea un proyecto de Pages llamado `recrec-xxxxxx.pages.dev`.
- Conecta el bucket al panel.
- Despliega el panel.
- Genera una contraseña de administración y la sube a R2.
- Rellena la configuración de CLOUD en la app.

Al terminar verás el diálogo con la contraseña. Puedes copiarla y abrir el
panel directamente.

### Paso 4: guardar la contraseña

La contraseña se guarda en los ajustes de RECREC y se muestra cada vez que
pulsas **Open admin panel**. También puedes rotarla con **New password**.

- Panel: `https://recrec-xxxxxx.pages.dev/admin`
- Visor: `https://recrec-xxxxxx.pages.dev/<clave-del-vídeo>`

![Panel de administración](screenshots/recrec-admin.png)

Cada vídeo activo muestra una miniatura del primer fotograma y un botón
**Preview** que abre el reproductor dentro del panel, con la calidad del archivo
y los botones **Open watch page**, **Copy link** y **Close**. No hace falta abrir
el visor público para comprobar un vídeo.

![Vista previa del vídeo dentro del panel](screenshots/recrec-admin-preview.png)

También tiene un botón **Edit**. Abre un editor con el reproductor y
una barra con dos tiradores, **In** y **Out**: arrástralos (o toca la barra) y
el vídeo salta a ese punto para previsualizar el corte. Los campos numéricos
muestran el tiempo exacto y los botones **Set In from playhead** y **Set Out
from playhead** fijan el punto correspondiente en la posición actual. Desde ahí:

- **Download clip** graba el fragmento en el navegador y lo descarga.
- **Publish clip** lo sube a R2 como un vídeo nuevo, con su propio enlace para
  compartir. El clip aparece en el panel y se puede renombrar, compartir,
  desactivar o borrar como los demás.
- Los clips no tienen transcripción propia; el visor muestra
  “Clip sin transcripción”.

La grabación del clip es en tiempo real: un clip de 20 s tarda ~20 s.

El panel muestra la duración y la calidad del archivo (resolución, FPS,
bitrate y códecs); el visor muestra la calidad. En los vídeos optimizados para web verás una etiqueta **Web** y el
tamaño del original.

![Editor In/Out con vista previa](screenshots/recrec-editor.png)

### Subir un vídeo manualmente desde el panel

El botón **Upload video** del panel sirve para subir cualquier archivo local sin
grabarlo con RECREC:

1. Pulsa **Upload video**.
2. Elige un MP4 o WebM. Verás su tamaño, resolución y duración.
3. Escribe un título y elige la calidad:
   - **Original**: sube el archivo tal cual, sin recomprimir (máximo 100 MB).
   - **1080p**, **720p** o **480p**: lo recomprime en el navegador mientras se
     reproduce, por lo que un vídeo de 10 minutos tarda unos 10 minutos.
4. Pulsa **Upload**. Al terminar, el vídeo aparece en el panel con su enlace y
   una etiqueta **Manual**; el visor indica que no tiene transcripción.

La subida manual usa el binding R2 del Worker, no las claves S3 de la app, así
que funciona aunque las subidas automáticas necesiten credenciales nuevas.

![Diálogo para subir un vídeo con calidad Original, 1080p, 720p o 480p](screenshots/recrec-admin-upload.png)

### Capturas, estado de transcripción y acciones

- Las capturas del HUD guardadas en la carpeta de cada grabación se suben junto
  al vídeo y aparecen en la galería **Screenshots** del Preview.
- Cada fila muestra solo **Preview**, **Share** y **Edit**. **More settings**
  abre el resto: renombrar, copiar enlace, desactivar/activar y borrar.
- Encima de cada vídeo aparece **Transcription** en verde si el JSON de la
  transcripción está en R2. Si no está, aparece en amarillo
  **Transcription failed: motivo**; los clips y las subidas manuales muestran un
  aviso neutro porque no tienen transcripción por diseño.
- Arriba del panel, **HEX USAGE** muestra cuántos vídeos y minutos se han
  transcrito. Hex es local y gratis: no tiene cuenta, límite de palabras ni
  cuota mensual, por eso el badge dice **Unlimited** y no hay créditos que se
  puedan agotar.

### Cerrar RECREC y seguir en segundo plano

Cerrar la ventana principal **no cierra la app**: RECREC se oculta en el área de
notificación (la bandeja de Windows) y sigue subiendo vídeos y transcribiendo en
segundo plano. Para abrirlo de nuevo, pulsa el icono de RECREC en la bandeja.
Para cerrarlo de verdad, abre el menú del icono y elige **Exit RECREC**.

### Paso 5: probar una grabación

1. Graba algo con RECREC.
2. Al terminar la subida, RECREC abre solo el visor en el navegador.
3. En el visor, al lado del título, tienes **Copiar enlace**.
4. En el panel verás el vídeo, sus visitas y los botones **Preview**, **Edit**,
   **Share**, **Copy link**, **Disable** y **Delete**.

![Visor con transcripción, búsqueda y botones de copia](screenshots/recrec-watch.png)

---

## 3. Configuración manual de Cloudflare (avanzada)

Si prefieres no dar a la app un token de API, puedes crear los recursos a mano.
La app seguirá subiendo los vídeos y el panel funcionará igual.

### 3.1 Crear la cuenta y el bucket

1. Crea una cuenta en <https://dash.cloudflare.com/>. El plan gratuito de R2
   incluye 10 GB de almacenamiento; el tráfico de salida es gratis.
2. En el panel de Cloudflare, ve a **R2** → **Create bucket**.
3. Nombre: `recrec` (minúsculas, sin espacios). Ubicación: automática.
4. Crea el bucket. **No actives R2.dev public access**: el panel sirve los
   vídeos a través de Cloudflare, no hace falta hacer público el bucket.

### 3.2 Obtener el Account ID y el endpoint S3

1. En **R2**, busca **Account details** y copia el **Account ID**.
2. El endpoint S3 es:

   ```text
   https://<ACCOUNT_ID>.r2.cloudflarestorage.com
   ```

### 3.3 Crear las credenciales S3 (Access Key / Secret)

1. En **R2**, pulsa **Manage R2 API Tokens** → **Create API Token**.
2. Nombre: `recrec-app`.
3. Permisos: **Object Read & Write**.
4. Aplica el token solo al bucket `recrec`.
5. Crea el token y copia:
   - **Access Key ID**
   - **Secret Access Key**

Guárdalos: el secret no se vuelve a mostrar. No uses tu token de API de
Cloudflare ni tu contraseña de la cuenta como credenciales S3.

### 3.4 Desplegar el panel

Elige **una** de las dos opciones.

#### Opción A: Cloudflare Pages (URL limpia)

1. En Cloudflare, ve a **Workers & Pages** → **Create** → **Pages**.
2. Si usas Git, configura el proyecto con **Root directory** =
   `cloud/admin-pages` y **Build output directory** = `public`. Si usas
   Direct Upload, ejecuta Wrangler desde `cloud/admin-pages` (sube `public` y
   `functions`).
3. Si usas Wrangler:

   ```powershell
   cd cloud\admin-pages
   npx wrangler pages deploy public --project-name recrec --branch main --force --commit-dirty=true
   ```

4. En el proyecto de Pages, ve a **Settings → Functions → R2 bucket
   bindings** y añade:
   - Variable name: `BUCKET`
   - Bucket: `recrec`
5. Vuelve a desplegar el proyecto para que el binding se aplique.
6. La URL será `https://recrec.pages.dev` (o el nombre que hayas elegido).

#### Opción B: Cloudflare Worker

1. Crea un Worker llamado `recrec-admin`.
2. Pega el contenido de `cloud/admin-worker/worker.js`.
3. Añade el binding R2 `BUCKET` → `recrec`.
4. Despliega con:

   ```powershell
   cd cloud\admin-worker
   npx wrangler deploy
   ```

5. La URL será `https://recrec-admin.<tu-subdominio>.workers.dev`.

> Si el panel devuelve un error 500 con
> `Cannot read properties of undefined (reading 'get')`, falta el binding
> `BUCKET`. Añádelo y vuelve a desplegar.

### 3.5 Configurar RECREC

1. En RECREC, abre **CLOUD → Configure connection...**.
2. Rellena:

   | Campo | Valor |
   |---|---|
   | Endpoint (S3) | `https://<ACCOUNT_ID>.r2.cloudflarestorage.com` |
   | Bucket | `recrec` |
   | Access Key ID | el de R2 |
   | Secret Access Key | el de R2 |
   | Public URL | `https://recrec.pages.dev` o la URL del Worker |
   | Folder in the bucket | `recrec` |

3. Deja activado **Optimize uploads for web (720p)** para que los vídeos
   grandes se suban como una copia más ligera (720p, ~3 Mbps) y el visor cargue
   rápido. El original se queda en tu equipo. RECREC analiza la copia con
   ffprobe y sube un pequeño `.meta.json` con la calidad real; el panel y el
   visor la muestran. Necesita **ffmpeg**; si no está instalado, RECREC sube el
   original. Puedes instalarlo con:

   ```powershell
   winget install Gyan.FFmpeg
   ```

4. Pulsa **Save**. El estado debe decir **Ready**.

![Diálogo de configuración de Cloudflare R2](screenshots/recrec-cloud-dialog.png)

### 3.5.1 Historial de subidas y recuperación

La tarjeta **SUBIDAS** muestra todos los vídeos locales con su estado:
**Subido**, **Pendiente**, **Subiendo**, **Error**, **Local** (en disco pero aún
sin historial) o **Archivo no encontrado**. El historial se guarda en
`%LOCALAPPDATA%\Recrec\uploads.json` y sobrevive a reinicios y actualizaciones.

Si Cloudflare falla, el vídeo no se pierde: queda como **tarea de recuperación**
con el error, el número de intentos y una espera antes del siguiente intento.
RECREC reintenta al arrancar y cada dos minutos. Los botones de la tarjeta son:

- **Reintentar pendientes**: fuerza ahora las subidas pendientes o con error.
- **Sincronizar con la nube**: marca como subidos los vídeos que ya están en el
  panel (compara el nombre saneado y, si hay metadatos, el tamaño). Usa la
  contraseña del panel, no las claves R2, así que funciona aunque las claves de
  subida estén mal.
- **Escanear carpeta**: busca vídeos nuevos en la carpeta de grabaciones.
- **Abrir carpeta**: abre la carpeta local de grabaciones.

![Historial local de subidas con tareas de recuperación](screenshots/recrec-uploads.png)

### 3.5.2 Subir primero y transcribir después

En **TRANSCRIPTION** está el interruptor **Subir el vídeo primero y luego
transcribir**, activado por defecto:

1. RECREC termina de subir el vídeo a R2.
2. Después separa el audio del vídeo **en local**.
3. Hex obtiene el texto con tiempos por palabra.
4. RECREC sube la transcripción junto al vídeo.

Si la subida del vídeo falla, RECREC transcribe igualmente en local para no
perder el texto y lo sube automáticamente cuando la tarea de recuperación del
vídeo termina. Nada de audio se envía a la nube durante la transcripción.

### 3.6 Crear la contraseña del panel

1. Pulsa **Open admin panel**.
2. La primera vez, RECREC genera una contraseña, sube `_admin/auth.json` al
   bucket y la muestra.
3. Copia la contraseña y entra en `https://tu-panel/admin`.
4. Si la pierdes, pulsa **Open admin panel → New password** para rotarla.

---

## 4. Instalar Hex (transcripción local)

Hex es el motor de voz local que usa RECREC. No sube el audio a ningún
servidor.

1. Entra en <https://anoma.ly/hex> y descarga el instalador de Windows x64.
2. Instala Hex y ábrelo una vez. Hex descarga su modelo inicial. RECREC usa
   además Parakeet v3 (unos 739 MB) la primera vez que transcribe, porque es el
   que detecta el idioma y da tiempos por palabra.
3. Comprueba que el comando funciona:

   ```powershell
   hex --version
   ```

4. Vuelve a RECREC. En **TRANSCRIPCIÓN** el botón **Audio to text...** debe
   estar activo. Si no, pulsa **Get Hex** o reinicia RECREC.

![Página de descarga de Hex](screenshots/hex-site.png)

### Capturas con la cámara del HUD

Durante la grabación, el HUD tiene un icono de **cámara**. Cada clic guarda una
captura `screenshot-001.png`, `screenshot-002.png`... en la carpeta de esa
grabación. La carpeta contiene el vídeo, la transcripción y las capturas.

### Transcribir una grabación

1. Graba un vídeo con voz.
2. Al terminar, RECREC detecta el idioma automáticamente y transcribe. No hay
   diálogo de idioma.
3. RECREC ejecuta Hex, guarda `<vídeo>.txt` y `<vídeo>.mp4.json` en la misma
   carpeta del vídeo (junto a las capturas), y sube el JSON al bucket.
4. El visor agrupa el texto en bloques de 5 segundos (o de 2-3 segundos si
   hay mucho texto) y muestra el tiempo al lado de cada bloque. Puedes pulsar
   un bloque para saltar a ese momento, buscar una palabra y usar **Copiar con
   tiempos** o **Copiar texto**.

La primera transcripción descarga Parakeet v3 (unos 739 MB), el modelo que
detecta el idioma. Es una descarga única; después funciona sin conexión.

> RECREC activa automáticamente el Lab de Hex **Timestamps in API
> transcripts**, necesario para los tiempos por palabra. No hace falta que lo
> actives a mano.

---

> Las grabaciones largas se dividen automáticamente en fragmentos de unos
> cinco minutos antes de llamar a la API local de Hex. Así se evita el límite
> local de tamaño de petición (HTTP 413, resource-exhausted), que no es una
> cuota de uso. Hex sigue siendo gratis e ilimitado.

## 5. Problemas frecuentes

| Síntoma | Causa probable | Solución |
|---|---|---|
| R2 responde 401/403 al subir | Credenciales S3 incorrectas o el token no incluye el bucket | Revisa Access Key, Secret y el scope del token R2 |
| La subida da 403 `SignatureDoesNotMatch` | El Access Key y el Secret ya no pertenecen al mismo token R2 | Crea un token R2 nuevo en Cloudflare, pégalo en **Configure connection...** y pulsa **SUBIDAS → Reintentar pendientes** |
| Hex responde 413 `resource-exhausted` | Es el límite local de tamaño de una petición, no una cuota | Actualiza RECREC: divide el audio en fragmentos de 5 minutos y une los tiempos; Hex sigue siendo ilimitado |
| La subida manual supera los 100 MB | Límite de petición del panel | Usa **720p** o **480p**, o divide el vídeo |
| La subida manual no puede leer el archivo | Códec que el navegador no puede decodificar | Usa Original si es MP4/WebM, o convierte el archivo a MP4 H.264 |
| El visor da 404 | Public URL incorrecta o el panel no está desplegado | Copia la URL del proyecto Pages/Worker, sin `/` final |
| El panel da 500 `reading 'get'` | Falta el binding R2 `BUCKET` | Añádelo en Pages/Worker y vuelve a desplegar |
| El login del panel da 401 | La contraseña cambió | Abre **Open admin panel** y usa la contraseña actual o **New password** |
| El vídeo da 410 | Está desactivado o eliminado | Actívalo de nuevo desde el panel |
| El botón Audio to text está desactivado | Hex no está instalado o no está en el PATH | Instala Hex y comprueba `hex --version` |
| La transcripción tarda | El modelo se está descargando o el vídeo es largo | Espera; el visor se actualiza solo |
| El vídeo tarda en abrir en el visor | El archivo es grande o la conexión es lenta | Activa **Optimize uploads for web (720p)** e instala ffmpeg; vuelve a subir el vídeo |
| No aparece el botón Edit | El vídeo está desactivado o eliminado | Actívalo primero |
| El token de Cloudflare falla | Es un token de cuenta, no de usuario | Usa el enlace **Create token...** de la app |

---

## 6. Seguridad y buenas prácticas

- **Mantén el bucket privado.** No actives R2.dev public access. El panel sirve
  los vídeos y los transcripts.
- Usa un token R2 dedicado, con permiso **Object Read & Write** y limitado al
  bucket `recrec`.
- El token de API de Cloudflare del setup automático solo se usa durante la
  creación. Puedes revocarlo en Cloudflare cuando termine.
- La contraseña del panel se guarda en los ajustes de RECREC y como hash en
  `_admin/auth.json`. Rótala con **New password** si la compartiste.
- Los vídeos desactivados o eliminados devuelven 410, y su transcripción
  devuelve 404.
- Hex ejecuta el modelo en tu equipo; el audio no se sube a Cloudflare.
- **Optimize uploads for web** usa ffmpeg y crea una copia 720p para el visor;
  el original local no se modifica. Los clips del editor se publican como
  vídeos activos y se pueden desactivar o borrar desde el panel. La calidad
  (resolución, FPS, bitrate y códecs) se guarda en un sidecar
  `<clave>.meta.json` junto al vídeo y se muestra en el panel y el visor.

---

## 7. Enlaces útiles

- Releases de RECREC: <https://github.com/dyyys0ft/RECREC/releases/latest>
- Cloudflare R2: <https://dash.cloudflare.com/?to=/:account/r2>
- Tokens de API de Cloudflare:
  <https://dash.cloudflare.com/profile/api-tokens>
- Documentación de Cloudflare para crear tokens:
  <https://developers.cloudflare.com/fundamentals/api/get-started/create-token/>
- Hex: <https://anoma.ly/hex> · <https://github.com/anomalyco/hex>
- Panel de RECREC: `https://tu-proyecto.pages.dev/admin`

> Las capturas de Cloudflare de esta guía proceden de la documentación oficial
> de Cloudflare y se incluyen como referencia visual.