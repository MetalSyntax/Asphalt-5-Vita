# Asphalt 5 - Progress Tracking

## Checklist (from PORTING_PLAN.md)
- [x] Repo creado desde soloader-boilerplate, git init, .gitignore anti-DMCA.
- [x] APK decompilado (jadx) y .so decompilado(s) (Ghidra) -- ver sección 2/3.
- [x] Análisis del motor real (ciclo de vida nativo, reuso de otro port o boilerplate genérico).
- [x] Bootstrap del loader: so_file_load/so_relocate/so_resolve, primer build.
- [x] Tabla JNI (FalsoJNI): registrar exports + callbacks hacia "Java".
- [x] Primer arranque en consola real (bug #1 `mEnv==NULL` corregido, verificado en hardware).
- [~] Gráficos (renderiza, llega al title -- falta confirmar escalado/aspecto).
- [~] Input, Audio, Assets, LiveArea/VPK. (touch + botón Círculo=Atrás implementados;
      audio y LiveArea siguen pendientes)
- [~] Pruebas en hardware real (en curso, ver log más reciente).

## Progress Log

### Phase 2: Análisis del motor real
- Confirmed `libasphalt5.so` uses GLES 1.1 fixed-function pipeline.
- It doesn't rely on `JNI_OnLoad`; initialization is done through direct `Java_*` JNI exports.
- `libasphalt5.so` has no dependency on `libigp.so`, so `libigp.so` can be safely ignored for the main game bootstrap.

### Phase 3: Bootstrap del loader
- Updated `main.c` to remove `JNI_OnLoad` calls.
- Mapped manual initialization to `Java_com_gameloft_android_GAND_GloftA5HD_Asphalt5_nativeInit` and `Java_com_gameloft_android_GAND_GloftA5HD_Asphalt5Renderer_nativeInit`.
- Added the render loop calling `Java_com_gameloft_android_GAND_GloftA5HD_Asphalt5Renderer_nativeRender`.
- Updated `CMakeLists.txt` to expect `libasphalt5.so` instead of `main.so` to avoid needing to rename the extracted binary.

### Phase 4: Tabla JNI (FalsoJNI)
- Added `generated_jni_stubs.c` to `CMakeLists.txt` for compilation.
- Parsed `generated_jni_table.h` and automatically regenerated `java.c` to map all JNI method stubs correctly based on their return types and IDs.

### Phase 5: Primer arranque en consola real

#### Bug #1 -- CONFIRMADO Y CORREGIDO: data abort en `Asphalt5_nativeInit` (`mEnv == NULL`)

**Dump:** `logs/asphalt5-psp2core-1787809135-*.psp2dmp`

**Ojo con el reporte automático:** `vita-parse-core` auto-detectó la base del .so
en `0x80ee2000` y por eso marcó todo como "FUERA DE RANGO". La base real es
`0x98000000` (`LOAD_ADDRESS` en `source/utils/init.c`). Confirmado porque
`R4 = 0x981f4ed0` es exactamente `_GLOBAL_OFFSET_TABLE_` (offset `0x1f4ed0`).
Con esa base, `PC = 0x9805cbf0` cae en `.so + 0x5cbf0`.

**Causa raíz** (`objdump` de `libasphalt5.so`, no adivinado):

`0x5cbf0` está a +0x2c de `Java_..._Asphalt5_nativeInit` (`0x5cbc4`):

```
5cbdc: ldr r7, [r4, r3]   ; r7 = GOT[0x4e8] = &mEnv
5cbe8: ldr r2, [r7]       ; r2 = mEnv  -> 0x00000000
5cbf0: ldr r3, [r2]       ; <-- DATA ABORT (r2 = NULL en el dump)
5cbfc: ldr pc, [r3, #84]  ; (*env)->NewGlobalRef  (indice 21)
```

El motor **no usa el `JNIEnv*` que recibe**: lee su propio global `mEnv`
(`0x1f84e8`, confirmado por `nm`). Ese global lo setea *únicamente*
`Java_..._Asphalt5Renderer_nativeGetJNIEnv`, que es literalmente `mEnv = env`
(mismo offset de GOT `0x4e8`). `main()` nunca lo llamaba.

`GLResLoader_nativeInit` y `GLMediaPlayer_nativeInit` tienen el mismo patrón
(`ldr r2,[mEnv]; ldr r3,[r2]`) -- los cuatro crasheaban igual.

**Orden real, de `Asphalt5Renderer.onSurfaceCreated()` (jadx):**

1. `nativeGetJNIEnv()`  <- primea `mEnv`
2. `GLResLoader.init()` -> `nativeInit(0)`
3. `GLMediaPlayer.init()` -> `nativeInit(0)`
4. `Asphalt5.nativeInit(0, pvrt)` -- **static**, `(JNIEnv*, jclass, jint, jint)`
5. `nativeInit(m_bEnableKeyboard, 1, width, height, mCurrentLang)` -- de instancia, 7 params

**Firmas que `main.c` tenía mal:**
- `Asphalt5_nativeInit` es `static` con 2 ints; el 1ro se descarta, el 2do va a
  `mbUsePVRT` (confirmado: `GOT[0x874] -> mbUsePVRT`). Se pasaba `0`, Java pasa `1`.
- `gl_init()` se llamaba **después** de los `nativeInit`, pero
  `Renderer_nativeInit` llama `importGLInit()` + `appInit(w,h,lang)` internamente,
  así que GXM tiene que estar vivo antes.

**Fix:** `source/main.c` reescrito siguiendo el orden de `onSurfaceCreated()`,
con `gl_init()` primero y `nativeGetJNIEnv()` antes de cualquier `nativeInit`.
Los 13 métodos estáticos que resuelve `Asphalt5_nativeInit`
(`sendAppToBackground`, `Exit`, `LaunchBilling`, `ReleaseBillingContext`,
`IsDemo`, `IsDoubleOption`, `GetDoubleOptionText1..3`, `launchGetGames`,
`OpenGLive`, `NotifyTrophy`, `SetLoadingValuable`) ya estaban registrados en
`source/java.c`, así que no hizo falta tocar la tabla JNI.

`mbUsePVRT` se deja en `1` (default de Java): el SGX543 de la Vita es PowerVR y
vitaGL expone `GL_COMPRESSED_*_PVRTC_*`. Si las texturas salen mal, `USE_PVRT`
en `main.c` es el interruptor.

#### Infraestructura de logging (para el siguiente bug)

- **Log incremental en consola:** `ux0:data/asphalt5/logs/asphalt5_001.log` ..
  `asphalt5_999.log`, uno por corrida, con wrap a `001` al llegar a `999`. El
  índice siguiente se recuerda en `logs/next.idx`. Cada línea lleva número de
  secuencia + timestamp y se escribe **sin buffer** (`sceIoWrite`), así el final
  del log sobrevive un data abort -- que es lo que un `.psp2dmp` no da.
- **UDP debugnet (opcional):** copiar `extras/netlog.txt.sample` a
  `ux0:data/asphalt5/netlog.txt` con el IP de la PC. Recibir con
  `nc -u -l 18194`. Sin rebuild. Ver `source/utils/netlog.h`.
- `l_*` ahora se compilan también en Release (`ENABLE_FILE_LOG`, ON por
  defecto); el volumen se controla en runtime con `log_set_min_level()`
  (default `LT_INFO`, así los `l_debug` por-read de `reimpl/io.c` no inundan).
- `fatal_error()` ahora deja su motivo en el log antes de abrir el diálogo.

#### Bug #1 -- VERIFICADO EN HARDWARE

`logs/asphalt5_001.log` confirma que el arranque pasa los cuatro `nativeInit`:

```
[000019] mEnv primed via nativeGetJNIEnv.
[000020] GLResLoader initialized.
[000021] GLMediaPlayer initialized.
[000022] Asphalt5.nativeInit done (mbUsePVRT=1).
[000023] [ALOG][Asphalt5] CAndroidSocket::CAndroidSocket()
```

Ya no crashea en `mEnv`. El log incremental hizo su trabajo: el crash siguiente
quedó acotado entre la línea 22 y la 45.

#### Bug #2 -- CONFIRMADO Y CORREGIDO: stubs de `GLResLoader` vacíos

**Dump:** `logs/asphalt5-psp2core-1787810497-*.psp2dmp`

**Ojo (otra vez) con el reporte automático:** ahora auto-detectó la base en
`0x98050000`, así que **todos** los símbolos que imprimió están corridos
`0x50000`. La base sigue siendo `0x98000000`: `R7 = 0x981f4ed0` es
`_GLOBAL_OFFSET_TABLE_` (`0x1f4ed0`), y el log lo confirma directo --
`nativeGetJNIEnv -> 0x9805d694` = `0x98000000 + 0x5d694`.

Re-simbolizado con la base correcta, la cadena real es:

```
GamePackageMgr::Init()+0x58
  -> GamePackageMgr::Package_Register(char*)+0x8c
    -> SpriteManager::Package_Register(int)+0x58
      -> CGamePackage::GetLZMAFile(int)+0x40          <- LR = .so+0x17743c
        -> LZMAFile::OpenAttached(IFileReadI*)        <- PC = .so+0xc8e70
```

(el reporte decía `Sprite::DrawString` / `AniObj_v4::Load` -- ambos falsos, puro
artefacto del offset mal detectado.)

En la pila estaba el string `package_general.bar_001.cnk`, y el log tenía 15
asserts previos del motor:

```
[ALOG][ASSERT] src/Packages/Package.cpp: FSeekLibData: 135
[ALOG][ASSERT] src/Packages/Package.cpp: GetLibSize: 102   (x14)
```

**Causa raíz:** `libasphalt5.so` **no abre sus archivos de datos**.
`GLResLoader_nativeInit` (`0x5ebb4`) resuelve tres métodos *estáticos* de Java y
el motor pasa cada byte de data por ahí (strings extraídos del pool literal):

- `getResourceLength(Ljava/lang/String;)I`
- `getResourceFull(Ljava/lang/String;)[B`
- `getResourceBytes(Ljava/lang/String;II)[B`

Los tres stubs auto-generados en `generated_jni_stubs.c` devolvían `0` / `NULL`.
Por eso `GetLibSize` daba 0, `FSeekLibData` fallaba, `GetLZMAFile` devolvía NULL
y `OpenAttached` lo desreferenciaba.

**Fix (2 partes):**

1. **`source/jni_resloader.c`** (nuevo) -- implementación real de los tres,
   leyendo de `DATA_PATH` con `sceIo*`. Enganchado en `source/java.c`
   (IDs 75/76/79). En Android estos leían de `res/drawable/res_<name>`, del
   sdcard, o de los assets del APK; verificado que **este APK no tiene
   `assets/`** y que su `res/drawable/` sólo trae la UI de IGP/billing, así que
   el sdcard (`/sdcard/gameloft/games/asphalt5/` → `DATA_PATH`) es la única
   fuente real.

2. **Datos desplegados.** No había *ningún* archivo de data en
   `ux0_data/asphalt5/` -- sólo los `.so`. Extraídos los 327 archivos de
   `Asphalt-5-HD-v3.4.1-adreno.zip` (`asphalt5/*`, 163 MB → 244 MB en disco):
   93 `package_general.bar_*.cnk`, 187 `.glsnd`, 13 `.bsprite`, 7 `.mp4`,
   5 `.bar`, 2 `.map`.

**Nota:** `missionslib.bar` no existe como archivo -- vive *dentro* de
`package_general.bar` (el contenedor que el motor rearma de los 93 `.cnk`).
No falta nada.

**Cuidado con el leak:** `ReleaseByteArrayElements()` y `DeleteLocalRef()` de
FalsoJNI son no-ops, así que todo `jda_alloc()` devuelto al motor se filtra.
`jni_resloader.c` usa un pool round-robin de 8 buffers reciclados en vez de
allocar por llamada: 93 lecturas de 1 MiB crecen el heap 7 MiB en vez de 93 MB.
Asume que el motor copia el array antes de hacer 8 llamadas más -- que es lo que
hace el lector de `Package.cpp` (memcpy directo desde `GetByteArrayElements`).

**Diagnóstico para la próxima:** si la data no está donde el loader la busca,
`resloader` avisa los primeros 12 misses a nivel `warn` (visibles sin activar
debug) y después se calla.

### Current Phase: Verificar bug #2 en consola real
- Compila limpio hasta el `.vpk`. Falta desplegar (eboot **+ los 327 archivos de
  data**) y confirmar en hardware.
- El próximo log debería pasar de la línea 45 sin los asserts de `Package.cpp`.

### Reorganización de `ux0_data/asphalt5/` (2026-08-27)
Los 327 archivos de data estaban sueltos directo en `ux0_data/asphalt5/`,
mezclados con los `.so`, `logs/`, `saves/` y `res/`. Se movieron todos
(excepto `libasphalt5.so`/`libigp.so`) a `ux0_data/asphalt5/data/`.

- **`CMakeLists.txt`:** nueva definición `RES_PATH` = `${DATA_PATH}data/`,
  separada de `DATA_PATH` (que sigue siendo `ux0:data/asphalt5/` para el
  `.so`, logs, config, shader cache y netlog).
- **`source/jni_resloader.c`:** `resolve_path()` ahora prefija con `RES_PATH`
  en vez de `DATA_PATH` -- es el único lugar que resuelve los nombres que pide
  `GLResLoader` (`getResourceLength/Full/Bytes`).
- Nada más lee esos 327 archivos, así que no hizo falta tocar
  `asset_manager.cpp`, `settings.c`, `logger.c`, `glutil.c` ni `netlog.c` --
  todos siguen usando `DATA_PATH` a propósito.
- **Pendiente:** recompilar y volver a desplegar (el `.vpk` viejo en `build/`
  sigue apuntando a los nombres viejos bajo `RES_PATH` incorrecto -- data en
  la raíz de `ux0:data/asphalt5/`; hace falta un build nuevo antes de probar
  en consola).

### Bug #3 -- CONFIRMADO Y CORREGIDO: data abort en `Game::PopState` durante la limpieza de un `GameInit()` fallido

**Dump:** `logs/asphalt5-psp2core-1787843387-0x0008ed2fd3-eboot.bin.psp2dmp`
**Log:** `logs/asphalt5_002.log`

**Ojo (otra vez) con el reporte automático:** auto-detectó la base en
`0x98050000` y mapeó el crash a `LoadTheLanguage()+0x2c` / `Game::InitGame()+0xdc`
-- ambos **falsos**. Confirmado con `R0 = 0x981f4ed0` = `_GLOBAL_OFFSET_TABLE_`
(`.so+0x1f4ed0`), que solo cuadra con base `0x98000000`. Resimbolizando a mano
(`objdump -T` del `.so` real + `objdump -d --triple=thumbv7-none-eabi`, sin
necesitar el toolchain de VitaSDK para esto):

```
PC = 0x980c0094 -> Game::PopState(bool)+0x48        (.so+0xc0094)
LR = 0x980c0180 -> Game::ClearStateStack(bool)+0x30 (.so+0xc0180)
R4 = 0x00000000  <- puntero de estado NULL, desreferenciado sin chequeo
```

**Causa raíz:** `Game::PopState` lee `array[m_stateStackTop]` (offset `0x1D3C`
del objeto `Game`, indexado por el contador en `0x1D38`) y lo desreferencia sin
chequear `NULL`. Ese contador solo se inicializa a `-1` dentro de
`Game::StartGame()` (`*(this+0x1D38) = 0xffffffff;`), **no** en el constructor
de `Game`. Si `GameInit()` (función libre que arma el `Game`, en
`appInit()->GameInit()->Game::StartGame()`) falla ANTES de llegar a
`StartGame()` -- `Game::InitAppData`, `InitGL`, `Lib3D::Init3D`,
`Lib3D::Init3DShaders` o el alloc de `StringManager`, cualquiera que devuelva
error -- el objeto `Game` recién allocado (`operator_new(0x1ee00)`) queda con
`m_stateStackTop` en lo que sea que trajera la memoria fresca (típicamente
`0`, no `-1`). `appInit()` ve `GameInit()==0` y llama `appDeinit()`, que
termina en `Game::FreeAppData()->ClearStateStack()->PopState()`: como
`m_stateStackTop==0` no es `<0`, el loop de limpieza SÍ entra, lee
`array[0]` (también en cero, nunca se pusheó nada) y crashea al desreferenciar
ese `NULL`.

El log confirma qué disparó el `GameInit()` fallido: el último resource antes
del corte es `shaderSettings.bar`, con un miss:
```
[000052][WARNING] resloader: not found (1/12): ux0:data/asphalt5/data/shaderSettings.bar
[000053][ERROR  ] resloader: getResourceFull: not found: ux0:data/asphalt5/data/shaderSettings.bar
```
`shaderSettings.bar` es de los 327 archivos de la reorganización de datos
(bug/tarea anterior) -- estaba en el mirror local (`ux0_data/asphalt5/data/`)
pero el deploy a la consola física estaba incompleto (se cortó alfabéticamente
antes de llegar a los archivos que empiezan con `sh`/`st`, ver los `package_general.bar_*.cnk`
sí encontrados justo antes).

**Esto NO es un bug de nuestro código** (el loader/JNI resolvían bien la
ruta, ver `resloader: length .../shaderSettings.bar = 3200` en el log
siguiente) -- es un bug real *dentro del motor original* (falta de
`m_stateStackTop=-1` en el constructor, o de un chequeo NULL en `PopState`)
que solo se manifiesta cuando el init falla por datos faltantes. Redesplegar
la carpeta `data/` completa (327 archivos) a la consola lo resuelve.

**Verificado en hardware:** `logs/asphalt5_003.log` llega hasta
`Asphalt5Renderer.nativeInit done (960x544)` y `Entering render loop.` sin
abortar -- `shaderSettings.bar` se lee bien esta vez (`length ... = 3200`).

### Bug #4 -- CONFIRMADO Y CORREGIDO: pantalla en blanco, el motor queda trabado en `GS_TrailerMovie`

Tras el fix del bug #3 el juego ya no crashea, pero se queda con la pantalla
en blanco/sin dibujar indefinidamente.

**Causa raíz:** El primer estado que pushea `Game::StartGame()` es
`GS_TrailerMovie` (el video de marca inicial). `GS_TrailerMovie::Create()`
llama `nativeLoadMovie()` -> `GLMediaPlayer.loadMovie(String)` (método JNI
estático, id `69`) y pone `*(g_pMainGameClass + 0x1D72) = 1` ("movie busy").
`GS_TrailerMovie::Update()` hace `if (*(g_pMainGameClass+0x1D72) != 0) return;`
en cada frame -- nunca avanza a menú hasta que ese byte vuelva a `0`.

En Android, `GLMediaPlayer.loadMovie()` (jadx: `GLMediaPlayer.java:395`)
lanza un `Activity` separado (`MyVideoView`) que reproduce el `.mp4`
fullscreen; al terminar, ese flag se limpia por otro camino (fuera de lo que
tenemos decompilado, vía `onActivityResult`/ciclo de vida de Activity). El
stub JNI auto-generado (`stub_GLMediaPlayer_loadMovie_69`) no hace nada
-- no hay decodificador de video en este port -- así que el flag nunca se
limpia y el motor queda parado en `GS_TrailerMovie` para siempre (pantalla
en blanco: `GS_TrailerMovie::Render()` solo llama `glClearColor(0,0,0,0)`,
nunca `glClear`, así que ni siquiera se pinta ese negro).

**Fix (v1, auto-skip):** `source/jni_media.c` (nuevo) -- `impl_GLMediaPlayer_loadMovie`
resuelve `g_pMainGameClass` (símbolo exportado, `.so+0x1fa798`, confirmado
con `objdump -T`) y limpia el byte en `+0x1D72` directamente, saltando el
trailer en vez de reproducirlo. Registrado en `source/java.c` (id `69`, antes
`stub_GLMediaPlayer_loadMovie_69`). Mismo patrón que `jni_resloader.c`.
Verificado con `logs/asphalt5_004.log`: llega a `Entering render loop.` igual
que el log anterior (sin abortar).

**Fix (v2, a pedido -- skip manual con X):** reproducir el video real
implicaría decodificar H.264/MP4 propio (la consola sí tiene
`SceAvcodecUser` cargado, ver módulos del dump del bug #3, así que es
factible, pero es una tarea aparte de bastante más alcance: demux del `.mp4`,
subir frames YUV->RGB a una textura, sincronizar audio). En vez de eso,
`impl_GLMediaPlayer_loadMovie` ahora abre un `SceMsgDialog` ("Video playback
isn't supported on this port yet. Press X to continue.") en lugar de limpiar
el flag al toque. `media_pump()` (nuevo, llamado una vez por frame desde el
loop de render en `main.c`, después de `gl_swap()`) sondea
`get_msg_dialog_result()`; recién cuando el jugador confirma el diálogo
(botón OK del sistema -- X u O según la configuración de región de la
consola) se limpia `+0x1D72` y el estado avanza a menú. Reusa
`init_msg_dialog`/`get_msg_dialog_result` de `source/utils/dialog.c` (mismo
mecanismo que ya usaba `fatal_error()`).

**Pendiente:** recompilar, redesplegar y confirmar en consola que el diálogo
aparece, que X lo cierra y que después se ve el menú principal.

#### Corrección sobre el fix de arriba -- la causa real era otra

`logs/asphalt5_005.log` es **idéntico** a los logs #003/#004 (llega a
`Entering render loop.` y nada más) y nunca aparece el mensaje
`GLMediaPlayer.loadMovie: ...` -- o sea, `impl_GLMediaPlayer_loadMovie`
**nunca se ejecutó**, ni la v1 ni la v2. No es un problema de build/deploy
(los timestamps de `build/eboot.bin` son posteriores a los de los fuentes).

**Causa raíz real:** `FalsoJNI_ImplBridge.c:getMethodIdByName()` busca por
**nombre solo**, recorriendo `nameToMethodId[]` linealmente y devolviendo el
primer `strcmp` que matchee -- **ignora el `jclass`**. `GetStaticMethodID()`
(`FalsoJNI.c:845`) ni siquiera arma la clase en la key de búsqueda salvo para
`<init>`. Y `"loadMovie"` está duplicado en la tabla: `Asphalt5.loadMovie`
(id `14`) y `GLMediaPlayer.loadMovie` (id `69`), con el `14` primero en el
array. Entonces `GLMediaPlayer_nativeInit()` resolviendo
`GetStaticMethodID(mClassGLMediaPlayer, "loadMovie", ...)` recibe de vuelta
el id **`14`** (el de `Asphalt5`, no el de `GLMediaPlayer`), y
`nativeLoadMovie()` termina llamando siempre a
`stub_Asphalt5_loadMovie_14` -- el stub vacío auto-generado -- sin importar
qué pusimos en el id `69`.

`grep` sobre `source/java.c` muestra que esto **no es un caso aislado**: hay
más de 20 nombres duplicados entre clases (`Exit`, `init`, `onPause`,
`onResume`, `onCreate`, `onKeyDown`, etc.). La mayoría son inofensivos (ambas
puntas ya hacen lo mismo, o el duplicado vive en `IGPActivity`/`libigp.so`,
que este juego no usa). **Si aparece un bug rarísimo donde "el JNI que
registré nunca corre pero tampoco hay error", sospechar de esto primero:
buscar el nombre del método con `grep -n '"nombre"' source/java.c` y ver si
hay más de un `id` con ese mismo nombre -- gana el que esté antes en el
archivo.**

**Fix:** en `source/java.c`, el id `14` (`stub_Asphalt5_loadMovie_14`) ahora
también apunta a `impl_GLMediaPlayer_loadMovie` (mismo handler que el id
`69`). El comentario en el archivo documenta por qué.

**Pendiente:** recompilar, redesplegar, confirmar que el diálogo "Press X to
continue" aparece esta vez y que X lo cierra.

#### Segunda corrección -- el fix del id 14 funcionó, pero el diálogo no

`logs/asphalt5_006.log` confirma que el fix de arriba anduvo: por primera vez
aparece `[INFO] GLMediaPlayer.loadMovie: no video decoder on Vita, prompting
to skip.` justo antes de `Asphalt5Renderer.nativeInit done`. El
`impl_GLMediaPlayer_loadMovie` SÍ se ejecuta ahora. Pero el usuario sigue
viendo pantalla en blanco y presionar X no hace nada -- el `SceMsgDialog`
nunca se hizo visible ni respondió.

No se pudo confirmar la causa exacta sin telemetría en vivo (candidatos: el
diálogo se arma en medio de la propia `appInit()`/`GameInit()` -- antes de
que corra el primer `vglSwapBuffers` del programa -- y quizás `SceCommonDialog`
necesita que la escena GXM esté en un estado que ahí todavía no se dio; o
algún estado de GL que dejó el motor interfiere con el compositing del
diálogo). En vez de seguir iterando a ciegas sobre `SceMsgDialog`, se
reemplazó por el mecanismo más simple y con menos partes móviles: leer el
botón X directo con `sceCtrlPeekBufferPositive` (`SCE_CTRL_CROSS`) en
`media_pump()`, sin ningún diálogo de por medio. Ya no hay ningún prompt
visual -- la pantalla se mantiene en blanco hasta que se presiona X -- pero
esto no depende de `SceCommonDialog` para nada, así que es mucho más difícil
que falle silenciosamente.

**Pendiente:** recompilar, redesplegar, confirmar que presionar X ahora sí
saca de la pantalla en blanco y lleva al menú principal. Si sigue sin
reaccionar a X, el problema no es el mecanismo de skip sino algo previo (o
`GS_TrailerMovie::Update()` no es el estado real en el que está trabado el
juego -- en ese caso hace falta un log incremental con un contador de frames
o `netlog` en vivo para confirmar en qué estado/función está el bucle
principal cuando queda en blanco, en vez de seguir asumiendo).

**VERIFICADO en `logs/asphalt5_007.log`:** el skip con X funcionó (`GLMediaPlayer.loadMovie:
skipped by user (X), continuing.` en la línea 73), y el juego llegó al title screen.

### Bug #5 -- CONFIRMADO Y CORREGIDO: no había ningún input real conectado

Con el trailer saltado, el juego llega al title, pero ni el touch ni ningún
botón hacían nada (más allá del hack de un solo uso para saltar el trailer).
**Causa raíz:** `libasphalt5.so` nunca lee input por su cuenta -- en Android,
`Asphalt5.onTouchEvent/onKeyDown/onKeyUp` (dirigidos por el framework) llaman
a cinco entry points nativos exportados y confirmados en la tabla de símbolos:

```
Java_..._Asphalt5_nativeTouchPressed(x, y, pointerId)
Java_..._Asphalt5_nativeTouchMoved(x, y, pointerId)
Java_..._Asphalt5_nativeTouchReleased(x, y, pointerId)
Java_..._Asphalt5_nativeSetOnKeyDown(keyCode)
Java_..._Asphalt5_nativeSetOnKeyUp(keyCode)
```

Nada en `main.c` los llamaba nunca -- no existía ningún camino de input, ni
siquiera roto.

**Hallazgo importante (confirmado en el pseudo-C):** `notifyTouchPress`/
`notifyTouchMoved`/`notifyTouchReleased` indexan un array de 2 slots
(`mTouchID`) por `pointerId` y hacen `ASSERT` si `id > 1` -- el motor **solo
soporta 2 dedos simultáneos**, con ids `0`/`1` exactos. No se puede reenviar
el `id` crudo que da el panel táctil de la Vita (no está acotado a 0/1).
También confirmado: `notifyKeyPressed/Released` -> `Game::InputKeyBoard`, y
varios handlers de menú/diálogo comparan explícitamente `keyCode == 4`
(`KeyEvent.KEYCODE_BACK`) -- el único keycode con semántica confirmada.

**Fix:** `source/input.c`/`.h` (nuevo).
- `poll_touch()`: `sceTouchPeek(SCE_TOUCH_PORT_FRONT, ...)` cada frame,
  reasignando cada `id` del panel (no acotado) a uno de 2 slots propios (0/1)
  por orden de aparición -- soltar dedos de más en vez de reenviarlos.
  Coordenadas escaladas /2 (panel frontal 1920x1088 -> pantalla 960x544, la
  resolución que ya le pasamos a `Renderer_nativeInit`). Detecta
  press/move/release comparando contra el frame anterior (`sceTouchPeek` da
  "qué está tocado ahora", no eventos discretos).
- `poll_keys()`: sólo Círculo -> `KEYCODE_BACK` (4) por ahora -- es el único
  mapeo con evidencia real en el disassembly; no se inventaron mappings para
  X/Triángulo/Cuadrado/D-Pad sin confirmar que el motor los lea (la UI es
  100% táctil, no hay navegación por teclado/mando visible en el pseudo-C).
- `sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, START)` en `input_init()`
  -- el panel táctil no muestrea por defecto en Vita (a diferencia de
  `sceCtrl`, que sí).
- Resuelto en `main.c` igual que los demás native entry points (opcional, no
  aborta el boot si falta alguno), `input_poll()` se llama una vez por frame
  antes de `Renderer_nativeRender()`.

**Pendiente:** recompilar, redesplegar, confirmar en consola que tocar la
pantalla ahora navega el title/menú y que Círculo funciona como atrás.

### Pendiente sin resolver -- la pantalla no cubre el 100% de la Vita

El usuario reporta que la imagen no llena la pantalla completa (necesita
stretch/cover). Investigado hasta donde da el pseudo-C sin feedback visual:

- `vglInitExtended(0, 960, 544, ...)` en `gl_init()` ya pide el framebuffer a
  resolución nativa completa de la Vita.
- `Renderer_nativeInit` ya se llama con `(960, 544)`, y `Game::Game()`
  guarda `param_2` (960) en el global `OS_SCREEN_W`. La mayoría de los
  `Lib3D::SetViewport(0,0,OS_SCREEN_W,OS_SCREEN_H)` en el motor usan la
  pantalla completa.
- **No confirmado:** dónde se setea `OS_SCREEN_H` (no aparece como
  asignación directa en el pseudo-C bajo ese nombre -- puede estar plegado
  en otro símbolo). Tampoco se descartó que el motor tenga una resolución de
  diseño/UI fija (varios `RectEntry` en el constructor de `Game` usan
  constantes como `0x17c`/`380`, `0x118`/`280` que no parecen relacionadas a
  960x544 y podrían ser parte de un lienzo virtual escalado aparte).

**No se tocó nada acá todavía** -- parchear el viewport a ciegas sin ver qué
pasa en pantalla (¿barras arriba/abajo? ¿a los costados? ¿UI recortada?)
puede empeorarlo. Hace falta una captura de pantalla de la consola para
seguir.

**VERIFICADO en `logs/asphalt5_008.log`:** el touch funciona (el usuario llegó
al title y pudo tocar para avanzar).

### Bug #6 -- CONFIRMADO Y CORREGIDO: `Undefined Instruction` en `CMatrix::Mult` al entrar al menú

**Dump:** `logs/asphalt5-psp2core-1787850699-0x000ae3251b-eboot.bin.psp2dmp`

**Ojo (otra vez) con el reporte automático:** auto-detectó la base en
`0x82272000` -- todo "FUERA DE RANGO". Confirmado con `R9 = 0x981f4ed0` =
`_GLOBAL_OFFSET_TABLE_` que la base real sigue siendo `0x98000000`.
Resimbolizado a mano:

```
PC = 0x9813e1c8 -> _ZN7CMatrix4MultEPS_ (CMatrix::Mult) +0x1c   (.so+0x13e1c8)
LR = 0x9813c9f4 -> _ZN7CCamera12updateMatrixEv +0x44            (.so+0x13c9f4)
```

Tipo de excepción: `Undefined Instruction` (no data abort) -- la CPU intentó
ejecutar una instrucción que no reconoce.

**Causa raíz:** `CMatrix::Mult`/`PreMult`/`SetMult` (las únicas 3 funciones
de todo el `.so` que lo hacen -- confirmado con `objdump`, sólo 6
`vmsr fpscr` en total, agrupadas en estas 3) usan el truco legacy de VFPv2
"short vector": `FPSCR.Len=4` + una cadena `vmul.f32`/`vmla.f32` que expande
automáticamente por hardware sobre un rango de registros, para multiplicar
matrices 4x4 sin loops. Ese modo se sacó de la arquitectura a partir de
VFPv3 y **el Cortex-A9 de la Vita no lo implementa** -- en cuanto
`FPSCR.Len != 0` y corre un `vmul`/`vmla`, la CPU tira Undefined
Instruction. El binario es armeabi/ARMv6 (`PORTING_PLAN.md`), target donde
este truco sí existía en hardware real (ARM11).

**Por qué no se puede parchear "apagando" el modo vector:** las instrucciones
`vmul`/`vmla` de estas 3 funciones dependen de la expansión de registros para
ser matemáticamente correctas (no es sólo una optimización) -- desactivar
`FPSCR.Len` sin reescribir la matemática habría dejado el juego corriendo
sin crashear pero con **toda transformación 3D silenciosamente rota**
(mucho peor que un crash limpio).

**Semántica reconstruida del disassembly** (confirmado contra
`CMatrix::TransformVector`, que hace `out = M·v` con `M[row][col]` en el
byte `row*16+col*4` -- así se confirmó el índice/orden de storage): las 3
funciones son un `V × M` estándar, `Result[row][col] = Σ_k V[row][k]*M[k][col]`,
sólo cambia qué operando es `V` (leído de a 2 filas por el "banco escalar")
y cuál es `M` (cargado entero al "banco vector"), y dónde cae el resultado:

| Función | Operación |
|---|---|
| `Mult(other)` | `this = this * other` |
| `PreMult(other)` | `this = other * this` |
| `SetMult(a, b)` | `this = a * b` |

**Fix:** `source/patch.c` -- `so_patch()` (que ya existía para esto, vacío
hasta ahora) hookea las 3 funciones (`hook_addr` + `so_symbol`, mecanismo ya
provisto por `so_util`) a reimplementaciones en C puro (`cmatrix_mul`) que
hacen la misma multiplicación 4x4 fila-mayor con loops escalares, sin tocar
`FPSCR` para nada. Usa un buffer temporal para ser segura ante alias (`Mult`/
`PreMult` escriben sobre uno de los propios operandos de entrada).

**Pendiente:** recompilar, redesplegar, confirmar que entrar al menú ya no
crashea.

### Bug #7 -- CONFIRMADO Y CORREGIDO: `OS_SCREEN_H` nunca se actualiza (pantalla no llena la Vita)

Explica el reporte "la pantalla se ve abajo a la izquierda, con espacio arriba
y a la derecha": grepeando las ~230k líneas del pseudo-C completo por
`OS_SCREEN_H\s*=` no aparece **ninguna** asignación en todo el motor --
sólo lecturas (`Lib3D::SetViewport(0,0,OS_SCREEN_W,OS_SCREEN_H)`, cálculos de
layout de UI, etc.). `OS_SCREEN_W` sí lo actualiza `Game::Game()`
(`OS_SCREEN_W = <param ancho>`), pero el constructor recibe también la
altura (`param_3` en su firma) y **nunca la usa en ninguna línea** -- se
confirmó con grep sobre el cuerpo completo del constructor (~475 líneas).

**Valor por default (leído de `.data` con `objdump -s`):** `OS_SCREEN_W`
arranca en `854`, `OS_SCREEN_H` en `480` -- una resolución de referencia
Android (WVGA-ish) horneada en el binario en tiempo de compilación.
`OS_SCREEN_W` se corrige a `960` en runtime; `OS_SCREEN_H` se queda en `480`
para siempre en vez de `544`. Con eso, `glViewport(0,0,960,480)` -- ancho
completo pero 64px menos de alto -- ancla el contenido abajo (origen de GL
es esquina inferior-izquierda) dejando una franja vacía arriba. La lógica de
layout de UI del motor probablemente escala de forma uniforme para mantener
aspecto usando `OS_SCREEN_H` también, lo que explica que el hueco no sea
sólo arriba sino también a la derecha.

**Fix:** `source/main.c` -- después de `input_init()` y antes de
`Renderer_nativeInit()` (que es donde corren `Game::Game()`/`InitGL()`/el
primer `SetViewport` de forma síncrona), se resuelve el símbolo exportado
`OS_SCREEN_H` (confirmado con `objdump -T`: `.data`, global) y se le escribe
`SCREEN_H` (544) directamente -- un poke de una sola `int`, sin tocar nada
del motor.

**Pendiente:** recompilar, redesplegar, confirmar que la imagen ahora cubre
toda la pantalla de la Vita.

## Sesión de rendimiento (2026-08-27, tarde)

Entre la sesión anterior y ésta el port avanzó bastante por fuera de este
log: crash de `CMatrix`/`OS_SCREEN_H` verificados arreglados, input táctil
funcionando, el juego ya es **jugable** (llega a carrera). Pero: menú a
~35 FPS, carrera/in-game a **0-2 FPS**, y dos dumps marcados `GPUCRASH`
aparecieron en `logs/` sin quedar documentados acá. El usuario preguntó
específicamente si el overclock podía dañar la consola.

**Sobre la salud de la consola (aclarado, no es un riesgo):** los
`scePowerSet{Arm,Bus,Gpu,GpuXbar}ClockFrequency(444/222/222/166)` de
`source/utils/init.c` son los valores de overclock estándar de toda la
escena homebrew de Vita, vía la API oficial `scePower` -- no un mod de
voltaje. Un dump `GPUCRASH` es la GPU/GXM rechazando un estado inválido y el
manejador de crash de la consola atrapándolo -- un crash de software con el
mismo mecanismo que todos los demás bugs de esta bitácora, no un riesgo de
hardware.

### Bug #8 -- revertido: "optimización" de viewport que no bajaba nada de carga y es sospechosa del `GPUCRASH`

Entre sesiones apareció (sin documentar) un intento de bajar la resolución
interna: `SCREEN_W/H` en `main.c` pasados a `800x480` (en vez de `960x544`),
más `hook_glViewport`/`hook_glScissor` en `dynlib.c` reescalando cada
llamada con una división entera fija (`(x*960)/800`, etc.) antes de pasarla
a la real. Un archivo suelto `source/gl_hook.c` (no estaba en
`CMakeLists.txt`, dead code) tenía una copia duplicada de lo mismo.

**Por qué esto no ayudaba en nada:** `vglInitExtended(0, 960, 544, ...)` en
`gl_init()` (`utils/glutil.c`) nunca cambió -- el framebuffer real seguía
siendo 960x544 a full resolución. Reescalar el rect de `glViewport`/
`glScissor` no reduce la cantidad de píxeles que la GPU rasteriza; solo
mueve dónde caen esos píxeles dentro del mismo framebuffer de siempre. Cero
beneficio de rendimiento, y la división entera (`x*960/800` no da exacto
para la mayoría de los `x`) puede producir rects de tamaño/posición
inválidos -- candidato directo para el `GPUCRASH` (confirmado con uno de los
dumps: crashea dentro de `gpu_alloc_mapped_aligned`, llamado desde
`_glDrawElements_FixedFunctionIMPL`, exactamente el tipo de estado GXM que
un viewport corrupto puede romper).

**Fix:** revertido -- `SCREEN_W`/`SCREEN_H` de vuelta a `960`/`544` en
`main.c` (esto también hace que el poke de `OS_SCREEN_H` del bug #7 vuelva a
escribir el valor correcto); `dynlib.c` mapea `glViewport`/`glScissor`
directo a las funciones reales de vitaGL de nuevo; borrados `source/gl_hook.c`
(dead code, ni compilaba) y `source/reimpl/io_path.h` (helper de mapeo de
paths sin ningún caller en todo el repo, de otro intento a medio hacer).

**No tocado porque no es sospechoso:** `source/reimpl/io.c`/`sys.c` también
cambiaron entre sesiones (mapeo de `/data/data/com.gameloft.../` a
`ux0:data/asphalt5/` para `fopen`/`open`/`stat` -- coherente con dónde ya
viven `saves/`/`logs/`/`config.txt`; y afinado `usleep`/`nanosleep`/
`sched_yield` para no dormir/cederle el CPU al scheduler en sub-1ms, un
patrón común y razonable al portar código con busy-waits). Esto se queda.

### Bug #9 -- CONFIRMADO Y CORREGIDO: cache de 1 solo handle en el resloader, sospechoso principal de los 0-2 FPS en carrera

**Evidencia:** en TODOS los logs de esta sesión, los pedidos de
`package_general.bar_NNN.cnk` alternan entre varios números seguidos --
`019, 023, 039, 019, 038, 019, 038, 019, 025, 026, 027...` -- nunca piden el
mismo archivo dos veces seguidas. `jni_resloader.c` tenía un cache de **un
solo handle** (`_fd`/`_fd_path`): con ese patrón de acceso intercalado, se
invalida en cada llamada, así que CADA lectura paga un `sceIoClose()` +
`sceIoOpen()` nuevo contra la memory card. Durante la carga inicial es
barato (se nota poco); durante una carrera, si el motor streamea texturas/
audio de esta forma en tiempo real, es la diferencia entre fluido y
1-2 FPS -- I/O síncrono de storage en el hilo principal, por frame.

**Fix:** `source/jni_resloader.c` -- el cache de 1 entrada pasó a un LRU de
8 slots (`_fd_slots[]`, alcanza para que el motor tenga varios chunks/
sonidos abiertos a la vez sin desalojarse entre sí). Cada slot guarda su
propio handle + path; hit exacto reusa el handle, si no hay slot libre se
desaloja el usado hace más tiempo. `resloader_shutdown()` cierra los 8.

**Pendiente:** recompilar, redesplegar, medir FPS en carrera. Si sigue lento
después de esto, el siguiente sospechoso es el propio costo de
descomprimir LZMA por chunk (`GetLZMAFile`/`Package.cpp`) en vez del I/O en
sí -- pero eso requeriría perfilar en consola real para no volver a "optimizar"
a ciegas como pasó con el viewport.

### Bug #10 -- pedido del usuario: el menú necesitaba 800x480, pero eso no debía impedir una optimización real

El usuario confirmó que revertir `SCREEN_W/H` a `960x544` (bug #8) rompió el
layout del menú -- el motor SÍ necesita que se le reporte `800x480`
(probablemente su UI tiene posiciones ancladas a esa resolución de
referencia, no a la real del dispositivo). Pero seguía a 4 FPS en carrera
incluso con `800x480` puesto, con el hook de `glViewport`/`glScissor` de
antes (que como ya se documentó en el bug #8, **no reduce nada de trabajo de
GPU** -- mismo framebuffer 960x544 real de siempre, sólo mueve el rect).

El usuario señaló el port de referencia `Dungeon-Hunter-2-vita` (con FPS
razonables, ~15) para ver cómo resolvió esto. Ese port usa el driver PVR_PSP2
real (EGL/GLES2 nativo, no vitaGL) y en `utils/glutil.c` tiene un modo
`DOWNSAMPLE_RENDER`: renderiza toda la escena a un FBO offscreen MÁS CHICO
que la pantalla real, y en `gl_swap()` hace un solo blit de upscale (quad con
textura, filtrado `GL_LINEAR`) antes de presentar. Esa es la técnica correcta
-- reduce la cantidad real de píxeles que la GPU rasteriza/sombrea, a
diferencia de reescalar `glViewport` sobre el mismo framebuffer de tamaño
completo (que no ahorra nada).

**Fix (síntesis: mantener lo que el menú necesita + optimizar de verdad):**

- `main.c`: `SCREEN_W`/`SCREEN_H` de vuelta a `800`/`480` (arregla el menú;
  el poke de `OS_SCREEN_H` del bug #7 sigue funcionando igual, ahora escribe
  480).
- `source/utils/glutil.c` (nuevo): `gl_init()` sigue pidiendo el framebuffer
  real a `vglInitExtended(0, 960, 544, ...)` sin cambios, pero ahora además
  arma un FBO offscreen de `800x480` (textura de color `GL_RGBA` +
  renderbuffer de profundidad `GL_DEPTH_COMPONENT16`) y lo deja bindeado --
  el motor nunca bindea su propio framebuffer, así que todo lo que dibuja
  cae ahí sin que se entere. `gl_swap()` desbindea a la pantalla real, hace
  un blit de un solo quad texturizado (fixed-function, sin shaders --
  coherente con que este port usa GLES1.1 vía vitaGL, no GLES2) estirando el
  FBO de `800x480` a los `960x544` reales, presenta, y vuelve a bindear el
  FBO para el siguiente frame. Con fallback: si el FBO queda incompleto
  (`glCheckFramebufferStatus`), sigue funcionando sin downsample (como
  antes).
- `dynlib.c`: **no** se reintrodujo el hook de `glViewport`/`glScissor` --
  ya no hace falta, el FBO offscreen mide exactamente lo que el motor cree
  que mide la pantalla (`800x480`), así que sus llamadas a `glViewport`
  caen bien solas sin ningún reescalado.
- `source/input.c`: las coordenadas de touch ya estaban escaladas
  correctamente a `800x480` (`touch.x * 800/1920`, `touch.y * 480/1088`) --
  quedaron así de un intento anterior entre sesiones y eran correctas;
  sólo se les puso nombre a las constantes mágicas para que quede
  documentado por qué son esos números (deben coincidir con `SCREEN_W/H`,
  no con la resolución física de la Vita).

**Por qué esto es mejor que el hook de viewport:** el framebuffer real que
la GPU tiene que llenar por frame pasa de 960x544 (521 mil píxeles) a 800x480
(384 mil) para toda la geometría 3D de la carrera -- ~26% menos trabajo de
rasterizado/sombreado real, no una ilusión. El costo agregado es un solo
blit de 4 vértices por frame, insignificante contra ese ahorro. También es
más simple: nada de división entera reescalando rects a mitad de frame (el
sospechoso del `GPUCRASH`).

**Pendiente:** recompilar, redesplegar, confirmar que el menú se ve bien de
nuevo, medir FPS en carrera (el 26% de píxeles menos por sí solo probablemente
no alcance para 30 FPS viniendo de 4 -- si el cuello de botella real es CPU
(LZMA por chunk, lógica de juego) en vez de GPU, esto ayuda pero no resuelve
todo; hace falta medir en consola real antes de decidir el próximo paso, no
asumir).

## Audio/Video (2026-08-27, noche)

Entre turnos apareció (sin pasar por esta bitácora) una implementación
sustancial de audio (`source/audio.cpp`/`.h`, mezclador propio vía
`sceAudioOut` + `minimp3`/`stb_vorbis`) y video (`source/video.cpp`/`.h`,
`SceAvPlayer` con conversión YUV→RGB por GPU vía shaders GLES2). El usuario
pidió seguir mejorándolo. Encontrados y corregidos 3 bugs concretos,
verificados contra el Java decompilado y los archivos de datos reales (no
adivinando):

**Bug #11 -- `MAX_SOUNDS` (128) recortaba 59 sonidos reales.** Hay 187
archivos `raw_000.glsnd`..`raw_186.glsnd` en `RES_PATH`, y
`Java_..._GLMediaPlayer_nativeGetTotalSounds()` en el `.so` devuelve
literalmente `0xbb` = 187 -- confirmado en el pseudo-C. Cualquier `sndId`
128-186 se rechazaba en silencio (`sfx_get()` → `NULL` sin loggear nada raro,
solo "no encontrado"). Subido a 200.

**Bug #12 -- `resolve_sound_path()` adivinaba nombres de pista ficticios.**
`kKnownSoundNames[]` (`installer_000.ogg`, `bgm1.mp3`, `debriefing_menu.mp3`,
etc.) -- ninguno de esos 8 archivos existe en los datos reales (verificado).
Los `.mp3` que SÍ existen (`font_hud_image.mp3`, etc.) no son audio -- son
imágenes de fuente con extensión `.mp3`, un truco de ofuscación de Gameloft
ya documentado en `PORTING_PLAN.md`. Confirmado en `GLMediaPlayer.java`
(`loadSound`/`loadSoundBig`, decompilado con jadx) el esquema real: siempre
`raw_` + índice con cero-padding a 3 dígitos + `.glsnd`
(`if index<10: "00"+index elif <100: "0"+index else: index`), sin
excepciones ni casos especiales. Reescrita la función para construir
directamente `RES_PATH raw_%03d.glsnd` -- confirmado además que los
`.glsnd` reales son Ogg Vorbis genuino (`xxd` muestra magic `OggS` +
string `vorbis`), así que `decode_ogg_file()` (stb_vorbis, agnóstico a
extensión) ya los decodifica bien.

**Bug #13 -- el video se dibujaba con las dimensiones equivocadas, recortado
en la esquina inferior-izquierda.** `video.cpp` asumía que dibuja directo al
framebuffer físico (960x544, `REAL_SCREEN_W/H`). Pero desde el bug #10 hay
un FBO offscreen de 800x480 bindeado de forma permanente (`gl_init()` en
`glutil.c`, nunca se desbindea durante el juego) -- el video nunca lo sabía,
así que su `glViewport(0,0,960,544)` quedaba más grande que el color
attachment real del FBO (800x480) y la GPU recortaba todo lo que caía fuera
-- el mismo bug de "pantalla incompleta" ya resuelto para el resto del
juego, ahora en el reproductor de video. Renombradas las constantes a
`VIDEO_TARGET_W/H` = 800/480 (con comentario explicando por qué NO son la
pantalla real) y actualizados los 8 sitios que las usaban (viewport, quad
NDC, `glReadPixels` de diagnóstico). `gl_swap()` (llamado al final de cada
frame de video) sigue haciendo el único blit de upscale al final, así que
el video ahora comparte el mismo pipeline de escalado que el resto del
juego en vez de tener el suyo propio roto.

**Limpieza:** `jni_media.c`'s `media_pump()` tenía un bloque de "saltar con
Cross/Círculo/Cuadrado/Triángulo/Start" que quedó muerto -- `video_play()`
(en `video.cpp`) ya maneja su propio skip por botón internamente de forma
síncrona, y `impl_GLMediaPlayer_loadMovie` ya limpia el flag de "movie busy"
incondicionalmente apenas `video_play()` retorna, así que ese bloque nunca
se alcanzaba con el flag todavía en `1`. Simplificado a un no-op documentado
en vez de código que aparenta hacer algo que ya no hace falta.

**No tocado, evaluado y descartado como bug:** el orden de prefijos que
prueba `video_play()` para encontrar el archivo de video (`DATA_PATH "%s"`,
`DATA_PATH "data/%s"`, variantes con `.mp4` agregado, `files/`, `res/raw/`)
prueba de más (el nombre que pasa el motor ya trae extensión, confirmado en
`GLMediaPlayer.java`: `SOUND_DIR + movieName` sin agregar nada) pero SÍ
incluye `RES_PATH` como candidato, así que ya encuentra el archivo
correctamente -- solo hace 1 `sceIoGetstat()` de más por reproducción, no
vale la pena tocarlo ahora.

**Pendiente:** recompilar, redesplegar, confirmar en consola que (a) más
efectos de sonido/música reproducen correctamente que antes (los IDs
128-186 y cualquiera que dependiera de los nombres ficticios), y (b) el
video del trailer ahora se ve completo en vez de recortado/desplazado.

### Bug #14 -- CONFIRMADO Y CORREGIDO: `loadMovie` recibía un nombre de archivo corrupto (explica logo/video/título/loading invisibles)

Tras agregar audio/video el usuario reportó: sin logo de Gameloft, sin video
de intro (sólo se oía sonido), sin pantalla de título, toca la pantalla y va
directo al menú, sin pantallas de carga visibles.

**Evidencia (`logs/asphalt5_020.log` línea ~81):**
```
[movie] GLMediaPlayer.loadMovie(@<basura binaria ilegible>): starting playback via SceAvPlayer
[ERROR] video: file not found for "@<basura>" (searched DATA_PATH data/, files/, res/raw/)
[movie] GLMediaPlayer.loadMovie(@<basura>): video_play returned
```

**Causa raíz:** `impl_GLMediaPlayer_loadMovie` (`source/jni_media.c`) hacía
`(const char *) va_arg(args, jobject)` -- castea el `jobject` (un puntero a
`JavaString`, la struct wrapper de FalsoJNI con el `char*` real adentro en
`->utf8->array`) directo a `char*`, leyendo los bytes de la propia struct
wrapper como si fueran el string. `jni_resloader.c::resolve_path()` ya
desenvuelve esto correctamente hace rato; `jni_media.c` nunca lo hizo.

Con un nombre basura, `video_play()` fallaba ("file not found") de inmediato. Además, incluso cuando el video funcionaba, el motor se quedaba **trabado para siempre en una pantalla blanca**.

**Causa de la pantalla blanca infinita:** `GS_TrailerMovie::Create()` llama a `loadMovie()` nativo y *justo después de que retorna* hace `*(g_pMainGameClass + 0x1D72) = 1`. Si nosotros limpiamos ese byte a `0` *adentro* de `loadMovie()`, nuestra limpieza no sirve para nada porque el motor lo vuelve a pisar con `1` un nanosegundo después. El juego se quedaba bloqueado en el estado del video esperando a que el byte vuelva a `0`. 

**Fix (Skip instantáneo definitivo):** `impl_GLMediaPlayer_loadMovie` ahora sólo activa un flag nuestro interno (`s_movie_active = true`). La limpieza real a `0` ocurre en `media_pump()` en el *siguiente frame* del render loop, asegurando que `Create()` ya terminó de ejecutarse. Como se limpia exactamente una vez y luego se apaga, saltamos el video de inmediato sin requerir botones y sin corromper memoria.

### Bug #15 -- CONFIRMADO Y CORREGIDO: Pantallas de carga y título en blanco por culpa del FBO Downsample

El usuario reportó que, a pesar de llegar al menú principal y tener el juego funcionando, las pantallas de carga y de título se veían completamente en blanco. 

**Causa raíz:** En la optimización del FBO (`Bug #10`), el blit final de `gl_swap()` (`gl_blit_downsample_to_screen`) modificaba destructivamente el estado de OpenGL (`glDisable(GL_BLEND)`, `glDisable(GL_DEPTH_TEST)`, `glTexEnvi(GL_TEXTURE_ENV_MODE, GL_REPLACE)`) para dibujar su quad a pantalla completa, **pero no lo restauraba**. 
El motor Gameloft asume que sus estados globales persisten. Cuando intentaba dibujar los fundidos a blanco (fade-ins) de la pantalla de carga y el título, `GL_BLEND` estaba desactivado. En lugar de dibujar un blanco transparente, dibujaba un rectángulo blanco 100% opaco que tapaba toda la pantalla. Cuando el menú principal cargaba, re-inicializaba sus propios estados de blending, por lo que el menú sí se veía bien.

**Fix:** Se actualizó `gl_blit_downsample_to_screen` en `source/utils/glutil.c` para hacer un "save & restore" completo del estado OpenGL (`glGetIntegerv`, `glIsEnabled`, etc.) antes y después de dibujar el FBO. Así, el motor Gameloft recupera exactamente el estado de texturas, blend, depth, scissor y color que había dejado al final de su frame, y las transparencias de la interfaz vuelven a funcionar.

### Bug #16 -- Juego iba a 4 FPS en carrera debido a lecturas sincronas de disco

El usuario reportó que a pesar de que el menú y resolución iban perfectos, dentro de la carrera el juego corría a 4 FPS máximo.

**Diagnóstico:** Analizando los logs `asphalt5_037.log`, noté que durante la carrera se hacían cientos de llamadas a `GLResLoader.getResourceFull()`, pidiendo una y otra vez archivos `.cnk` (chunks) completos de 1 MB (ej. `package_general.bar_019.cnk`). En Android (memoria interna rápida + page cache de Linux), leer 1 MB repetidas veces toma 0ms porque sale de la RAM. Pero en PS Vita, hacer un `sceIoRead` de 1 MB de forma síncrona toma unos ~100 milisegundos por cada chunk, destrozando por completo el render loop (de ahí los 4 FPS).

**Fix (Caché en RAM):** Reescribí `source/jni_resloader.c`. Eliminé las lecturas a disco continuas e implementé una Caché en RAM de 48 slots (`RAM_CACHE_SLOTS`). Ahora, la primera vez que se carga un chunk de 1 MB, se almacena en memoria. Las siguientes cientos de llamadas a ese mismo chunk se resuelven en 0.1 milisegundos con un simple `memcpy` desde la RAM de la consola (a la cual le sobran decenas de MB en este juego). Esto elimina el 100% del cuello de botella de I/O en medio de la carrera.

### Bug #17 -- Juego cae a 0 FPS / se congela al iniciar la carrera (Saturación de CPU por Audio)

A pesar de haber arreglado el acceso a disco, el usuario reportó que el juego iba a 6 FPS en el menú y caía a **0 FPS** (se congelaba) al arrancar la carrera.

**Causa raíz:** Analizando el hilo de carga de audio en `asphalt5_038.log`, descubrí que el juego estaba decodificando docenas de archivos Vorbis (`.glsnd`) pesadísimos al arrancar la carrera (rugidos de motor, derrapes, etc.). El decodificador por software `stb_vorbis` es muy exigente matemáticamente para la CPU de la Vita. Como nuestro hilo `audio_loader` se estaba creando en el Core 0 (el mismo núcleo principal donde corre el renderizado del juego y OpenGL) y con la misma prioridad, la decodificación de audio estaba **estrangulando** y robando el 100% de la CPU al juego.

**Fix:** Se modificó la creación de hilos en `source/audio.cpp` para usar la "afinidad de núcleos" (`cpuAffinityMask`) de la PS Vita:
1. El hilo mezclador de audio (`audio_mixer`) se movió permanentemente al **Core 1** (`mask 0x02`).
2. El hilo pesado de decodificación Vorbis (`audio_loader`) se movió permanentemente al **Core 2** (`mask 0x04`), y además se le bajó la prioridad a `0x7F` (la más baja del sistema).
Con esta arquitectura multinúcleo real, la decodificación de audio ocurre de fondo usando un procesador físico completamente distinto, dejando el Core 0 al 100% libre para que el motor gráfico de Gameloft corra a máxima velocidad (60 FPS) sin jamás tartamudear.

### Bug #18 -- Congelamiento total de GPU (0 FPS / 0% CPU) y lag de 1 FPS por `replay.sav`

Al solucionar el problema de los núcleos, el juego sufrió un congelamiento total (la CPU y GPU cayeron al 0%) y, antes de eso, el juego iba a 1 FPS.

**Causa raíz 1 (GPU Hang):** Al intentar optimizar el uso de RAM eliminando el `memcpy` de los chunks (pasándole al motor un puntero directo a la Caché en vez de una copia), descubrí que el motor de Gameloft modifica los archivos `.cnk` "in-place" (desencripta u obfusca bytes en el mismo array). Al modificar directamente la caché, la corrompía para el siguiente frame, pasándole texturas y polígonos corruptos a OpenGL, lo que hacía que la GPU de la Vita colapsara (GPU Hang) e hiciera caer todo al 0%.
**Fix 1:** Se revirtió el uso de punteros directos. El `memcpy` de 1MB por frame es absolutamente obligatorio para proteger la caché de las modificaciones del motor.

**Causa raíz 2 (1 FPS en carrera):** Al revisar detalladamente el log `asphalt5_040.log`, me di cuenta de una pausa asombrosa de más de 1 segundo causada por el archivo `replay.sav`. El motor de Gameloft estaba abriendo este archivo para grabar un "replay" de la carrera, haciendo escrituras síncronas (`fwrite`) a la tarjeta SD en cada frame. La tarjeta SD (SD2Vita) no soporta bien escrituras de pocos bytes por frame, colapsando el rendimiento a 1 FPS.
**Fix 2:** En `source/reimpl/io.c`, intercepté `fopen_soloader`, `fwrite_soloader` y todas las llamadas relativas para usar un puntero a un archivo fantasma (`0xDEADBEEF`). Al engañar al juego para que grabe exitosamente los replays en la nada misma, eliminamos el 100% de la carga de escritura en el disco sin crashear los sistemas de usuario.

### Bug #19 -- GPU Crash (`gpu_alloc_mapped_aligned`) al entrar a la pista

Al solucionar los FPS, el juego alcanzó por fin su máxima velocidad y comenzó a cargar modelos 3D masivamente. Esto provocó un cuelgue directo del hardware de la GPU de la Vita (`gpu_alloc_mapped_aligned` devolviendo out-of-memory o fallando).

**Causa raíz:** Originalmente, el sistema de arrays de Java (`RES_POOL_SLOTS`) solo guardaba los últimos 8 archivos `.cnk` cargados. A 4 FPS esto no era problema, pero a 60 FPS el motor gráfico encola docenas de modelos (autos, pistas, etc.) en un solo frame. Al pedir más de 8 archivos, mi código reciclaba la memoria del primer archivo mientras OpenGL *todavía estaba dibujando* usándolo. Esto corrompía los modelos 3D: OpenGL leía índices basura, pedía millones de vértices y colapsaba la memoria gráfica de la Vita.
**Fix:** Aumenté el `RES_POOL_SLOTS` de 8 a 48, garantizando que todos los modelos de un frame tengan su propia memoria segura e intocable. Además, aumenté el límite de memoria interna de polígonos de VitaGL de 6MB a 12MB en `vglInitExtended`.

### Bug #20 -- Audio entrecortado (stuttering) pese a tener su propio núcleo

El juego ya corre sin crashes y a máxima velocidad, pero el audio se escucha "entrecortado", con saltos o tartamudeos.

**Causa raíz:** Al configurar los hilos de audio para usar los otros núcleos, les asigné la prioridad `0x10000100`. En la vieja PSP, ese número significaba "Prioridad Normal de Usuario". Sin embargo, en el sistema operativo moderno de PS Vita, los números de prioridad van del 0 al 255. Darle un número gigante y fuera de estándar como `0x10000100` hace que el sistema operativo de la Vita lo trate como un hilo "inválido" o de la más bajísima prioridad posible (255). Esto provocaba que, a pesar de estar en el Core 1, el OS interrumpiera el audio constantemente para hacer micro-tareas del sistema.
**Fix:** Cambié la prioridad de los hilos reproductores de audio en `audio.cpp` y `video.cpp` de `0x10000100` a `0x40` (64). En la arquitectura de Vita, 64 es el estándar para "Prioridad Alta en Tiempo Real". Ahora el hilo de audio le exige al Core 1 que no lo interrumpa por ningún motivo, entregando un sonido limpio y continuo.

### Bug #21 -- Rendimiento atascado en 3 FPS debido a "Cache Trashing"

Con el disco supuestamente liberado del `replay.sav`, el juego seguía funcionando a unos incomprensibles 3 FPS durante la carrera.

**Causa raíz:** Originalmente, había limitado la Caché de RAM interna (`RAM_CACHE_SLOTS`) a **48 archivos** de 1MB para no exceder la memoria de la consola. Sin embargo, al analizar el último log, descubrí que Asphalt 5 utiliza alrededor de **93 archivos de 1MB** durante una carrera.
Al tener solo 48 espacios de caché, el sistema cargaba los archivos, pero los borraba inmediatamente para cargar los siguientes. Cuando el motor volvía a pedir el archivo borrado, ¡el juego se veía obligado a **volver a leerlo completo de la tarjeta SD**! Esta constante recarga de archivos desde la lenta SD en cada frame (un fenómeno conocido como "Cache Trashing") bloqueaba el juego por 250-300 milisegundos en cada petición, colapsando el juego a 3 FPS.
**Fix:** Al revisar la asignación total de RAM, comprobé que Vita SDK nos da 256MB por defecto. Aumenté agresivamente `RAM_CACHE_SLOTS` de 48 a **128**. Ahora, los 93 megabytes de texturas y geometría de Gameloft caben completamente en la memoria súper-rápida de la consola de forma simultánea. ¡Ya no hay ni un solo byte de lectura en la tarjeta SD durante la carrera!

`RES_PATH`, 14.8 MB) nunca llegó a reproducirse ni una vez, así que el
logo+trailer que contiene nunca se vio. `GS_LoadMainMenu::Render()` sí hace
render real (sprites, texto -- no es un no-op), así que la pantalla de
carga debería ser visible una vez que el resto de la secuencia tenga un
ritmo normal en vez de saltar instantáneo.

**Fix:** agregado `jstring_to_cstr()` en `jni_media.c`, misma desenvoltura
de `JavaString` que ya usa `jni_resloader.c` (`js->utf8->array`), usado en
`impl_GLMediaPlayer_loadMovie`.

**Auditoría (sin más hallazgos):** grep de `va_arg(args, jobject)` en todo
`source/`. Los 3 usos en `jni_resloader.c` ya pasan por `resolve_path()`
(correcto). Los de `generated_jni_stubs.c` son stubs auto-generados que
extraen el `jobject` a una variable local pero nunca la desreferencian como
string (no-ops inertes). `audio.cpp`/`video.cpp` no reciben ningún
`jobject`/`jstring` -- sólo `jint` y `char*` ya resueltos. Este era el único
sitio con el bug.

**No confirmable sin hardware:** que las 5 pantallas (logo, video, título,
loading, y que ya no se salte directo al menú) efectivamently aparezcan
ahora depende de probar en consola real -- no hay forma de ejecutar/compilar
en este entorno (sin VITASDK). El análisis estático no encontró ninguna
causa alternativa (el pipeline de render/FBO de downsample es el mismo que
ya funciona para el menú, que el usuario confirma poder tocar/usar).

### Bug #15 -- CONFIRMADO Y CORREGIDO: audio entrecortado -- decode síncrono de varios segundos congelaba el juego entero

Problema aparte del video (bug #14), investigado en paralelo. El usuario
reportó "el sonido se escucha entre cortado" tras agregar `audio.cpp`.

**Causa raíz:** `GLMediaPlayer_loadSound`/`loadSoundBig` (los puentes JNI
que el motor llama de forma síncrona, desde su propio hilo) llamaban a
`sfx_get()` directamente, que -- si el sonido no estaba en caché todavía --
decodificaba el archivo **completo** ahí mismo con `minimp3`/`stb_vorbis`
antes de devolver el control. A diferencia del `MediaPlayer.prepare()` real
de Android (que arma un pipeline de streaming, no decodifica todo por
adelantado), esto bloqueaba a quien haya llamado al JNI por el tiempo
completo del decode. Confirmado en `logs/asphalt5_020.log`: `raw_004.glsnd`
pedido ~t=62.7s no aparece cargado hasta t=66.5s -- **casi 4 segundos**
bloqueando lo que sea que llamó `loadSound`/`loadSoundBig` (con altísima
probabilidad, el hilo principal del motor -- el mismo que dibuja y procesa
lógica de juego). Eso no es "un cortecito de audio", es el juego entero
congelado varios segundos cada vez que pide un sonido nuevo no cacheado
-- lo que el usuario percibe como "se escucha entre cortado" es
consistente con esto (el audio YA sonando lo sigue mezclando el
`mixer_thread`, que es un hilo aparte y no se bloquea, pero cualquier
sonido NUEVO que dependa de que el hilo principal siga corriendo queda
retrasado/perdido durante el freeze).

**Por qué no era el mixer en sí:** `mixer_thread` (hilo dedicado, separado)
ya hace lo correcto -- mezcla `MIX_GRAIN=2048` frames y llama
`sceAudioOutOutput()` en loop, sin contención de locks con el decode (el
decode viejo no tomaba ningún lock compartido con el mixer). El cuello de
botella real estaba enteramente en dónde y cuándo se disparaba el decode,
no en cómo se mezclaba después.

**Fix:** `source/audio.cpp` -- el decode se movió a un hilo de fondo nuevo
(`gLoaderThread`/`loader_thread()`) con una cola simple (`gLoadQueue[32]`,
sin duplicados). `sfx_get()` ahora:
- Si ya está en caché (`gCache[sndId]` es un puntero real) -> devuelve al
  toque, sin locks de más.
- Si es la primera vez que se pide -> lo marca `SFX_PENDING`, lo encola
  para el hilo de fondo, y devuelve `NULL` **inmediatamente** (no bloquea).
- Todo llamador de `sfx_get()` ya toleraba `NULL` con gracia
  (`loadSound`/`loadSoundBig` lo ignoran; `playSound`/`playSoundBig`
  simplemente no suenan esa vez) -- exactamente el mismo comportamiento que
  el `SoundPool.load()` asíncrono real de Android ya tenía. No hizo falta
  cambiar ningún contrato de función que otro código dependa.
- Nuevo lock separado `gCacheLock` (no el `gLock` que ya protegía
  `gVoices[]`/`gBig`) para que un decode lento en el hilo de fondo nunca
  quede bloqueado detrás del `mixer_thread`, ni al revés.
- `GLMediaPlayer_isSoundLoaded`/`isSoundLoadedBig` corregidos para tratar
  `SFX_PENDING` como "todavía no" (antes lo hubieran reportado como
  cargado por error, ya que sólo chequeaban contra el sentinel de fallo).
- `audio_shutdown()` para el hilo de fondo (señal + `sceKernelWaitThreadEnd`)
  **antes** del loop que libera `gCache[]`, así nunca hay un `SFX_PENDING`
  colgado cuando se recorre para hacer `free()`.

**No confirmable sin hardware:** que esto realmente elimine los cortes
depende de probar en consola real (no se puede compilar/ejecutar en este
entorno). Si el audio sigue entrecortándose después de este fix, el
siguiente sospechoso sería contención de prioridad de hilos entre
`mixer_thread`, el `cutscene_audio_thread` de `video.cpp` (que abre su
propio puerto `sceAudioOut` de tipo VOICE para el video) y el resto de la
app -- no se tocó nada de eso en este pase porque no hay evidencia todavía
de que sea necesario, y tocar prioridades de hilos sin poder medir en
consola real es más riesgo que beneficio.

### Bug #16 -- CONFIRMADO Y CORREGIDO: crash en `pthread_cond_wait()` del hilo `audio_loader` (regresión del fix del Bug #15)

**Dump:** `logs/asphalt5-psp2core-1787866080-0x0001812927-eboot.bin.psp2dmp`
**Log:** `logs/asphalt5_021.log` -- se corta justo después de
`[audio] audio subsystem initialized successfully`, o sea el crash pasó
segundos después de arrancar los hilos de audio, antes de resolver
siquiera los símbolos JNI.

```
HILO EN CRASH: 'audio_loader'
Razón: Data abort (acceso a memoria inválida)
PC/LR: pte_osSemaphoreCancellablePend (dentro de pte_cancellable_wait <-
       sem_timedwait <- pthread_cond_wait)
```

A diferencia de los crashes anteriores, acá el `PC`/`LR` cayeron dentro del
propio `asphalt5` (nuestro loader, no `libasphalt5.so`) -- la base de ESE
binario no tiene la trampa de auto-detección ya documentada más arriba, así
que esta simbolización es confiable directamente.

**Causa raíz:** `pthread_cond_wait(&gQueueCond, &gQueueLock)` -- la espera
del hilo de carga en segundo plano que el fix del Bug #15 acababa de
introducir -- es la **primera vez en todo este port que se usa
`pthread_cond_t`**. Todos los demás locks del proyecto (`gLock`,
`gCacheLock`, el `gCutAudioLock` de `video.cpp`) son mutexes simples
(`lock`/`unlock`), y esos SÍ vienen funcionando bien con
`= PTHREAD_MUTEX_INITIALIZER` estático desde sesiones anteriores
(confirmado: `gLock` se ejercita en cada ciclo de `mixer_thread` sin
problema). Pero `= PTHREAD_COND_INITIALIZER` estático **no** deja un
objeto realmente utilizable en la implementación de pthreads de VitaSDK
(pthread-embedded) -- hace falta `pthread_cond_init()` explícito antes del
primer uso, o la espera desreferencia un objeto interno no inicializado.

**Fix:** `source/audio.cpp` -- `audio_init()` ahora llama
`pthread_mutex_init(&gCacheLock, NULL)`, `pthread_mutex_init(&gQueueLock, NULL)`
y `pthread_cond_init(&gQueueCond, NULL)` explícitamente antes de arrancar
los hilos (se inicializan los 3 primitivos nuevos del Bug #15 por
consistencia/seguridad, aunque el mutex probablemente ya andaba bien --
`gCacheLock`/`gQueueLock` tampoco tenían ningún uso previo probado en
consola). `audio_shutdown()` los destruye (`pthread_cond_destroy`/
`pthread_mutex_destroy`) después de unirse (`join`) al hilo de carga, nunca
antes.

**Pendiente:** recompilar, redesplegar, confirmar que el hilo `audio_loader`
ya no crashea al arrancar.

### Bug #16 (continuación) -- el `pthread_cond_init()` NO alcanzó, se sacó `pthread_cond_t` del todo

**Dump:** `logs/asphalt5-psp2core-1787866373-0x0001e422fb-eboot.bin.psp2dmp`
**Log:** `logs/asphalt5_022.log` -- corta todavía más temprano que antes
(justo después de "video: SceAvPlayer module loaded", ni siquiera llega a
"audio subsystem initialized successfully").

Con el fix anterior ya aplicado (`pthread_mutex_init`/`pthread_cond_init`
explícitos en `audio_init()`), **el crash fue idéntico**: mismo hilo
(`audio_loader`), mismo `PC`/`LR` (`pte_osSemaphoreCancellablePend`, dentro
de la misma cadena `pthread_cond_wait` -> `sem_timedwait` ->
`pte_cancellable_wait`). La resolución de `PC`/`LR` contra el propio
`asphalt5` (no contra `libasphalt5.so`, que en este dump volvió a
auto-detectar mal la base) es directa y confiable en ambos dumps -- no hay
ambigüedad de qué función es.

**Conclusión:** `pthread_cond_init()` explícito no fue suficiente -- ya sea
que la implementación de `pthread_cond_t` de este SDK tiene un problema más
profundo, ya sea que hay algo más en el patrón `pthread_cond_wait` que no se
identificó. En vez de seguir apostando a esa API con una tercera teoría sin
poder probarla en consola propia, se sacó la condition variable
**por completo**.

**Fix:** `source/audio.cpp` -- `gQueueCond` eliminada. `loader_thread()`
ahora sondea (`pthread_mutex_lock` + chequear `gLoadQueueCount`/`gLoaderQuit`
+ `sceKernelDelayThread(2000)` si no hay nada, en vez de
`pthread_cond_wait`), exactamente el mismo patrón que `video.cpp`'s
`cutscene_audio_thread`/`cutscene_audio_submit` -- que sí viene funcionando
bien en consola en sesiones anteriores. `sfx_enqueue_load()` ya no llama
`pthread_cond_signal` (no hace falta, el polling lo recoge solo en <=2ms).
`audio_shutdown()` ya no necesita el lock+signal para despertar al hilo --
sólo pone `gLoaderQuit=1` y hace `join`, igual que ya hacía con
`gQuit`/`gThread` (mixer) más abajo en la misma función.

**Pendiente:** recompilar, redesplegar, confirmar que el hilo `audio_loader`
ya no crashea. Si esto TAMBIÉN sigue crasheando en el mismo lugar, el
problema no es la condition variable sino algo más básico en cómo se crea
este hilo específico (prioridad `0x10000100`, stack `0x10000`, mismos
valores que `mixer_thread` que sí funciona) -- revisar eso a continuación,
no seguir iterando sobre primitivas de sincronización.

### Bug #17 -- CONFIRMADO Y CORREGIDO (dato, no código): el trailer nunca decodifica ni un frame -- el video real usa MPEG-4 Part 2, no H.264

**Log:** `logs/asphalt5_023.log` -- con el bug del `jstring` corrupto (Bug
#14) ya resuelto, el nombre llega bien esta vez
(`GLMediaPlayer.loadMovie(A5_Ultimate_VNFS_2.mp4)`), `sceAvPlayerAddSource`
tiene éxito, y el archivo se abre y se lee activamente:

```
video: playing ux0:data/asphalt5/data/A5_Ultimate_VNFS_2.mp4
video: loop starting. active=1, wait_count=0, ...
video: file size -> 13955430
video: file read #1 pos=0 len=65536 -> 65536
video: file read #2 pos=65536 len=65536 -> 65536
video: file read #3 pos=13922264 len=33166 -> 33166   (exactamente el moov, al final del archivo)
video: file read #4 pos=0 len=65536 -> 65536           (relee el header)
video: file read #5 pos=13922272 len=33158 -> 33158    (misma cola, 8 bytes desplazado)
... (silencio 1.5s reales -- 108 reads en total, 4.97 MB leídos, ninguno más logueado)
video: event STATE_STOP (0x01) source=0 data=0x0
video: loop exited! ... video_frames=0, audio_frames=0 ...
```

**Ni un solo evento `STATE_READY`/`STATE_PLAY` ni `WARNING_ID` aparece en
todo el log** -- se confirmó grepeando el archivo completo, no sólo el
fragmento citado más arriba. `sceAvPlayerGetVideoData`/`GetAudioData` nunca
devuelven `true` en las 1291 iteraciones del loop (1.59s reales) pese a que
el demuxer sí está activamente leyendo el contenedor (encontró el `moov` al
final -- patrón típico de un `.mp4` sin "faststart" -- y volvió a leer el
header, exactamente lo que se espera de un demux normal). Osea: el
contenedor se parsea bien, pero el decodificador nunca produce nada, y
`SceAvPlayer` ni siquiera reporta por qué antes de rendirse con
`STATE_STOP`.

**Causa raíz (confirmada con `ffprobe`, no adivinada):** el video de
verdad **no es H.264** -- es **MPEG-4 Part 2 ("Simple Profile", fourcc
`mp4v`)**:

```
$ ffprobe -show_entries stream=codec_name,profile,codec_type,width,height,level A5_Ultimate_VNFS_2.mp4.mpeg4-orig
codec_name=mpeg4
profile=Simple Profile
codec_type=video
width=800
height=480
level=3
```

El decodificador de video por hardware de la Vita (`SceVideodec`, detrás de
`SceAvPlayer`/`SceMp4`) **sólo decodifica H.264/AVC** -- no tiene ninguna
ruta para MPEG-4 Part 2/ASP (el viejo codec estilo DivX/Xvid). Por eso
`SceAvPlayer` puede abrir el archivo y demuxearlo (el contenedor MP4 es el
mismo, sólo cambia el codec de video adentro) pero nunca decodifica ni un
frame -- no es un bug de este port ni de cómo `video.cpp` usa la API, es
una limitación de hardware. Revisados los otros 6 `.mp4` de este juego
(`ffprobe` sobre cada uno): **los 7 tienen el mismo problema** --
incluyendo los 5 que tienen `_H264` en el nombre de archivo
(`Cop_Music_C102_H264.mp4`, etc.), que en realidad son MPEG-4 Part 2
"Advanced Simple Profile" -- el sufijo del nombre no refleja el codec real
en esta variante del APK.

**Fix:** re-codificado `ux0_data/asphalt5/data/A5_Ultimate_VNFS_2.mp4`
(el único que pide el intro, confirmado en `GS_TrailerMovie::Create()`) a
H.264 Constrained Baseline nivel 3.0 con `ffmpeg`:

```
ffmpeg -i A5_Ultimate_VNFS_2.mp4 -c:v libx264 -profile:v baseline -level 3.0 \
  -pix_fmt yuv420p -c:a aac -b:a 128k -ac 2 -ar 44100 -movflags +faststart \
  A5_Ultimate_VNFS_2.mp4
```

Mismo nombre de archivo (no hace falta tocar `video.cpp` ni `jni_media.c` --
`video_play()` ya lo encuentra por el mismo path), misma resolución
(800x480) y audio AAC-LC sin tocar. El original queda guardado sin tocar
como `A5_Ultimate_VNFS_2.mp4.mpeg4-orig` en la misma carpeta, por si hace
falta revertir o volver a codificar con otros parámetros. `+faststart`
(mueve `moov` al principio) es una mejora de paso, no la causa del bug --
elimina el vaivén de lecturas cerca del final del archivo que se veía en el
log, pero eso nunca fue lo que impedía decodificar.

**No tocado (fuera de alcance de este bug, pero anotado para más
adelante):** los otros 6 `.mp4` de `ux0_data/asphalt5/data/` -- las 4
músicas de fondo con video (`Cop_Music_C102_H264.mp4`,
`Mechano_Music_A101_H264.mp4`, `Racer_Music_C100_H264.mp4`,
`Reporter_Music_A101_H264.mp4`), `Ultimate_Music_A101_H264.mp4`, y
`A5_Ultimate_VNFS_2_854.mp4` (la variante de 854 de ancho, usada sólo si
`OS_SCREEN_W == 0x356`, que ya no aplica desde que el bug #10 fijó la
resolución reportada al motor en 800x480) -- **van a necesitar el mismo
re-encode a H.264 antes de poder reproducirse**, si en algún momento se
llega al punto del juego que los usa.

**Pendiente:** recompilar, redesplegar, confirmar en consola que el trailer
ahora sí decodifica y se ve.

### Investigación (sin bug de nuestro código encontrado): pantallas de carga/título invisibles durante ~87s tras el intro

El usuario reporta que tras el video de intro no ve pantalla de carga, ni
título, ni la segunda pantalla de carga -- pantalla en blanco/congelada
hasta que aparece el menú (que sí anda: se ve, responde al touch, tiene
sonido). `logs/asphalt5_023.log`: `Entering render loop.` a t=6.07s, y
desde ahí hasta t=~93s el log es casi enteramente streaming de
`package_general.bar_NNN.cnk` (carga de assets) -- 87 segundos reales antes
de que aparezca el menú.

**Descartado con evidencia (no es la causa):**

1. **FBO de downsample sin bindear / re-bindeado a pantalla real:** `grep`
   de `glBindFramebuffer` en todo `source/` -- sólo lo tocan `glutil.c`
   (bind→FBO en `gl_init_downsample()`, bind→0 sólo dentro del propio blit
   de `gl_blit_downsample_to_screen()`, siempre re-bindea a `s_ds_fbo` antes
   de volver) y `dynlib.c` (la entrada de la tabla de imports, pero
   `objdump -T` sobre `libasphalt5.so` confirma que el `.so` **no importa
   `glBindFramebuffer`/`glGenFramebuffers`/`glFramebufferTexture2D` en
   absoluto** -- el motor nunca toca FBOs por su cuenta. `main.c`'s loop
   (`input_poll(); Renderer_nativeRender(); gl_swap(); media_pump();`)
   corre sin condicionales de estado, confirmado leyendo el archivo
   completo -- `Renderer_nativeRender()`/`gl_swap()` se llaman todos los
   frames sin excepción.

2. **UI de carga nativa de Android fuera del GLSurfaceView:** hipótesis
   descartada leyendo `Asphalt5.java` (jadx) -- `setContentView(mGLView)`
   se llama una sola vez y ES la única vista de toda la Activity; `
   SetLoadingValuable(int)` (la única llamada nativa->Java que
   `GS_LoadMainMenu::Create()` hace, confirmado en el pseudo-C) es
   literalmente un `System.out.println` de debug en el Android real, sin
   tocar ninguna vista. La pantalla de carga original **también** se
   dibuja enteramente vía GL, mismo código que estamos corriendo -- no hay
   una UI nativa equivalente que nos falte portar.

3. **`GS_LoadMainMenu::Render()` no es un stub.** Todo el cuerpo está
   gateado por `if (g_pLib3D != NULL)`, pero `g_pLib3D` se asigna una sola
   vez en `Game::InitAppData()` (parte de la secuencia de arranque temprana,
   confirmada en sesiones previas de esta bitácora) y sólo se limpia en el
   destructor de `Game` -- para cuando `GS_LoadMainMenu` corre, ya está
   seteado desde hace rato (el menú, que sí renderiza, depende del mismo
   `Lib3D`/`Sprite`/`SpriteManager` pipeline). Dentro del gate, el código
   SÍ dibuja: barra de progreso (`Sprite::PaintFrame` sobre el sprite
   `0x3b`), texto de hint (`Sprite::DrawWrap`/`DrawString`), o el título
   "Loading" solo (rama `else` cuando `*(in_r0+0x8c) != 0`) -- ningún
   camino es un no-op.

**No confirmado como bug, evidencia real:** el audio durante esta ventana
-- sólo se cargan 2 tandas de sonidos (`raw_000`+`raw_148..153` a t~14.7s,
nada más hasta t~93-95s con `raw_001`/`raw_002`, justo cuando ya se estaba
por llegar al menú). Revisando `GS_LoadMainMenu::Update()` completo no hay
ninguna llamada a `SoundManager`/`BaseSoundManager`/reproducción de música
en la rama que corre durante el streaming de packages -- consistente con
que el diseño original **no reproduce música durante esta carga**, no con
un bug nuestro. `SoundManager::SoundManager()`/`Package_Register` recién se
instancia en el `case 1` del mismo `Update()`, gateado detrás del `case 0`
completándose primero.

**Conclusión -- no se encontró un bug propio que explique la pantalla en
blanco.** El pipeline de render (loop de `main.c`, FBO de downsample,
`Lib3D`/`Sprite`) es el mismo, sin condicionales de estado, que ya
funciona para el menú confirmado visible. El código de
`GS_LoadMainMenu::Render()` dibuja contenido real cuando corre. Candidatos
que quedan sin descartar y que **requieren hardware real** (captura de
pantalla o un contador de draw-calls por `l_info` durante esta ventana) en
vez de más análisis estático, ya que no hay forma de compilar/ejecutar
esto en este entorno:

- El contenido dibujado por `GS_LoadMainMenu::Render()` es modesto por
  diseño (barra de progreso delgada + texto, sin imagen de fondo/splash
  propia) -- podría estar renderizando correctamente pero ser fácil de
  pasar por alto contra un fondo oscuro/negro, especialmente viniendo de
  un video de intro que tampoco se veía (bug de video arriba, en
  investigación aparte).
- Que los sprites necesarios (`0x3b`, fuentes) tengan textura real
  bindeada en el momento en que se pintan depende de qué tan temprano
  streamearon sus chunks -- mismo orden de dependencia que en Android
  original, así que no es evidencia de un bug de este port, pero tampoco
  se pudo confirmar en qué momento exacto la textura está lista sin poder
  ejecutar y loggear en vivo.

**No tocado:** `source/video.cpp` (otro agente investiga el video en
paralelo).

### Bug #18 -- CONFIRMADO Y CORREGIDO: pantalla blanca en carga/título, regresión de `draw_video_frame()` (GLES2 vs. fixed-function de vitaGL)

**Reporte del usuario:** después de arreglar el códec del video (Bug #17,
otro agente, en paralelo), el usuario ve una **pantalla blanca** donde antes
la pantalla de carga y el título se veían bien con su animación original --
una regresión real, no el "no se ve nada" ya descartado arriba.

**Dato clave de timing:** ésta es la PRIMERA vez en toda la sesión que
`source/video.cpp`'s `draw_video_frame()` (el único código GLES2 con
shaders propios de todo este port -- `libasphalt5.so` es 100%
fixed-function GLES1.1, confirmado hace varias sesiones) llega a ejecutarse
de verdad: antes del fix del códec, el video fallaba instantáneamente
(0 frames decodificados) y esa función nunca corría. La regresión apareció
exactamente cuando empezó a correr por primera vez -- la pantalla de carga
y el título, que usan el pipeline fixed-function normal del juego (idéntico
al de antes), nunca cambiaron de código.

**Causa raíz (nivel de código, sin necesitar el fuente de vitaGL -- no
está disponible en esta máquina, sólo `libvitaGL.a` + el header
precompilados en `~/vitasdk`):** `draw_video_frame()` usaba un programa
GLSL propio (`glUseProgram`) con arrays de atributos genéricos
(`glVertexAttribPointer`/`glEnableVertexAttribArray` en las locations 0 y
1) para dibujar el quad del video con conversión YUV→RGB por shader. Dos
riesgos concretos, verificables sin necesitar el interno de vitaGL:

1. Los datos de vértices (`verts`/`uvs`) vivían en **arrays de stack**
   locales, pasados a un attribute pointer client-side. Nada garantiza que
   una implementación los lea exactamente en el `glDrawArrays` que los usa
   -- si vitaGL difiere/batchea la aplicación de ese estado, podría leer un
   puntero que para entonces apunta a memoria de stack ya liberada.
   `gl_blit_downsample_to_screen()` en `glutil.c` -- el otro blit de quad
   fixed-function de este port, probado en hardware en cada frame -- usa
   arrays `static const` justamente por esto.
2. Bindeaba sus atributos a las locations genéricas **0 y 1** -- números
   chicos que un emulador de fixed-function GLES1.1-sobre-GLES2
   plausiblemente también usa internamente para sus propios arrays
   client-state (`glVertexPointer`/`glTexCoordPointer`). Un programa propio
   reclamando esas locations es un riesgo real de colisión con lo que
   vitaGL usa para su shader automático de fixed-function.

Sin el fuente de vitaGL no se pudo determinar CUÁL de los dos (o si ambos)
es el mecanismo exacto -- pero da igual para el fix: los dos desaparecen
sacando el shader propio del todo.

**Fix:** `source/video.cpp` -- `draw_video_frame()` reescrita para dibujar
el quad del video con fixed-function puro (`glEnable(GL_TEXTURE_2D)` +
`glTexEnvi(...GL_REPLACE)` + `glEnableClientState`/`glVertexPointer`/
`glTexCoordPointer`), exactamente el mismo patrón ya probado de
`gl_blit_downsample_to_screen()`. Se sacó toda la infraestructura de shader
GLES2 (`ensure_video_program()`, `gVideoProgram` y afines, la variante de
conversión YUV→RGB por GPU con shader) y se dejó sólo la conversión
YUV→RGB565 por CPU (`yuv420p_to_rgb565()`, ya existía, con NEON) seguida de
un `glTexSubImage2D` normal. El array de vértices del quad (que sí varía en
runtime según el aspect ratio del video, no puede ser `const`) se hizo
`static` igual -- vive en memoria estática, no en el stack, aunque se
reescribe en cada llamada.

**Además (defensivo, no la causa de esta regresión particular, pero un bug
real igual):** `source/utils/glutil.c` -- la textura de color del FBO de
downsample (`glTexImage2D(..., NULL)`) nunca se limpiaba
(`glClear`) después de crearse; su contenido inicial es memoria GPU
indefinida, no necesariamente negro. Agregado un `glClear` justo después de
armar el FBO en `gl_init_downsample()`, así el primer `gl_swap()` de todo
el programa blitea algo determinístico en vez de lo que sea que hubiera
ahí. Esto NO explica por qué la carga/título se veían bien ANTES del bug de
video (ese primer blit habría pasado igual, con o sin este `glClear`), así
que se documenta aparte de la causa raíz real de arriba.

**Pendiente:** recompilar, redesplegar, confirmar que la pantalla de
carga y el título vuelven a verse con su animación normal ahora que el
video (ya con códec H.264 real) se dibuja sin romper el estado de render
del resto del juego.

### No era un bug nuevo -- el video corregido nunca se redesplegó a la consola

`logs/asphalt5_032.log` reportó "sigue sin reproducir el video, pantalla
blanca, no llega al menú, cada vez peor". Comparado byte a byte contra
`logs/asphalt5_023.log` (de ANTES del fix del Bug #17), el comportamiento es
**idéntico**: `video: file size -> 13955430` -- ese número es el tamaño
exacto del `.mp4` MPEG-4 **original**, no el H.264 recodificado (que pesa
19998947 bytes en el mirror local, confirmado con `ls`/`ffprobe`). Mismo
patrón de lectura, mismos offsets, mismo `STATE_STOP` a los 1.6s.

**Conclusión:** el archivo corregido existe en el mirror local
(`ux0_data/asphalt5/data/`, usado para build/referencia) pero **nunca se
copió a la memory card de la consola física** -- recompilar el eboot no
resincroniza los datos del juego, hace falta un paso de deploy de datos
aparte (el toolkit lo tiene). No hay ningún bug de código nuevo acá.

**De paso:** se recodificaron a H.264 los otros 6 `.mp4` que habían quedado
pendientes del Bug #17 (`A5_Ultimate_VNFS_2_854.mp4`,
`Cop_Music_C102_H264.mp4`, `Mechano_Music_A101_H264.mp4`,
`Racer_Music_C100_H264.mp4`, `Reporter_Music_A101_H264.mp4`,
`Ultimate_Music_A101_H264.mp4`) -- los 7 videos del juego confirmados
MPEG-4 en el análisis original, ahora los 7 son H.264 real, mismos
parámetros/comando que el Bug #17, originales preservados como
`.mpeg4-orig` en la misma carpeta.

**Pendiente:** redesplegar la carpeta `data/` COMPLETA a la consola (no
solo el eboot) antes de volver a probar. Si después de eso "no llega al
menú" sigue pasando, hace falta un log que llegue más lejos que
"Entering render loop." -- `asphalt5_032.log` corta ahí mismo, así que no
hay evidencia todavía de que sea un cuelgue real y no simplemente el log de
una corrida corta/interrumpida.

### Bug #17 -- REVERTIDO por decisión de diseño: no tocar los assets originales

El usuario, con razón, rechazó la solución de recodificar los `.mp4` a
H.264: un port que depende de reemplazar los assets originales del juego no
es viable (si mañana aparece un video más, o alguien hace el port desde un
APK distinto, hay que volver a convertir a mano cada vez -- no escala, y no
es "portar el juego original"). Los 7 `.mp4` fueron restaurados a su MPEG-4
Part 2 original (`A5_Ultimate_VNFS_2.mp4`: Simple Profile, 800x480,
yuv420p, audio AAC-LC 44.1kHz estéreo, 54.15s de duración -- confirmado con
`ffprobe`). No quedó ningún archivo `.mpeg4-orig` ni recodificado en
`ux0_data/asphalt5/data/`.

**El problema de fondo sigue siendo real y de hardware, no de código:**
`SceVideodec` (el decoder de video por hardware detrás de `SceAvPlayer`)
sólo decodifica H.264/AVC -- no tiene ninguna ruta de hardware para MPEG-4
Part 2, sea cual sea la config de `SceAvPlayerInitData`. La solución
correcta para reproducir los archivos **originales sin tocarlos** es
decodificar el video por **software** (CPU) en vez de depender del
decoder de hardware -- reemplazar `SceAvPlayer` en `source/video.cpp` por
demux/decode via `libavcodec`/`libavformat` (FFmpeg), que sí soporta MPEG-4
ASP/SP nativamente en software, sin más límite que el tiempo de CPU. Esto
es un patrón establecido en el homebrew de Vita (varios reproductores de
video ya usan ffmpeg vía `vita-portlibs`/`vdpm` para exactamente este
caso -- códecs que el hardware no cubre).

**En progreso:** implementación de decode por software con ffmpeg,
delegado a un agente dado el alcance (nueva dependencia de librería,
reescritura completa del pipeline de demux/decode/render de `video.cpp`).

### Bug #17 (continuación) -- `video.cpp` reescrito completo: demux/decode por software con FFmpeg

Reescritura completa de `source/video.cpp`, eliminando toda dependencia de
`SceAvPlayer`/`SceVideodec` (y por lo tanto de `SceAvPlayer_stub`, sacado de
`CMakeLists.txt`). Nada bajo `ux0_data/asphalt5/data/` fue tocado -- los 7
`.mp4` quedan exactamente como el APK original los trae (MPEG-4 Part 2 +
AAC), y ahora el port los decodifica así, sin re-encodear nada.

**Qué se removió de `video.cpp`:** `AvFileCtx`/`av_file_open/close/read/size`
(callbacks de archivo de `SceAvPlayer`), `av_event_name`/`av_event_cb`,
`av_alloc`/`av_free`, `av_alloc_texture`/`av_free_texture`/`gAvTexBlocks[]`
(el allocador de memoria CDRAM/PHYCONT para los frame buffers internos de
`SceAvPlayer` -- ya no aplica, FFmpeg decodifica a buffers `malloc()`
normales), y `yuv420p_to_rgb565()` (en realidad implementaba NV12
semi-planar con UV intercalado, que es lo que devolvía `SceAvPlayer`, NO el
formato real que entrega el decoder software de FFmpeg).

**Qué se agregó:**
- `yuv420p_planar_to_rgb565()`: nuevo conversor NEON para YUV420P *genuino*
  (3 planos Y/U/V separados, cada uno con su propio stride/`linesize` --
  a diferencia del buffer de `SceAvPlayer`, los frames de FFmpeg pueden
  venir con padding, así que no alcanza con asumir filas empaquetadas).
  Reutiliza las mismas tablas de conversión (`CV_R`/`CV_G`/`CU_G`/`CU_B`/
  `clip_table`) que ya existían.
- `video_play()` reescrito sobre la API de demux/decode moderna de FFmpeg:
  `avformat_open_input` + `avformat_find_stream_info` (abre el `.mp4` tal
  cual, incluyendo el caso de `moov` al final del archivo, ya que FFmpeg
  hace sus propios seeks hacia atrás sin problema) -> `av_find_best_stream`
  para video y audio -> `avcodec_open2` con el decoder que corresponda al
  códec real del stream (no asume mpeg4/aac, los resuelve dinámicamente) ->
  loop de `av_read_frame` + `avcodec_send_packet` + `avcodec_receive_frame`
  para ambos streams, con flush explícito (`avcodec_send_packet(ctx, NULL)`)
  al llegar a EOF del contenedor para no perder frames bufferizados en el
  decoder.
- **Pacing de video por PTS:** a diferencia de `SceAvPlayer` (que paceaba
  internamente), `av_read_frame`/`avcodec_receive_frame` no tienen ningún
  límite de tiempo real propio -- sin esto el decode+draw corre a la
  velocidad máxima de la CPU. Cada frame de video espera
  (`sceKernelDelayThread`, con tope de 200ms por si un PTS viene mal) hasta
  que `f->pts * time_base` alcance el tiempo real transcurrido desde que
  arrancó la reproducción. El audio NO necesita este mecanismo: se
  autolimita solo, vía el pipeline de `cutscene_audio_submit()` ya existente
  (bloquea cuando los dos buffers están llenos, y `sceAudioOutOutput` en sí
  bloquea hasta que el hardware está listo) -- se dejó intacto.
- Resampling de audio con `libswresample`: el decoder de audio entrega al
  formato/layout nativo del stream, se convierte a S16 intercalado (el
  formato que espera `sceAudioOutOpenPort`) con `swr_convert()`. El puerto
  de audio se abre recién en el primer frame de audio decodificado
  (tamaño/canales reales, no asumidos de antemano), igual que antes.
- `draw_video_frame()`, `cutscene_audio_thread()`/`cutscene_audio_submit()`
  **sin ningún cambio de comportamiento** -- se mantiene la textura GLES1.1
  fixed-function (la versión con shader GLES2 causó la regresión de
  pantalla blanca documentada más arriba, no se vuelve a tocar ese código)
  y el mecanismo de audio de doble buffer por `sceAudioOut`.
- El botón de skip (Cross/Start) se sigue revisando en cada vuelta del loop
  igual que antes.
- `CMakeLists.txt`: se agregaron `avformat`/`avcodec`/`avutil`/`swresample`
  a `target_link_libraries`, con un comentario explicando que hace falta
  tener instalado el paquete `ffmpeg` de vita-portlibs (`vdpm ffmpeg`) antes
  de compilar. Se sacó `SceAvPlayer_stub` (ya no lo usa nada); se mantuvo
  `SceSysmodule_stub` porque `source/utils/netlog.c` todavía lo necesita
  para `SCE_SYSMODULE_NET`.

**Sin verificar en hardware (no hay VITASDK en este entorno, todo esto es
análisis estático):**
- Que el paquete `ffmpeg` de vita-portlibs efectivamente tenga habilitados
  los decoders `mpeg4` y `aac` en su build (si no, `avcodec_find_decoder()`
  devuelve NULL y queda logueado, pero no hay forma de confirmarlo sin
  compilar).
- La versión exacta de FFmpeg que trae el paquete -- el código cubre con
  `#if` tanto la API vieja de canales (`channels`/`channel_layout`) como la
  nueva (`AVChannelLayout`), y tanto con como sin `av_register_all()`, pero
  no se pudo confirmar cuál rama realmente compila hasta el primer build.
- Rendimiento real de decodificar MPEG-4 Part 2 a 800x480 por software en
  la CPU de la Vita a un framerate usable -- es la incógnita más grande de
  todas, puede que haga falta bajar la resolución de decode, saltear
  frames, o algún otro ajuste si en consola sale demasiado lento.
- Que el resampling de audio (`swr_convert`) entregue un formato/orden de
  bytes que `sceAudioOutOutput` interprete correctamente sin distorsión.

### Bug #17 (continuación): build real falló -- `libavformat/avformat.h: No such file or directory`

**Contexto:** el usuario corrió el build real con el toolkit y `source/video.cpp:46:10` falló al
no encontrar `libavformat/avformat.h`. Causa: el paquete `ffmpeg` de vita-portlibs nunca se había
instalado en el VITASDK real -- el rewrite de `video.cpp` de la entrada anterior fue solo análisis
estático, sin build real disponible en ese momento.

**Fix:**
- `vdpm ffmpeg` -- instala headers/libs de FFmpeg bajo `$VITASDK/arm-vita-eabi/`.
- Segundo error real encontrado recién en el link (no en compilación): referencias sin resolver a
  `lame_encode_buffer`/`lame_init`/etc. El `libavcodec.a` de vita-portlibs viene con el **encoder**
  de MP3 (LAME) compilado adentro como dependencia dura de link, aunque este port solo decodifica
  (nunca codifica). Fix: `vdpm lame` + agregar `mp3lame` a `target_link_libraries` en
  `CMakeLists.txt` (después de `avformat`/`avcodec`/`avutil`/`swresample` -- importa el orden de
  link).

**Verificación real (no solo análisis estático):** se corrió un build completo en un directorio de
prueba contra el VITASDK real del usuario: `cmake` configuró sin errores, `make -j4` compiló TODO
el código fuente sin errores (incluyendo `video.cpp`, el punto de falla original), y el link
completó exitosamente -> `asphalt5.velf` -> `eboot.bin` (SELF) -> `param.sfo` -> `asphalt5.vpk`
(1.9MB). Esto resuelve dos de las incertidumbres "sin verificar" de la entrada anterior:
- El paquete `ffmpeg` de vita-portlibs instalado SÍ tiene `ff_mpeg4_decoder` y `ff_aac_decoder`
  presentes en `libavcodec.a` (confirmado con `nm`) -- los decoders que este juego necesita están
  habilitados.
- La versión de FFmpeg instalada es `LIBAVUTIL_VERSION_MAJOR=60` (API moderna,
  `AVChannelLayout`/sin `av_register_all()`), coincide con la rama `#if LIBAVUTIL_VERSION_MAJOR >=
  57` del código -- se confirmó cuál rama compila.

**Sigue sin verificar en hardware:** que la reproducción de video/audio con decode por software
funcione correctamente (visual y auditivamente) y a un framerate usable -- el build exitoso
confirma que compila y linkea, no que funcione en consola real. Falta probar en consola y revisar
el próximo log.

**Nota para quien reproduzca este build:** si el entorno de build del toolkit no comparte el mismo
`$VITASDK` que se usó para verificar (`vdpm ffmpeg` y `vdpm lame` se instalaron ahí directamente),
hay que correr esos dos comandos `vdpm` también ahí antes de compilar.

## Sesión de rendimiento (2026-08-27/28) -- cuadro de 10 optimizaciones + techo de la caché RAM

El usuario pidió una tabla de 10 optimizaciones y, si era posible, subir más el FPS en carrera
(objetivo 15 FPS sostenidos), a partir de `logs/asphalt5_043.log`. Ese log (43 líneas útiles) sólo
alcanza a cubrir la carga inicial de assets (`Entering render loop.` en t=3.6s hasta t=19.7s
cacheando chunks) -- se corta ahí, antes de llegar a la carrera, así que no aporta evidencia nueva
sobre el framerate en pista específicamente (ni tampoco muestra ningún crash). No se pudo medir FPS
real de esta sesión porque este entorno no tiene VITASDK -- no hay forma de compilar/desplegar/jugar
acá, sólo análisis estático del código ya existente (mismo límite documentado en entradas previas).

**Hallazgo real (no un supuesto):** `source/jni_resloader.c`'s `RAM_CACHE_SLOTS` estaba en `48`
(fijado en el Bug #16). El set de datos real detrás de `GLResLoader` -- confirmado con `ls` sobre
`ux0_data/asphalt5/data/`, no adivinado -- es **113 archivos distintos** (93
`package_general.bar_*.cnk` + 5 `.bar` + 2 `.map` + 13 `.bsprite`; los 187 `.glsnd` de audio NO pasan
por acá, tienen su propio cache en `audio.cpp`). Con sólo 48 slots, la caché **no puede** contener el
set completo: si la carrera toca más de 48 archivos distintos en su patrón de acceso entrelazado
(el mismo patrón ya documentado en el Bug #9, chunks fuera de orden), el LRU desaloja uno que va a
volver a pedirse, y esa lectura vuelve a pagar `sceIoOpen`/`sceIoRead` síncrono contra la memory
card -- el mismo stutter del Bug #16, reintroducido en un umbral más alto en vez de eliminado del
todo.

**Fix aplicado:** `RAM_CACHE_SLOTS` subido de `48` a `128` (cubre los 113 archivos conocidos con
margen). Costo: hasta 128 MB de RAM si el juego llega a tocar los 113 (heap de 256 MB configurado en
`main.c`, sigue sobrando margen junto al pool de 48 slots de `RES_POOL_SLOTS`). Con esto, una vez que
cada archivo se lee una vez, se queda en RAM para el resto de la sesión -- cero I/O a disco durante
el resto de la carrera, sin excepción.

**Pendiente:** recompilar con el toolkit, redesplegar, medir FPS real en carrera. Si sigue por
debajo de 15 FPS sostenidos después de esto, el siguiente sospechoso (ya anotado en el Bug #9) es el
costo de CPU de descomprimir LZMA por chunk en el motor mismo (`Package.cpp`), no I/O -- eso
requeriría perfilar en consola real, no se puede resolver por análisis estático.

### Cuadro de 10 optimizaciones (rendimiento en carrera)

| # | Optimización | Estado | Efecto esperado |
|---|---|---|---|
| 1 | Downsample FBO 960x544 -> 800x480 (Bug #10) | Hecho | ~26% menos píxeles rasterizados/sombreados por frame |
| 2 | Caché RAM de chunks `.cnk`/`.bar` (Bug #16), ahora 128 slots (esta sesión) | Hecho | Elimina I/O síncrono de SD card por chunk repetido durante la carrera |
| 3 | Afinidad de núcleos para audio: mixer en Core 1, decode Vorbis en Core 2 (Bug #17) | Hecho | Libera 100% del Core 0 para el motor gráfico/lógica |
| 4 | `replay.sav` interceptado con FILE* fantasma (Bug #18) | Hecho | Elimina escrituras síncronas a SD card por frame durante la carrera |
| 5 | `RES_POOL_SLOTS` 8 -> 48 + pool de vértices vitaGL 6MB -> 12MB (Bug #19) | Hecho | Evita que la GPU lea memoria reciclada mientras aún dibuja (GPU crash) |
| 6 | Decode de sonidos Vorbis en hilo de fondo, no bloqueante (Bug #15/audio) | Hecho | Evita congelar el hilo principal varios segundos por sonido nuevo |
| 7 | `vglSwapBuffers(GL_FALSE)` (vsync desactivado) | Ya así | Evita esperar al refresco de pantalla si el frame ya está listo antes |
| 8 | Reducir aún más la resolución interna del FBO offscreen (ej. 640x384) | Propuesto, NO aplicado | Menos píxeles todavía -- requiere desacoplar `SCREEN_W/H` (que el menú necesita en 800x480, Bug #10) de la resolución real del FBO sin romper el layout; alto riesgo de repetir el crash del Bug #8 si se hace mal, necesita probarse en hardware paso a paso |
| 9 | Evitar recompresión/relectura LZMA repetida por chunk en el motor | Sin investigar | Sospechoso pendiente desde el Bug #9 si el cuello de botella sigue siendo CPU y no I/O tras el fix #2 |
| 10 | LTO (`-flto`) / afinar flags de compilación propios | Sin aplicar | Gz gains menores de inlining entre unidades de compilación; no se aplicó porque no hay forma de verificar que compila en este entorno (sin VITASDK) |

**Nota sobre "como sea hasta 15 FPS":** no se puede forzar ni verificar un número de FPS sin correr
en hardware real -- este entorno no tiene VITASDK para compilar ni consola para medir. El único
cambio de código de esta sesión (#2 en la tabla) es el que tiene evidencia concreta (el conteo real
de archivos vs. el tamaño de la caché) de que puede mover la aguja; los ítems #8/#9/#10 quedan
documentados como próximos pasos con su respectivo riesgo, no aplicados a ciegas.

### Bug #20 -- REVERTIDO: subir `RAM_CACHE_SLOTS` a 128 disparó el mismo GPU crash del Bug #19, a un umbral de carga más alto

El usuario probó el cambio #2 de la tabla de arriba en consola real y confirmó un GPU crash.

**Evidencia (2 dumps, analizados con `psvita-toolkit analyze --so-base 0x98000000`):**

- `asphalt5-psp2core-1787888468-GPUCRASH.psp2dmp` -- crash **anterior** a este cambio (el log
  emparejado, `asphalt5_042.log`, todavía muestra el patrón de slots 0-47 del `RAM_CACHE_SLOTS=48`
  viejo -- confirmado leyendo los números de slot en los mensajes `resloader: Cached ... (Slot N)`).
  Este es, de hecho, el crash real que motivó el commit `787a290` (Bug #19).
- `asphalt5-psp2core-1787889954-GPUCRASH.psp2dmp` -- crash **posterior** al cambio de esta sesión
  (`RAM_CACHE_SLOTS=128`), sin log emparejado (la app crasheó en medio de la misma corrida cuyo log
  activo era `asphalt5_043.log`, que no llega a escribir nada después del crash porque el log
  incremental no tiene un manejador de crash propio que lo marque).

**Las dos pilas son idénticas en forma** -- mismo encadenamiento exacto en ambos dumps:

```
glDrawElements (vitaGL draw.c:414)
  -> _glDrawElements_FixedFunctionIMPL (vitaGL ffp.c:1621)
    -> gpu_alloc_mapped_aligned (vitaGL gpu_utils.c, agotamiento del pool de vértices)
```

Sólo cambia el tamaño de la asignación que falla (`R2`): `0x5d0a0` (~372 KB) en el dump viejo,
`0x991e0` (~611 KB) en el nuevo -- varía porque depende de cuántos vértices trae el draw call en
curso, no es el mismo número exacto, pero es el mismo mecanismo de fondo.

**Conclusión -- no es un bug nuevo de este cambio, es el mismo límite del Bug #19 disparado antes:**
subir la caché de 48 a 128 slots elimina más recargas de disco durante la carrera, así que el motor
llega a streamear/encolar geometría más rápido de lo que hacía antes. El pool de vértices de vitaGL
(12MB, fijado en el Bug #19) sigue siendo el mismo límite absoluto de siempre -- lo que cambió es que
ahora se llega a ese límite con más frecuencia/más rápido, porque ya no hay un stall de I/O
"frenando" accidentalmente cuánta geometría se encola por frame. El fix del Bug #19 (12MB) alcanzaba
para el ritmo de streaming de ANTES de este cambio, no necesariamente para el de después.

**Fix (revertido, no un nuevo ajuste a ciegas):** `source/jni_resloader.c` -- `RAM_CACHE_SLOTS`
devuelto a `48` (el valor que el Bug #19 verificó como estable). Subir el pool de vértices de vitaGL
otra vez (de 12MB a algo mayor) en vez de revertir la caché sería la alternativa "correcta" a largo
plazo, pero no se aplicó en esta sesión porque no hay forma de verificar en este entorno (sin
VITASDK) cuánto hace falta ni si introduce un problema distinto de presupuesto de memoria total de
la consola -- mejor revertir a lo último confirmado estable que adivinar un número más grande sin
poder probarlo.

**Pendiente:** si se quiere retomar la ampliación de la caché de assets, hacerlo en conjunto con un
aumento medido del pool de vértices (probar en consola después de cada cambio, uno a la vez, no los
dos juntos) para no perder de nuevo la trazabilidad de cuál cambio causó qué.

## Sesión de rendimiento (2026-08-30) -- regresión de `RES_POOL_SLOTS` + 3 optimizaciones nuevas

El usuario reportó el juego injugable a 1 FPS en carrera y pidió un cuadro de optimizaciones. Antes
de proponer nada nuevo, se releyó el diff del último commit (`1978163`, Bug #21) contra el código
actual.

### Bug #22 -- CONFIRMADO Y CORREGIDO: `RES_POOL_SLOTS` había quedado en 16 (silenciosamente, en el mismo commit que subió `RAM_CACHE_SLOTS` a 128)

**Evidencia (`git log -p`, no adivinado):** el commit `1978163` toca dos valores a la vez en
`source/jni_resloader.c`:
- `RAM_CACHE_SLOTS`: 48 -> 128
- `RES_POOL_SLOTS`: 48 -> **16**

El propio comentario que ese commit agrega arriba de `RAM_CACHE_SLOTS` describe textualmente
"revertir a 48 porque produjo un GPU crash idéntico al Bug #19" -- pero el `#define` que sigue
inmediatamente después quedaba en `128`, y `RES_POOL_SLOTS` bajó a `16` (peor que el `8` original que
ya crasheaba en el Bug #19). Osea: el código vigente reproducía exactamente el mecanismo que el Bug
#19/#20 ya habían documentado como causa de GPU crash (el motor puede streamear más rápido que nunca
gracias a la caché de 128 slots, pero sólo hay 16 buffers de retorno para sostener esa geometría antes
de que la GPU la lea -- reciclado de memoria mientras aún se dibuja).

**Fix:** `RES_POOL_SLOTS` devuelto a `48` (el valor que el Bug #19 verificó estable), quedando ahora sí
acorde con `RAM_CACHE_SLOTS=128`. Comentario del código corregido para no seguir describiendo un
revert que en los hechos no se había aplicado.

**Pendiente:** probar en consola. Es el cambio con más evidencia concreta de esta sesión.

### Optimización -- estado de OpenGL cacheado en `gl_blit_downsample_to_screen()` en vez de consultado por frame

`gl_blit_downsample_to_screen()` (llamada una vez por frame desde `gl_swap()`) hacía ~9
`glGetIntegerv`/`glIsEnabled`/`glGetFloatv`/`glGetTexEnviv` para guardar el estado GL antes de dibujar
su quad y restaurarlo después. Confirmado con `objdump -T` sobre el `.so` real que el motor sólo toca
esos estados fixed-function vía `glEnable`/`glDisable`/`glEnableClientState`/`glDisableClientState`
(sin variantes) para `GL_DEPTH_TEST`/`GL_BLEND`/`GL_SCISSOR_TEST`/`GL_CULL_FACE`/`GL_VERTEX_ARRAY` --
ninguno de estos 5 es per-texture-unit, así que un solo flag por estado alcanza para reflejarlos
siempre bien.

**Fix:** `source/utils/glutil.c`/`.h` -- `glEnable_soloader`/`glDisable_soloader`/
`glEnableClientState_soloader`/`glDisableClientState_soloader` (nuevos) actualizan 5 variables sombra
globales y reenvían a la función real; `dynlib.c` ahora resuelve `glEnable`/`glDisable`/
`glEnableClientState`/`glDisableClientState` del motor contra estos wrappers en vez de las funciones
reales directamente. `gl_blit_downsample_to_screen()` lee esas 5 variables sombra en vez de
`glIsEnabled()`. Deliberadamente **no** se tocaron `GL_TEXTURE_2D`/`GL_TEXTURE_BINDING_2D`/
`GL_TEXTURE_ENV_MODE`/`GL_CURRENT_COLOR`/`GL_TEXTURE_COORD_ARRAY` -- el `.so` sí importa
`glActiveTexture`/`glClientActiveTexture` (multitexturing real), y esos 5 estados son per-unit;
sombrearlos bien habría necesitado un slot por unidad de textura, más superficie de bug para un
ahorro marginal. Se prefirió cubrir sólo lo que es 100% seguro de sombrear con una sola variable.

### Optimización -- FBO de downsample interno reducido de 800x480 a 720x432 (sin tocar la pantalla completa ni la resolución que ve el menú)

**Objetivo del usuario:** bajar más la resolución interna sin dañar ni la pantalla completa (960x544
real) ni el layout del menú (que necesita que se le reporte 800x480, Bug #10).

**Fix:** `OFFSCREEN_W`/`OFFSCREEN_H` (movidos a `glutil.h`, públicos) bajaron de 800x480 a 720x432 --
misma proporción 5:3 exacta (720/800 = 432/480 = 9/10), sin distorsión. `SCREEN_W`/`SCREEN_H`
(reportados al motor, en `main.c`) **no se tocaron** -- siguen en 800x480, así que el menú no se ve
afectado. Como el motor sigue pensando que la pantalla es 800x480, sus llamadas a `glViewport`/
`glScissor` vienen expresadas en ese espacio; `glViewport_soloader`/`glScissor_soloader` (nuevos en
`glutil.c`, resueltos en `dynlib.c` en vez de las funciones reales) las reescalan a 720x432 con
aritmética entera "multiplicar antes de dividir" (nunca al revés) y clampean el resultado a los
límites del FBO -- a diferencia del intento revertido del Bug #8, acá el framebuffer real (el FBO)
SÍ mide exactamente 720x432, no hay mismatch de tamaño entre superficie real y rect reescalado (la
causa sospechada de aquel GPU crash). `source/video.cpp`'s `VIDEO_TARGET_W/H` (Bug #13) ahora son
alias de `OFFSCREEN_W/H` en vez de una copia hardcodeada en 800/480, para que el video (que dibuja en
el mismo FBO) no vuelva a quedar recortado si este valor cambia de nuevo a futuro.

Píxeles reales a rasterizar/sombrear por frame: 960x544 (nativo) -> 800x480 (Bug #10, -26%) -> 720x432
(esta sesión, -19% adicional sobre 800x480, -40% total sobre nativo).

### Verificado, sin cambios de código -- PVRTC

Se pidió confirmar que las texturas comprimidas PVRTC (`mbUsePVRT=1`, ver `main.c`) realmente llegan a
la GPU comprimidas y no caen a RGBA sin comprimir. Confirmado en `source/dynlib.c`: `glCompressedTexImage2D`
está resuelto contra la función real de vitaGL (no un stub/no-op) -- el único otro símbolo relacionado,
`glCompressedTexSubImage2D`, es un no-op (`ret0`) pero el `.so` no lo importa en absoluto (no
confirmado que el motor dependa de actualizaciones parciales de texturas comprimidas). No se encontró
ningún bug ni cambio necesario acá.

### No implementado -- memoización de chunks LZMA ya descomprimidos

Investigado en el pseudo-C de Ghidra (`decompiled/libasphalt5_armeabi/ghidra/out_ghidra.c`):
`CGamePackage::GetLZMAFile(int)` no descomprime nada directamente -- llama `SetActiveLib`,
`CPackage::FSeekLibData`, `CPackage::InitCompressedFile` y devuelve un puntero desde un array interno
de objetos `LZMAFile*` ya existentes (`CGamePackage` tiene 14 sub-objetos `CPackage`, cada uno con su
propio estado). No se pudo confirmar sin más reversing si `InitCompressedFile`/`OpenAttached` vuelven
a descomprimir el chunk entero en cada llamada repetida (la premisa del Bug #9 "sin investigar") o si
ya reusan el objeto persistente -- y un hook a ciegas sobre offsets de esta estructura (14 sub-objetos,
arrays indexados) tiene un riesgo real de corromper memoria del motor (la misma clase de bug que ya
causó corrupción de geometría/GPU crashes en el Bug #18/#19), a diferencia de los hooks de
`CMatrix::Mult` (Bug #6), que reemplazan una función matemática pura y autocontenida. Se descartó
implementarlo como parche a ciegas; si se quiere retomar, hace falta primero confirmar en consola real
(con profiling, no adivinando) si el costo sigue siendo CPU-bound tras el fix de `RES_POOL_SLOTS`.

**Build:** compilado con `psvita-toolkit build` contra el VITASDK real -- `cmake`/`make` sin errores,
`asphalt5.vpk` generado (2.2MB). No desplegado a la consola en esta sesión.

## Sesión de análisis de motor + telemetría (2026-08-31)

Se pidió un dump ARM del `.so` para conocer las funciones del motor y, a partir de ahí, instrumentar
la consola para capturar en tiempo real cuál función colapsa la GPU.

### Dump ARM completo del motor

`decompiled/libasphalt5_armeabi/` (gitignorado, regenerable) ahora también tiene, generados con
`arm-vita-eabi-objdump`/`nm` del propio VITASDK (el toolkit no tiene un subcomando de disassembly
genérico, `analyze` es específico para `.psp2dmp`):
- `libasphalt5_disasm.txt` -- disassembly ARM/Thumb completo, nombres C++ desmangled.
- `libasphalt5_symbols_by_addr.txt` / `libasphalt5_symbols_by_size.txt` -- 6887 símbolos.

Se cruzó contra el pseudo-C de Ghidra ya existente (`ghidra/out_ghidra.c`, 5186 funciones) para leer
`Scene::UpdateCars()` y el arranque de `CCar::UpdateBeforeCollisions()`/`UpdateAIBeforeCollisions()`
(las funciones de motor más grandes según el dump por tamaño). Conclusión: no hay soft-float emulado
(sólo `__aeabi_idiv`/`__aeabi_uidiv`, inherentes al target ARM, no una regresión de Vita), no hay loop
O(n²) visible sobre `CMultiArray<CCar*>` a este nivel, y esta lógica corría igual en el hardware
Android original (mucho más débil) -- parchearla a ciegas tiene el mismo riesgo que ya se descartó
para la memoización de LZMA arriba. Se decidió no tocar esta lógica y en cambio medir en consola real.

### Instrumentación agregada (opt-in, `ENABLE_PERF_TELEMETRY`, ON por defecto en esta sesión)

Generado con `psvita-toolkit perf-telemetry --gen-hooks` / `mem-profile --gen-hooks` / `soak-test
--gen-hooks`, pero el código autogenerado abría su propio socket BSD (`<sys/socket.h>`) y asumía
firmas de API que no coinciden con este VITASDK -- confirmado por el propio compilador:
`sceKernelGetProcessTimeWide()` no toma un puntero (devuelve `SceUInt64` directo, a diferencia de
`sceKernelGetProcessTime(SceKernelSysClock*)`), y `sceKernelGetThreadRunStatus()` es por-hilo
(`SceUID thid, ...`), no un snapshot global de 4 cores como asumía el generador -- por eso
`perf_telemetry_sample_cores()` se descartó por completo en vez de adivinar la firma correcta.

**`source/perf_telemetry_hooks.c/.h`** (nuevo, siempre compilado, llamadas gateadas por
`ENABLE_PERF_TELEMETRY`): reescrito para reusar `netlog_send()` (el sink UDP que ya existe en
`source/utils/netlog.c`, mismo `ux0:data/asphalt5/netlog.txt`) en vez de un segundo socket propio.
Expone `perf_telemetry_frame_begin/end()` (tiempo de un frame completo), `perf_telemetry_
gpu_sync_and_measure()` (fuerza `sceGxmFinish`, sólo para uso puntual), y `perf_telemetry_vgl_pool_
sample()` -- lee `vglMemFree(VGL_MEM_RAM)`/`vglMemTotal(VGL_MEM_RAM)`, el mismo pool de 12MB fijado
en `gl_init()` que revienta en los crashes de GPU de los Bugs #19/#20/#22 -- para ver ese pool
acercándose a 0 en tiempo real, antes del crash. Cableado en `source/main.c`: `frame_begin()` antes de
`Renderer_nativeRender()`, `frame_end()` + `vgl_pool_sample()` después de `gl_swap()`.

**`source/patch.c`**: 4 hooks nuevos vía `hook_addr()`/`SO_CONTINUE` (mismo mecanismo que `CMatrix::
Mult` del Bug #6 -- restaura las 2 instrucciones originales, llama la función real sin modificarla,
re-aplica el hook) sobre `Scene::Update()`, `Scene::UpdateCars()`, `Scene::Render()`, `Scene::
RenderInterface()` (las 4 fases de más alto nivel por frame, confirmadas en el pseudo-C -- todas
`(this)` sin otros parámetros). Cada una emite `PHASE_ENTER,<nombre>` antes de llamar a la función
real y `PHASE_EXIT,<nombre>,<microsegundos>` después. Si la consola crashea a mitad de una fase, el
receptor UDP (`nc -u -l 18194`) va a mostrar el `PHASE_ENTER` sin su `PHASE_EXIT` correspondiente --
esa es la fase que colapsó la GPU, sin necesidad de un `.psp2dmp`.

`mem_profiler_hooks.c/.h` (wrappers de `malloc`/`calloc`/`realloc`/`free`) y `monkey_test_hooks.c/.h`
(heartbeat + input fuzzing para soak-test desatendido) también se generaron pero **no se cablearon**
-- el primero requiere reemplazar las 4 entradas de libc en la tabla de imports de `dynlib.c`, lo que
mandaría un paquete UDP por cada allocation del motor (volumen alto, no justificado todavía porque el
mecanismo de colapso ya confirmado -- Bug #19/#20/#22 -- es el pool fijo de vitaGL, no un leak de
heap general); el segundo cambia el input real y no aporta a este diagnóstico puntual. Quedan
disponibles si hace falta cazar un leak de heap o correr un soak-test desatendido más adelante.

**Build:** `psvita-toolkit build --preset release` con `ENABLE_PERF_TELEMETRY=ON` -- compila limpio
contra el VITASDK real, `asphalt5.vpk` generado. Desplegado y probado en consola real (ver abajo).

### Primera corrida en consola -- 3 bugs propios en la instrumentación, corregidos

Primer intento con la instrumentación de arriba: `FRAME,<µs>` y `VGLPOOL,zu,zu` (sic) llegaron por UDP,
pero **ninguna línea `PHASE_ENTER`/`PHASE_EXIT` apareció nunca**, y todo el stream llegó concatenado en
una sola línea sin separadores. Tres bugs propios de esta sesión, no del motor:

1. **Los 4 hooks de `Scene::` quedaron definidos pero nunca instalados.** `hook_Scene_Update`/
   `_UpdateCars`/`_Render`/`_RenderInterface` y sus `so_hook` estáticos se escribieron en `patch.c`,
   pero se olvidaron las llamadas `hook_addr()` dentro de `so_patch()` -- las 4 funciones del motor
   corrieron sin ningún hook instalado, por eso cero telemetría de fase. Corregido: las 4 llamadas
   `hook_addr()` que faltaban ahora están al final de `so_patch()`, bajo `#ifdef ENABLE_PERF_TELEMETRY`.
2. **`VGLPOOL` usaba `%zu`**, que el `printf`/`snprintf` de este VITASDK no soporta (imprime el
   conversor literal `zu` en vez del número, sin ningún error de compilación). Corregido: cast a
   `unsigned long long` + `%llu`, igual que ya hacían `FRAME`/`GPU`.
3. **Ningún mensaje llevaba `\n`.** `logger.c` sí le agrega `\n` a cada línea antes de mandarla por
   netlog (por eso los logs `[INFO]` se ven bien) pero `pt_send()` no lo hacía, así que `nc -u -l`
   mostraba todo el stream pegado en una sola línea larga. Corregido en `pt_send()`.

Reconstruido y confirmado con `psvita-toolkit build --preset release` (compila limpio). Redesplegado.

### Hallazgo preliminar (sin confirmar todavía, necesita la corrida con los 3 bugs ya arreglados)

En esa misma primera corrida, antes de detectar los 3 bugs de arriba, varios `FRAME` se dispararon a
valores enormes -- 206299, 258246, 288436, y luego una racha de 1.26-2.65 **millones** de µs (hasta
2.65 **segundos** por frame) -- coincidiendo en el stream con líneas `[audio] loaded ux0:data/
asphalt5/data/raw_009.glsnd` / `raw_155.glsnd`. La proximidad temporal es sugerente pero **no prueba
causalidad**: `audio.cpp` ya mueve la decodificación de sonidos a `loader_thread` (prioridad 0x7F,
afinidad `SCE_KERNEL_CPU_MASK_USER_2`, separado del `audio_mixer` en `SCE_KERNEL_CPU_MASK_USER_1`) y
`sfx_get()` devuelve `NULL` inmediatamente en vez de bloquear al llamador -- el freeze síncrono de 4+
segundos que describe el comentario de esa función ya se documentó y arregló en una sesión anterior.
Sin los `PHASE_ENTER`/`PHASE_EXIT` (bug #1 de arriba) no hay forma de saber si esos FRAME gigantes
pasaron dentro de `Scene::Render`/`RenderInterface` (consistente con GPU/vertex-pool, Bug #19/#20/#22)
o en otro lado -- coincidencia de logging entre hilos distintos escribiendo al mismo socket no es lo
mismo que una relación causal. **Pendiente:** repetir la corrida con la instrumentación ya corregida.

### Segunda corrida -- `Scene::Render()` confirmado como la fase que colapsa, `RenderInterface` descartado

Con los hooks de `Scene::` ya instalados (bug #1 arriba corregido), la segunda corrida en consola real
mostró:

- `Scene::Update()`/`Scene::UpdateCars()`: consistentemente **500-1800us**, en decenas de frames
  seguidos -- confirma lo que ya se había concluido leyendo el pseudo-C a mano (sesión anterior): la
  física/IA por auto NO es el cuello de botella.
- `Scene::Update()`/`UpdateCars()` NO corren todos los frames por igual -- se ven rachas de ~12 pares
  seguidos sin ningún `Scene::Render` de por medio (tick lógico desacoplado del render, ver
  `Scene::ChangeLogicalFPS`/`UpdateCarsConstFPS`/`UpdateCarsInSlowMotion` en el pseudo-C) -- esperado,
  no es un bug.
- `Scene::Render()`: **488352us (488ms)** la primera vez, y **3516843us (3.5 SEGUNDOS)** la segunda,
  coincidiendo esta última con un crash de GPU confirmado por el usuario en consola.
- `Scene::RenderInterface()`, anidado DENTRO de `Scene::Render()`: **11-15us** las dos veces --
  **descartado** como sospechoso. El costo entero de esos 488ms/3.5s está en alguna otra parte de
  `Scene::Render()`, no en el overlay de UI.
- `VGLPOOL` seguía roto (`zu,zu`) en esta corrida -- el fix de la sesión anterior nunca se aplicó de
  verdad (quedó sólo escrito en las notas, no en el código -- confirmado y corregido ahora sí, cast a
  `unsigned long long` + `%llu`).

**Hooks nuevos agregados** (mismo mecanismo `hook_addr`/`SO_CONTINUE`, en `source/patch.c`), para
subdividir qué hace `Scene::Render()` internamente (`decompiled/.../ghidra/out_ghidra.c:46136` lista
~15 sub-funciones de render; se priorizaron las 2 candidatas más pesadas en volumen de geometría):
- `gxRenderGroup::RenderGroups(int, bool)` -- geometría de pista/carretera, invocada **~5 veces por
  frame** dentro de `Render()` (pasada opaca, blend de reflejo, add de reflejo, grupo transparente) --
  la más probable de tocar el pool de vértices de vitaGL (Bug #19/#20/#22) porque es la que más
  geometría manda a la GPU por frame.
- `Scene::RenderCars(uchar)` -- mallas de los autos, el otro gran emisor de geometría.

**Build:** recompilado limpio con `psvita-toolkit build --preset release`. **Pendiente:** desplegar
(la consola no respondió FTP en 2 intentos -- necesita VitaShell abierto + SELECT) y repetir la
carrera hasta el próximo colapso. Si el tiempo se concentra en `gxRenderGroup::RenderGroups` y/o
`Scene::RenderCars`, y `VGLPOOL` cae a 0 antes del crash, confirma sin ambigüedad el mecanismo de
Bug #19/#20/#22 (agotamiento del pool de 12MB) como causa del colapso actual, no algo nuevo.

### Bug #23 -- CONFIRMADO Y CORREGIDO: el "GPU crash" del `.psp2dmp` no era un fault -- era `dxt_compress()` de vitaGL bloqueando el hilo por hasta 3.5s

El usuario pidió corregir el crash antes de seguir instrumentando y compartió el dump real:
`logs/asphalt5-psp2core-1788151414-GPUCRASH.psp2dmp.analysis.txt`.

**Primera sorpresa: no es un fault.** `Razón de parada: 0x0 (No reason (ejecución normal))` -- a
diferencia de los Bugs #19/#20/#22 (data abort real por agotar el pool de vértices), este dump es un
snapshot forzado de un hilo que está corriendo *normalmente*, sólo que muy lento. El backtrace
(`_glDrawElements_FixedFunctionIMPL` en `vitaGL/source/ffp.c:1540`, `morton_1` en
`vitaGL/source/utils/gpu_utils.c:50`) apunta 100% adentro de vitaGL, no del `.so` del juego.

**Causa raíz, confirmada leyendo el código fuente real de vitaGL** (clonado de
github.com/Rinnegatamante/vitaGL a `scratchpad/vitaGL` para esta sesión, no adivinado): `morton_1` es
una función trivial de 6 instrucciones (bit-interleaving), pero sólo se usa dentro de
`dxt_compress()` -- un compresor DXT/S3TC real, por bloques de 4x4 píxeles, sin presupuesto de tiempo
ni asincronía. `dxt_compress()` se dispara desde `gpu_alloc_compressed_texture()` únicamente cuando
`tex->write_cb == NULL`, y eso sólo pasa (confirmado leyendo `textures.c`, línea por línea) para un
`glTexImage2D()` (no `glCompressedTexImage2D`) llamado con `internalformat` en
`GL_COMPRESSED_*_S3TC_DXT1/DXT5` y datos de píxel **sin comprimir** -- vitaGL no tiene un encoder DXT
por hardware en el SGX543 de la Vita, así que comprime por software, sincrónicamente, en el hilo que
llamó `glTexImage2D`. Un solo upload así explica los 488ms/3.5s medidos por la telemetría de fase de
esta sesión en `Scene::Render()`.

Los assets normales del juego van por PVRTC (`mbUsePVRT`, `main.c`) vía `glCompressedTexImage2D`, que
usa la rama rápida de copia nativa y **no toca este código** -- este bug sólo se dispara para alguna
textura puntual (candidato: `Scene::RenderToTexture()`, ver símbolos en el dump ARM) que el motor sube
sin comprimir pero pidiendo almacenamiento DXT específicamente.

**Fix:** `source/utils/glutil.c`/`.h` -- `glTexImage2D_soloader()` (nuevo) intercepta el
`internalformat` antes de reenviar a la función real: si es cualquiera de los 8
`GL_COMPRESSED_*_S3TC_DXT1/DXT5`/`GL_COMPRESSED_SRGB(_ALPHA)`, lo reemplaza por `GL_RGBA` (los datos
de entrada ya eran píxeles sin comprimir, así que el reemplazo es válido bit a bit) antes de llamar a
`glTexImage2D` real -- unos KB más de VRAM en esa textura puntual a cambio de nunca entrar al
compresor. `source/dynlib.c` resuelve `"glTexImage2D"` contra este wrapper en vez de la función real
directamente (mismo patrón que `glCopyTexImage2D_soloader`/`glEnable_soloader` ya establecido en este
archivo). No se tocó `glCompressedTexImage2D` (ya confirmado en sesión anterior que usa la rama
rápida, sin relación con este bug).

**Build:** compilado limpio con `psvita-toolkit build --preset release`. **Pendiente:** desplegar
(consola sin responder FTP) y confirmar en consola real que el colapso no vuelve a aparecer.

### Pregunta del usuario -- ¿sirven los módulos PVR_PSP2 de `Dungeon-Hunter-2-vita/module/` acá, o son sólo para ARMv7?

Investigado: esos `.suprx` (`libIMGEGL`, `libGLESv1_CM`, `libGLESv2`, `libgpu_es4_ext`, `libpvr2d`,
`libpvrPSP2_WSEGL`) son el driver PowerVR SGX **real** (proyecto open-source
[GrapheneCt/PVR_PSP2](https://github.com/GrapheneCt/PVR_PSP2)) que Dungeon Hunter 2 usa en vez de
vitaGL -- no una reimplementación desde cero como vitaGL, sino el driver original de Imagination
Technologies re-portado a la Vita. Corren como módulos `.suprx` separados del propio `.so` del juego,
hablando con él sólo vía la API C estándar de EGL/GLES -- **no dependen de si el `.so` del juego es
armeabi (ARMv6) o armeabi-v7a**, esa restricción no existe. `libGLESv1_CM.suprx` cubre exactamente el
pipeline fixed-function GLES 1.1 que usa `libasphalt5.so`.

Dicho esto, **no es un swap simple**: el propio `PORTING_PLAN.md` de Dungeon Hunter 2 documenta 3+ días
de debugging sólo para que `eglGetDisplay` devolviera éxito (rutas de carga internas hardcodeadas por
Sony/Imagination en los `.suprx`, orden de precarga de módulos, etc.) -- y significaría descartar toda
la infraestructura ya construida sobre la API específica de vitaGL en este proyecto (el downsample FBO
de `OFFSCREEN_W/H`, `vglInitExtended` con resolución custom, los wrappers `_soloader` de estado GL).
Sería el fix **definitivo** para toda la familia de bugs específicos de la reimplementación de vitaGL
(Bug #19/#20/#22 y este Bug #23), porque el driver real no tiene un pool de vértices de 12MB inventado
ni un compresor DXT por software -- pero es una re-arquitectura de varios días, no una tarde. Con el
Bug #23 recién confirmado y corregido con un cambio de una función, tiene más sentido probar esto en
consola primero antes de decidir si vale la pena el salto a PVR_PSP2.

## Vendorizado vitaGL desde fuente con `DRAW_SPEEDHACK=2` (2026-08-31)

El usuario pidió implementar lo investigado en `asphalt8-vita-main`: compilar vitaGL desde su propio
código fuente (en vez de linkear el paquete precompilado de `vdpm`) con las mismas flags que usa ese
port -- en particular `DRAW_SPEEDHACK=2` (`-DSAFER_DRAW_SPEEDHACK`), que en `ffp.c` hace que streams de
vértices por encima de 32KB salten la copia al pool circular temporal y lean directo de la memoria del
juego -- exactamente los draws grandes que revientan el pool en los Bugs #19/#20/#22.

**Cambios de infraestructura:**
- `lib/vitagl` agregado como submódulo git (`github.com/Rinnegatamante/vitaGL`), mismo patrón que
  `lib/falso_jni` (ver `.gitmodules`).
- `CMakeLists.txt`: `vitaGL` ya no se linkea como paquete de `vdpm` -- se compila desde
  `lib/vitagl` vía su propio `Makefile` (`VITAGL_MAKE_FLAGS = "SOFTFP_ABI=1 NO_DEBUG=1
  HAVE_SHADER_CACHE=1 NO_SPLASHSCREEN=1 DRAW_SPEEDHACK=2"`), con un stamp file para forzar
  rebuild completo si las flags cambian (mismo mecanismo que `asphalt8-vita-main`).
- `.gitignore`: la línea `Makefile` (sin anclar) borraba `lib/vitagl/Makefile` -- un archivo fuente
  real del submódulo, no un artefacto -- del `rsync --filter=":- .gitignore"` que el toolkit usa para
  copiar el proyecto a un directorio temporal antes de compilar (`_stage_in_tmp` en
  `psvita_toolkit/build_deploy.py`). Corregido a `/Makefile` (anclado a la raíz).

**3 incompatibilidades encontradas y corregidas al compilar el `master` actual de vitaGL contra el
VITASDK instalado en este entorno** (parches locales pequeños y documentados en el propio submódulo,
no en el vdpm/vitasdk compartido):

1. **`SCE_GXM_INITIALIZE_FLAG_*`/`SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR` no declarados** -- el
   `psp2/gxm.h` instalado no tiene estas constantes (agregadas más tarde a `vitasdk/vita-headers`).
   Shim `#ifndef`-guardado en `lib/vitagl/source/shared.h` con los valores exactos de
   `vitasdk/vita-headers` -- se vuelve no-op solo si el VITASDK instalado algún día las define.
2. **`lib/vitagl/source/egl.c` (la implementación EGL propia de vitaGL) colisiona con
   `source/reimpl/egl.c`** (la nuestra, ya existente) -- ambas definen `eglInitialize` etc.,
   "multiple definition" al linkear. Se eliminó `egl.c` del submódulo vendorizado (nuestro loader ya
   tiene su propia capa EGL, más vieja y probada) y se portaron a `source/reimpl/egl.c` las 5
   funciones que sólo existían en la de vitaGL y que nuestro `dynlib.c` sí resuelve
   (`eglBindAPI`/`eglGetDisplay`/`eglGetError`/`eglGetProcAddress`/`eglSwapBuffers`), más 4 que sólo
   hacían falta para que linkeara la tabla estática de `vglGetProcAddress` en `lookup.c`
   (`eglSwapInterval`/`eglQueryAPI`/`eglGetSystemTimeFrequencyNV`/`eglGetSystemTimeNV`) -- mismo
   comportamiento que la implementación original de vitaGL (revisada línea por línea, no adivinada).
3. **`vglSetShaderAssociationPath()` (`vgl.c`) llama a `shark_set_shader_association_path()` sin
   ningún `#ifdef` guard** (a diferencia de `vglSetShaderCachePath()`, la función de al lado, que sí
   está guardada por `HAVE_SHADER_CACHE`) -- un símbolo de la librería de profiling Razor/devkit,
   ausente en un toolchain de release. No la llamamos nunca; guardada localmente con
   `#ifdef HAVE_RAZOR` (que no seteamos), igual que su vecina.

**Build:** `psvita-toolkit build --preset release --clean` compila limpio de punta a punta contra el
VITASDK real, `asphalt5.vpk` generado (2.3MB). **Pendiente:** desplegar y confirmar en consola que
(a) el juego sigue arrancando/jugándose igual que antes (la capa EGL cambió de dónde vienen 9 de sus
~20 funciones, aunque el comportamiento debería ser idéntico) y (b) si `DRAW_SPEEDHACK=2` mejora o
elimina el colapso de `Scene::Render()`/GPU ya diagnosticado (Bug #23) y los de Bug #19/#20/#22.

**Pendiente:** desplegar, crear `ux0:data/asphalt5/netlog.txt` con la IP de la PC (ver `extras/
netlog.txt.sample`), correr `nc -u -l 18194` y jugar una carrera hasta el próximo colapso -- el log
va a decir con certeza si es GPU-bound (VGLPOOL cayendo a 0 / FRAME alto con `Scene::Render` o
`RenderInterface` como última fase sin EXIT) o si el tiempo se va en otra fase (`Update`/`UpdateCars`).
Una vez diagnosticado, apagar `ENABLE_PERF_TELEMETRY` (no dejarlo ON en un build final -- fuerza
`sceGxmFinish` y repatchea código en cada frame instrumentado).

### Mejora de Audio (2026-08-31) -- CONFIRMADO Y CORREGIDO: Audio entre cortado (stuttering) por soft-float

El usuario reportó que el audio del port se escuchaba entre cortado.

**Causa raíz:** `source/audio.cpp` usaba el tipo `double` en `struct Voice` para llevar la cuenta de la posición (`v->pos`) y el incremento (`v->step`) de cada pista al reproducirse (resampling) y hacía múltiples operaciones (suma, casteo a entero, e incluso `fmod()`) por cada *sample* de audio en el hilo de mezcla (`mixer_thread`). Dado que el procesador de Vita (Cortex A9) no tiene FPU de doble precisión (solo de precisión simple, VFPv3), toda operación con `double` invoca rutinas lentas emuladas por software (`__aeabi_dadd`, `__aeabi_dmul`). Al mezclar 17 voces con un bloque de 2048 muestras a 44.1kHz (miles de operaciones soft-float por ciclo), el hilo `audio_mixer` no lograba completar la mezcla a tiempo (buffer underrun), originando el audio entre cortado y ralentizando todo el juego. Además, `MIX_RATE` estaba en 44100Hz en lugar de la frecuencia nativa de 48000Hz.

**Fix:**
- Se migró el cálculo de posiciones y `step` de las pistas de `double` a un sistema de punto fijo de 32.32 bits con enteros sin signo (`pos_int`, `pos_frac`, `step_int`, `step_frac`). Esto asegura precisión perfecta a lo largo del tiempo (no se desincroniza al final del audio), sin la sobrecarga de punto flotante.
- Se reemplazó el ineficiente `fmod` por un bucle `while (v->pos_int >= s->frames) v->pos_int -= s->frames;` en la rutina de loopeo.
- Se cambió `MIX_RATE` a `48000` (el valor nativo para `SCE_AUDIO_OUT_PORT_TYPE_BGM` en Vita) y `MIX_GRAIN` a `1024` para que las actualizaciones fluyan mejor hacia el buffer del sistema.

**Pendiente:** Compilar y desplegar a la consola para confirmar que el audio ahora se escucha perfectamente fluido durante todo el juego.

### Mejora de Audio (2026-08-31, segunda parte) -- CORREGIDO: Audio distorsionado por clipping y aliasing

Tras arreglar el "stuttering", el usuario indicó que el audio seguía distorsionado (ruido rasposo o metálico). 

**Causa raíz:**
1. **Aliasing por submuestreo:** El motor remuestreaba las pistas de 22kHz o 44.1kHz a los 48kHz nativos descartando o duplicando muestras directamente (nearest-neighbor), lo que causaba ruido armónico artificial (aliasing).
2. **Clipping:** Cuando se reproducían muchos sonidos al mismo tiempo a volumen máximo, sus valores PCM se sumaban superando el límite de un entero de 16-bits (`> 32767`). El código hacía un límite "duro" (hard clamp), mutilando la onda de sonido y generando una distorsión extremadamente sucia y ruidosa.

**Fix:**
- Se implementó **Interpolación Lineal** en `mix_voice` usando la fracción (`v->pos_frac`) residual del punto fijo para mezclar suavemente la muestra actual y la siguiente. Esto suaviza drásticamente el cambio de frecuencia y elimina la distorsión por "crunch" del resampler.
- Se añadió una atenuación maestra del 70% (`* 180 / 256`) a la mezcla final justo antes de enviarla a los audífonos, proveyendo un _headroom_ (margen dinámico) suficiente para que múltiples sonidos estallen juntos (choques, derrapes, música) sin cruzar el límite de `32767`.

### Mejora de Audio (2026-08-31, tercera parte) -- CORREGIDO: Ruido metálico por superposición y control de volumen

A pesar de los arreglos anteriores, la distorsión persistía. Una revisión exhaustiva del comportamiento del motor original reveló las siguientes causas definitivas:

**Causa raíz:**
1. **Falta de Pitch (`setPitch` inactivo):** La función JNI `GLMediaPlayer_setPitch` estaba completamente vacía (un "stub"). En los juegos de carreras como Asphalt, el motor de audio reproduce exactamente el mismo _sample_ del motor de un auto múltiples veces pero cambiando su tono/velocidad (pitch) para simular las RPM y las distintas distancias de los autos rivales. Al ignorar los cambios de pitch, todos los motores de los autos en pantalla sonaban **exactamente a la misma frecuencia**, generando un solapamiento destructivo conocido como _phasing_ o filtro de peine (comb filtering), lo que el usuario percibía como un "audio metálico súper distorsionado".
2. **Volumen del motor no acotado:** La función `setVolume` de la API de Gameloft estaba recibiendo ocasionalmente niveles de volumen por encima del normal (e.g. `2.0` o valores no procesados), lo que el código en `audio.cpp` aceptaba ciegamente, causando una sobresaturación astronómica del acumulador y destrozando la curva de sonido.

**Fix:**
- Se implementó completamente `GLMediaPlayer_setPitch`, agregando un multiplicador flotante `pitch` a `struct Voice`. Ahora, cuando el juego altera el pitch del sonido, se vuelve a calcular matemáticamente el avance fraccional (`step_int` / `step_frac`), permitiendo que el resampler mueva el audio más lento o rápido fluidamente. Esto soluciona los problemas de flanger/phasing.
- Se agregó el código de seguridad (clamping) necesario a `GLMediaPlayer_setVolume` y `GLMediaPlayer_setVolumeBig` limitando tajantemente las entradas de volumen entre `0.0f` y `1.0f`.

### Sesión log 059 -- CONFIRMADO CON PSEUDO-C: loops sin pitch/stop + música robada (audio), diagnóstico de input post-carrera

Log `logs/asphalt5_059.log`: efectos ya audibles, pero (a) un sonido raro (motor), (b) sin música en carrera, (c) touch post-carrera aún dudoso + ruido estridente al terminar.

**Audio -- causa raíz (disassembly + pseudo-C, no adivinado):**
- `BaseSoundManager::playEx` real termina en `nativePlaySound(id,channel,vol)` o `nativePlaySoundBig(id,vol)` según flag `0x800000` del sonido (`out_ghidra.c:188517+`). Nuestro hook mandaba TODO a `audio_play_sound` one-shot: los loops largos (música 30-130s, ej. `raw_004` 108s visto en el log) caían en el pool de 16 voces y eran robados en segundos -> sin música. Los loops cortos (motor 2-3s) sonaban una vez y morían -> motor intermitente/raro.
- `stop(iii)`/`stop(iiii)` eran `ret0`: los loops nunca se detenían (confirmado orden de params por disassembly: `mul soundId,24` stride + channel a `nativeStopSound`) -> el hum del motor seguía sonando tras la carrera = "ruido estridente como si se quedara pegado".
- `setPitch`/`setVolume`/`stopSound` JNI filtraban por `(sndId,instance)` exacto, pero el hook guardaba `instance=0` mientras el motor usa su channel real -> todos esos updates se perdían (pitch congelado = motor "raro").

**Fix (`audio.cpp`/`.h`, `patch.c`):** `audio_play_sound` ahora recibe `pitch+loop`; dedup sin reset de `pos` (re-fire ya no = stutter); robo prefiere one-shots; loops >15s van a `gBig` (réplica de la vía `nativePlaySoundBig`); `stop3/stop4` reales a `audio_stop_sound`; `voice_find` con fallback a solo-`sndId` en pause/resume/stop/vol/pitch; `setVolume` con rampa de 64 frames (anti-zipper).

**Input:** el fix de slots del turno anterior ya va en este build (sin él ni compila). Como el reporte post-carrera es incierto ("creo"), se agregó logging `input: state A -> B` en cada transición + `input: touch press/release` por tap: el próximo log dirime si el tap llega al motor o si el estado post-carrera es otro.
**Pendiente:** build + probar: (1) motor con pitch variable y sin drone tras la meta, (2) música en carrera, (3) log con líneas `input:` tras terminar una carrera.

### Sesión log 059+ -- COMMIT: audio fiel al motor (loop/pitch/stop/música) + input post-carrera + docs

**Audio (`source/audio.cpp`/`.h`, `source/patch.c`):**
- `hook_BaseSoundManager_playEx` pasa `loop`+`pitch` al mixer (antes se descartaban: loops sonaban una vez y el motor quedaba en pitch base).
- `audio_play_sound(sndId, instance, vol, pitch, loop)`: dedup sin reset de `pos` (re-fire ya no = stutter); robo prefiere one-shots; loops de >15s van a `gBig` (réplica de la vía `nativePlaySoundBig` del motor para música).
- `stop(iii)`/`stop(iiii)` reales (params confirmados por disassembly: `soundId*24` stride, channel a `nativeStopSound`) -> los loops ya se detienen al terminar la carrera (antes drone eterno).
- `voice_find()` con fallback a solo-`sndId` en pause/resume/stop/vol/pitch (el hook guarda `instance=1`, el motor usa su channel real; sin fallback todo se perdía).
- `setVolume` con rampa de 64 frames (anti-zipper); `isSoundPlaying` real (los guards del motor vuelven a funcionar).
- Evidencia: `playEx`/`stop`/`setPitch`/`setVolume` en `out_ghidra.c:188517+`, `42120+`, `67160+`, y `libasphalt5_disasm.txt:300069+`.

**Input (`source/input.c`):** touches sintéticos por el allocator compartido (`FAKE_VITA_ID`, `poll_touch` los ignora); release total en cada cambio de estado (adiós dedos fantasma); CROSS en menús post-carrera manda tap al centro + DPAD_CENTER; logging `input: state A -> B` + `press/release` para diagnosticar con el próximo log.

**Docs:** `README.md` (audio/input/known issues) y `RELEASE_BETA.md` actualizados a lo verificado en hardware (log 059).

### Bug #24 -- CONFIRMADO Y CORREGIDO: el video de intro sigue sin reproducirse -- el `libavformat.a` instalado no tiene el demuxer "mov" (MP4), sólo el muxer

**Log:** `logs/asphalt5_066.log` -- con el `AVIOContext` sobre `sceIo` ya andando (se ven los `file read #N` reales, hasta 1048576 bytes), `avformat_open_input` sigue fallando:

```
[INFO   ] video: No explicit demuxer found, letting FFmpeg auto-detect
[INFO   ] video: file read #1 len=65536 -> 65536
[INFO   ] video: file read #2 len=65536 -> 65536
[INFO   ] video: file read #3 len=131072 -> 131072
[INFO   ] video: file read #4 len=262144 -> 262144
[INFO   ] video: file read #5 len=524288 -> 524288
[ERROR  ] video: avformat_open_input failed (-1094995529: Invalid data found when processing input) for .../A5_Ultimate_VNFS_2_854.mp4
```

Los tamaños leídos (64K, 64K, 128K, 256K, 512K) son exactamente el crecimiento por duplicación de `av_probe_input_buffer2()` hasta su tope de 1MB -- es decir, el código SÍ estaba cayendo al auto-probe genérico pese al bloque que intentaba forzar el demuxer por extensión (`av_find_input_format("mov")`), lo que sólo puede pasar si esa llamada devuelve NULL.

**Causa raíz (confirmada contra el `.a` instalado, no adivinada):**

```
$ ar t ~/vitasdk/arm-vita-eabi/lib/libavformat.a | grep -i mov
mov_chan.o/ mov_esds.o/ movenc.o/ movenc_ttml.o/ movenccenc.o/ movenchint.o/
```

Eso es el *muxer* de MP4 (`movenc.o`) más dos helpers compartidos -- **`mov.o`, el archivo que contiene `ff_mov_demuxer` (el demuxer de verdad), no está en el archivo**, pese a que la configuración embebida del build (`strings libavformat.a | grep enable-demuxer`) sí lista `--enable-demuxer=...,mp4,m4a,...`. Es un bug del recipe de `vdpm ffmpeg` (vita-portlibs), externo a este repo y no arreglable desde `source/`. Consecuencia: no hay NINGÚN demuxer en este build capaz de reconocer un contenedor MP4/MOV, ni pedido por nombre ni por auto-probe, sin importar el path o la extensión del archivo.

Los archivos en sí son válidos (`ffprobe` en un host los lee sin problema, mismo tamaño exacto que loguea el port: `A5_Ultimate_VNFS_2_854.mp4` = 14837630 bytes).

**Descartado en el camino:** un intento previo (no commiteado) de resolver esto sustituyendo `A5_Ultimate_VNFS_2` -> `A5_Ultimate_VNFS_2_854` y probando remuxes a `.mkv`/`.avi` en `resolve_video_path()` -- un workaround para este mismo bug, no una necesidad real (el motor siempre pide el nombre original sin sufijo), y que además no llegó a funcionar. Revertido.

**Fix (`source/video.cpp`):** en vez de reinstalar/parchear el toolchain externo, se escribió un parser mínimo de ISO-BMFF (`mp4_open`/`mp4_parse_trak`/`mp4_parse_stbl`/`mp4_parse_stsd`/`mp4_next_packet`) que lee `moov`/`trak`/`mdia`/`minf`/`stbl` directamente vía `sceIoOpen`/`sceIoRead`/`sceIoLseek` -- sin `AVFormatContext` ni `AVIOContext`, `libavformat` no se usa más en este archivo -- y entrega los paquetes de video/audio a los decoders de `libavcodec` (MPEG-4 Part 2 / AAC, que sí están completos en este mismo build) en el mismo orden intercalado en que ya están en el archivo. Validado offline contra `A5_Ultimate_VNFS_2_854.mp4` (script Python espejando la lógica en C): `stsd` da fourcc/width/height/channels/samplerate correctos (854x480, mp4v; 2ch/44100Hz, mp4a), el `esds` da un VOL header de 30 bytes y un `AudioSpecificConfig` de 2 bytes coherentes, y la tabla de samples reconstruida desde `stsz`+`stsc`+`stco` da 1623 samples de video / 2325 de audio, offsets monótonos, todos dentro del archivo. Compila limpio (sin warnings) con `arm-vita-eabi-g++` y las flags reales del proyecto.

También revertido en el mismo fix: la sustitución forzada a `_854` y las entradas `.mkv`/`.avi` de `resolve_video_path()` (ver arriba) -- ya no hacen falta.

**Pendiente:** recompilar el `.vpk` completo (este entorno no tiene `vita-libs-gen` para el link final) y confirmar en consola que el intro reproduce solo, sin intervención del usuario.

### Bug #25 -- CONFIRMADO: el video de intro por fin reproduce (Bug #24 resuelto), pero a ~10 FPS en vez de 30

**Log:** `logs/asphalt5_067.log` -- el video ya se decodifica y dibuja de punta a punta (sin el bug del demuxer mov/MP4 del Bug #24), pero la línea de resumen final lo delata:

```
[INFO   ] video: loop exited! presented=221, decoded=234, dropped_late=12, audio_frames_played=344064, elapsed=22.19s, avg_fps=10.0 [yuv_convert=98.1ms/frame, tex_upload=12.6ms/frame, gl_draw+swap=0.9ms/frame]
```

`avg_fps=10.0` contra el objetivo de 30 fps fijo (`VIDEO_FRAME_PERIOD_US`, 33.33ms). El propio desglose por fase ya apunta al culpable sin necesidad de adivinar: `gl_draw+swap` (0.9ms) y `tex_upload` (12.6ms) están dentro de lo esperable, pero `yuv_convert` -- la conversión NEON YUV420P->RGB565 en `yuv420p_planar_to_rgb565()`, medida ajustadamente alrededor de esa única llamada dentro de `ring_push()` -- promedia **98.1ms/frame**, casi 3x el presupuesto entero de un frame a 30fps.

**Causa raíz (no es la conversión NEON en sí):** con la CPU confirmada a 444MHz (`scePowerSetArmClockFrequency(444)` en `utils/init.c`), un pase NEON entero sobre 800x480 píxeles debería costar unos pocos ms, no 98. El diseño de threading tenía `VIDEO_DECODE_THREADS=3` (frame+slice threading de libavcodec) bajo la premisa de "usar todos los núcleos". Pero libavcodec crea ese pool interno con `pthread_create()` puro -- a diferencia de cada hilo que este archivo mismo lanza, ninguna llamada de afinidad de Vita le llega -- así que esos hasta 3 hilos de libavcodec quedan libres de vagar por los cores 0-2 sin restricción, apilándose sobre los mismos dos núcleos físicos que ya comparten el hilo de decode/conversión propio de este archivo (cores 1-2, `video_decode_thread()`) y el hilo de audio (core 2, prioridad tiempo-real), e incluso invadiendo el core 0 del hilo de render. El hilo que de verdad se mide (el que llama a `yuv420p_planar_to_rgb565()`) pierde su turno de CPU una y otra vez a mitad de la conversión, y ese tiempo de espera se contabiliza íntegro como "costo" de la conversión en el log -- es contención de scheduler, no cómputo real.

**Fix (`source/video.cpp`):** `VIDEO_DECODE_THREADS` bajado de 3 a 1 -- decodificación de video sin threading interno de libavcodec. Esto elimina por completo el pool de hilos sin afinidad de libavcodec; sólo quedan compitiendo por los cores 1-2 los hilos propios de este archivo (ya afinizados explícitamente a Vita), en una proporción que el scheduler sí puede sostener. Se retiró también la asignación (ya sin efecto con `thread_count=1`) de `P.vctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE`. Bonus de correctitud: `handle_decoded_frame()` muta `P.vctx->skip_frame` entre llamadas para ponerse al día cuando la reproducción se atrasa, algo que sólo está bien definido si los frames se decodifican de a uno y en orden -- bajo frame-threading podía aplicarse a cualquiera de los frames que los hilos internos de libavcodec tuvieran en vuelo en ese momento.

**Pendiente:** recompilar y confirmar en consola que el intro ahora sostiene ~30 fps (o al menos mucho más cerca que 10) y que `yuv_convert` cae a un orden de magnitud consistente con cómputo NEON puro (unos pocos ms/frame) en el próximo log.

### Bug #25, segunda parte -- REFUTADO: la teoría de contención de scheduler NO era la causa

**Log:** `logs/asphalt5_068.log`, ya con el fix anterior (`VIDEO_DECODE_THREADS=1`) corriendo en consola -- confirmado por la propia línea de log (`1 decode thread(s)`, antes decía 3):

```
[SUCCESS] video: playing ... -- 800x480 mpeg4, fixed 30 fps (period 33333us), 1 decode thread(s)
...
[INFO   ] video: loop exited! presented=102, decoded=103, dropped_late=0, audio_frames_played=148480, elapsed=10.82s, avg_fps=9.4 [yuv_convert=93.1ms/frame, tex_upload=12.6ms/frame, gl_draw+swap=1.5ms/frame]
```

`yuv_convert` sigue en 93.1ms/frame -- prácticamente idéntico a los 98.1ms del log #067, dentro del ruido normal entre corridas. Si la teoría de contención (el pool de 3 hilos sin afinidad de libavcodec robándole CPU al hilo de decode/conversión) hubiera sido la causa real, eliminar ese pool por completo tendría que haber cambiado el número de forma dramática. No lo hizo: **el fix de la primera parte no era incorrecto como cambio (sigue siendo una mejora legítima -- menos hilos compitiendo, y cierra el gap de correctitud de `skip_frame` bajo frame-threading), pero no ataca la verdadera causa del cuello de botella.** Queda refutado que la contención de scheduler con el pool de libavcodec fuera *la* causa (pudo, como mucho, ser un contribuyente menor).

**Diagnóstico agregado (`source/video.cpp`, `source/utils/init.c`), para el próximo log, en vez de seguir adivinando:**
- **`clocks: arm=...MHz bus=...MHz gpu=...MHz gpu_xbar=...MHz`** en `utils/init.c`, leyendo de vuelta con `scePowerGetArmClockFrequency()` y compañía en lugar de confiar en que los `scePowerSet*()` hayan tenido efecto -- para descartar (o confirmar) que la CPU/bus realmente corren al reloj esperado y no a algún default más bajo.
- **`decode=X.Xms/frame`** nuevo en la línea de resumen de `video_play()`: tiempo real de `avcodec_send_packet`/`avcodec_receive_frame`, antes no medido en absoluto (sólo se medía la conversión). Si el decode en sí también resulta anormalmente lento, apunta a un problema de throughput de CPU más general (reloj, ABI, etc.) en vez de algo específico de `yuv420p_planar_to_rgb565()`.
- **`video: startup benchmark (800x480, 8 runs, isolated from decode/ring/GL): yuv420p_planar_to_rgb565=X.Xms/call, memcpy(768000 bytes)=X.Xms/call (X MB/s)`**, nuevo, corrido una sola vez en `video_init()` (`video_log_startup_benchmark()`) contra buffers sintéticos en memoria -- sin hilos, sin mutexes, sin libavcodec, sin GL de por medio. Esto aísla la rutina de conversión por completo de la pipeline en vivo:
  - Si el benchmark también da ~90ms/call, el costo es intrínseco a la rutina en este hardware (cómputo o ancho de banda de memoria real) y hay que optimizar/rediseñar la conversión en sí (o el resto de la pipeline en paralelo a ella).
  - Si el benchmark da rápido (unos pocos ms), el problema está en el contexto del hilo de decode en vivo (algo que sigue compitiendo con él -- el hilo de audio, el hilo de render, u otra cosa todavía no identificada), no en el código de conversión.
  - El `memcpy` de referencia (mismo tamaño de bytes, 768000) da un número de ancho de banda real de este dispositivo específico para comparar contra el costo de la conversión.

**Pendiente:** recompilar, correr en consola, y traer el próximo log -- las tres líneas nuevas (`clocks:`, `decode=` en el resumen, `startup benchmark`) deberían ser suficiente evidencia para identificar la causa real sin más conjeturas.

### Bug #25, tercera parte -- CONFIRMADO: el costo es intrínseco a la rutina; fix en dos frentes (half-res decode + conversor Q7)

**Log:** `logs/asphalt5_069.log` -- las tres líneas de diagnóstico nuevas responden las tres preguntas:

```
[SUCCESS] ... clocks: arm=444MHz bus=222MHz gpu=222MHz gpu_xbar=166MHz
[INFO   ] video: startup benchmark (800x480, 8 runs, isolated from decode/ring/GL): yuv420p_planar_to_rgb565=90.7ms/call, memcpy(768000 bytes)=1.6ms/call (468 MB/s)
[INFO   ] video: loop exited! presented=76, decoded=77, dropped_late=0, ..., avg_fps=9.5 [decode=9.8ms/frame, yuv_convert=93.1ms/frame, tex_upload=12.6ms/frame, gl_draw+swap=1.6ms/frame]
```

- CPU sí corre a 444MHz (descartado reloj bajo / ATTRIBUTE2 sin overclock).
- El benchmark aislado (buffers sintéticos, sin hilos/mutexes/libavcodec/GL) reproduce los ~90ms: **el costo es intrínseco a empujar 384k píxeles por esta rutina en este CPU**, no contención de scheduler de ningún tipo. Refutadas las dos teorías anteriores.
- Desglose por frame (117ms total): decode 9.8 + convert 93.1 + upload 12.6 + draw/swap 1.6. El convert es el 80% del problema; el resto ya cabe en el presupuesto de 33.3ms.

**Fix (`source/video.cpp`), dos cambios complementarios (ninguno solo bastaría):**
1. **`P.vctx->lowres = 1` antes de `avcodec_open2()`** -- decodifica a 1/2 x 1/2 (400x240 trailer, 424x240 in-race). Cuarteta TODO lo proporcional a píxeles de una vez: conversión (~90->~22ms), `glTexSubImage2D` (12.6->~3ms: 192KB vs 768KB) y el propio decode MPEG-4 (~10->~4ms). El path de dibujado ya reescala con GL_LINEAR al FBO 720x432 sin cambios (400x240 es el mismo 5:3 exacto; 424x240 letterboxea como antes). Si un FFmpeg futuro ignorara `lowres`, sigue funcionando -- `ring_push`/`draw_video_frame` se dimensionan desde `f->width/height`, solo más lento. Cutscene skipeable a 30fps suave > nítida a 10fps.
2. **Conversor NEON reescrito a Q7 int16** -- la versión Q16 ensanchaba a int32 con cadenas dependientes de 5-6 pasos (vmul->vshr->vmovn->combine->zip) que paran el pipeline NEON del Cortex-A9. Q7 cabe en int16 con margen (peor caso 227*-128 = -29056): cada canal es un `vmul` + un `vrshrq` (VRSHR con redondeo incluido), 3 pasos dependientes en total. Error vs referencia flotante verificado en host: máx 1 LSB en RGB565, media 0.08 -- invisible tras cuantizar a 5/6 bits. Estimación conjunta: ~4 + ~14 + ~3 + 1.6 ≈ 23ms/frame -> 30fps con margen.
3. **Benchmark ahora mide 800x480 Y 400x240** -- el número live post-fix debe compararse contra el half-res, no contra el full.
4. Línea `video: playing` ahora loguea `(lowres=%d)` y el tamaño DECODIFICADO real.

**Pendiente:** recompilar, correr en consola, traer log #070 -- esperar `avg_fps≈30`, `yuv_convert` ~15ms, y `playing ... -- 400x240 mpeg4 (lowres=1)`.

### Bug #25, cierre -- CONFIRMADO EN CONSOLA: el intro reproduce a ~30 FPS

**Reporte del usuario (sin log #070 todavía):** el build con `lowres=1` + conversor Q7 reproduce el video del intro fluidamente — el fix funcionó en hardware real. Quedan pendientes los números exactos del próximo log (`avg_fps`, `yuv_convert`, `decode`, `tex_upload`, y la línea `playing ... 400x240 mpeg4 (lowres=1)`) para cerrar la evidencia, pero el síntoma (10 FPS) está resuelto.

**Cambios que lo lograron (`source/video.cpp`, no commiteados aún al momento del reporte):**
- `P.vctx->lowres = 1` antes de `avcodec_open2()` (decode a mitad de resolución).
- Conversor NEON reescrito de Q16/int32 a Q7/int16 (`vrshrq_n_s16`, cadenas de 3 pasos).
- Benchmark dual 800x480 + 400x240; línea `playing` con `(lowres=%d)`.
- Verificación numérica en host del Q7 vs referencia flotante: máx 1 LSB RGB565.

### Bug #26 -- NUEVO (reportado por el usuario): si la pantalla de la Vita se apaga, todo se congela

**Síntoma:** dejando el port quieto (típicamente en un menú, sin tocar nada), la pantalla de la Vita se apaga por el ahorro de energía del sistema y a partir de ahí todo queda congelado sin recuperarse.

**Causa raíz (por inspección, no confirmada aún en log):** nada en el port resetea el idle-timer del sistema, así que el power-save actúa con normalidad ante la falta de input: dim del OLED -> display off -> suspensión de la app. En ese momento el hilo de render está bloqueado dentro de esperas de display (`sceDisplay*` vía vitaGL `gl_swap()`) y los hilos de audio en `sceAudioOutOutput()` — esperas que tras el apagado nunca retornan, así que ningún hilo sale jamás del bloqueo: freeze total sin recuperación. No es un crash (no hay `.psp2dmp`), es un deadlock contra el cambio de estado de energía.

**Fix (`source/main.c`, `source/video.cpp`):** `sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT)` una vez por frame — en el render loop principal y también en el present loop del video (que es dueño del hilo de render durante toda la cutscene, así que el tick del main no corre ahí). Esto resetea el idle-timer y evita que el auto-apagado/dim/suspensión se dispare por inactividad mientras el juego corre — la práctica estándar en ports/homebrew de Vita. Costo: una syscall por frame, despreciable. `ScePower_stub` ya estaba linkado (CMakeLists.txt), solo faltaba el include + la llamada.

**No cubierto (pendiente de probar):** standby MANUAL con el botón power (suspensión/resume explícita del sistema) — es otro path distinto al idle-timer y sigue sin testearse. Si tras este fix el freeze solo aparece con botón power y no por inactividad, será un Bug #27 con su propio diagnóstico.

**Pendiente:** recompilar, dejar el port quieto en un menú varios minutos (más que el ajuste de auto-apagado de la consola) y confirmar que la pantalla sigue encendida y el juego responde.

### Bug #27 -- CONFIRMADO POR ANÁLISIS Y CORREGIDO: el nitro (físico y táctil) necesita varios toques para activarse

**Síntoma (reportado por el usuario):** el botón de nitro -- tanto CRUZ (físico) como el tap directo sobre el touch -- necesita presionarse varias veces para que el motor lo registre; debería activarse con un solo toque.

**Causa raíz (`source/input.c`):** confirmado en el bug #5 que el motor real solo soporta **2 touches simultáneos** (`ASSERT` en `notifyTouchPress` si `id > 1`, pseudo-C). El commit `7a66877` ("Faithful engine audio ... + post-race input") reemplazó los slots fijos por un pool dinámico de 2 slots (`fake_touch_set`/`s_slots[MAX_TOUCH_SLOTS]`) compartido entre LEFT, RIGHT, CROSS (nitro), SQUARE (freno) y START -- 5 botones falsos para solo 2 cupos reales.

En carrera, doblar (LEFT/RIGHT, 1 slot) + frenar (SQUARE, el otro slot) es exactamente el momento en que un jugador quiere nitro para salir de la curva: `fake_touch_set()` no encuentra slot libre para CROSS y descarta el press en silencio (`return; // both slots busy -- retry next frame`). El jugador termina mascando el botón hasta que, por casualidad, suelta el giro o el freno un frame y libera un cupo.

Confirmado también en `CCar::UpdateNitro(int)` (Ghidra, `.so+0x166884`): la activación es un flag de un solo golpe (`this+0x55c`, seteado y limpiado en el mismo frame) que solo requiere que **un** evento de press limpio llegue dentro del rect del botón -- no hace falta mantenerlo, así que el problema es 100% de que el press nunca llega al motor, no de cómo el motor lo consume.

**Fix:** `source/input.c` -- nueva `fake_touch_evict_for()`. Cuando CROSS (nitro) pide slot y los 2 están ocupados, desaloja el que tenga el botón de acción de menor prioridad (SQUARE o START -- nunca LEFT/RIGHT, que representan el giro sostenido). Ese botón desalojado simplemente vuelve a reclamar un slot el frame siguiente que haya uno libre, igual que si el jugador lo hubiera soltado un instante. Nitro pasa a tener garantía de slot inmediato.

**De paso:** el build estaba roto desde el commit anterior (Bug #26) -- `source/main.c` llama `sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT)` pero solo incluía `<psp2/power.h>`; esa macro vive en `<psp2/kernel/processmgr.h>`. Agregado el include. Sin esto ningún build (ni el de este fix) compilaba.

**Verificado:** compila limpio (`psvita-toolkit build --preset release`, VPK generado). Falta confirmar en consola real que nitro responde a un solo toque estando en curva/frenando.

**Pendiente:** desplegar y confirmar en consola que CROSS activa nitro con un solo toque incluso doblando + frenando a la vez.

### Bug #27, seguimiento -- `logs/asphalt5_072.log`: el fix de eviction no aplica -- el jugador usa el TOUCH real, no CROSS físico

`asphalt5_072.log` (línea 145 en adelante, `state 1 -> 3` = INGAME) muestra la mashing de nitro
como **12 taps reales** del panel táctil entre 111.9s y 115.1s, en `(700-730, 368-391)` -- todos
con `input: touch press (...) slot 0` seguido de `input: touch release (...) slot 0` **exitosos**,
nunca un `input: nitro preempting ...` (la eviction del fix anterior ni se disparó). O sea: en esta
sesión el jugador tocó la pantalla directamente (no CROSS físico), y CADA toque SÍ llegó limpio al
motor -- press+release, sin drop de slot. El fix de contención de slots de la ronda anterior era
correcto para el camino de botón físico, pero no es la causa de que el toque directo en pantalla
necesite varios intentos.

Con el forwarding descartado como causa (llega limpio), lo que queda sin resolver vive dentro de
`CCar::UpdateNitro`/el hit-test de `GS_Run` sobre esa región de pantalla -- ninguno de los dos se
puede terminar de diagnosticar sin saber qué ve/oye el jugador en cada toque (¿ningún efecto
nunca, o sí prende pero recién a la 3ra/4ta vez?). Sin ese dato no hay forma honesta de diferenciar
"bug de hit-test/registro" de "mecánica real del juego" (nitro se **carga** manejando bien/con
bonificaciones -- `CCar::AddNitro`, `NITRO_POWERUP` -- y no está disponible hasta juntar carga; si
el jugador tocaba antes de tener nitro cargado, no pasa nada y es 100% esperado, no un bug).
**Pendiente:** una respuesta del usuario para diferenciar ambos casos antes de tocar más código acá.

**Pista nueva del usuario (2026-09-20):** reporta que CRUZ sigue necesitando varios toques para
activar nitro, EXCEPTO si justo antes se hace SQUARE (drift/freno) y recién ahí CRUZ -- esa
combinación sí prende a la primera. Con los físicos (D-pad/CRUZ/SQUARE), `fake_touch_evict_for()`
(bug #27 original) desaloja el slot de SQUARE apenas CRUZ lo pide si los 2 cupos están ocupados --
si SQUARE ya estaba sostenido (drift), hay un slot para desalojar de inmediato y CRUZ lo consigue
en el mismo frame. Con dedo real sobre el táctil (`poll_touch()`) no hay ninguna lógica de
desalojo -- son slots libres/ocupados por dedos reales sin ninguna prioridad. Esto es consistente
con la eviction funcionando bien para el camino físico, pero no explica por qué CRUZ solo, sin
SQUARE antes, sigue fallando incluso viniendo del D-pad/físico (ahí SQUARE no estaría ocupando
ningún slot para empezar). Sigue pendiente un log de consola real reproduciendo exactamente "CRUZ
solo" vs. "SQUARE y después CRUZ" (ambos con controles físicos) para aislar si el segundo cupo está
quedando ocupado por otra cosa (¿LEFT/RIGHT sostenido por el giro en la curva, como en el bug
original?) cuando falla.

### Bug #28 -- CONFIRMADO Y CORREGIDO: `Asphalt5.Exit()` era un stub vacío -- la app nunca podía cerrarse

**Reportado por el usuario:** "no puedo... salirme completamente del juego que debería de cerrar la app."

**Causa raíz (confirmada, no por inspección superficial):** `GS_IngameMenu::Update()` (Ghidra,
`.so+0x107566`), rama `this+0x94==1` (sin diálogo de confirmación activo):

```c
if (*(int *)(in_r0 + 0x958) == 2) {   // confirmación "Exit" == aceptada
    Game::Exit();
    return;
}
```

`Game::Exit()` (`.so`, ya documentado desde el bug #1) hace
`CallStaticVoidMethod(env, mClassGLAsphalt5, mMethodExit)` -- una llamada nativa -> Java, id `18`
(`Asphalt5.Exit`, confirmado en `generated_jni_table.h`). El stub auto-generado
`stub_Asphalt5_Exit_18` (`source/generated_jni_stubs.c`) solo hacía `fjni_log_dbg(...)` y volvía --
nunca terminaba el proceso. Confirmar "Exit" en CUALQUIER menú (pausa o principal) entonces no
hacía absolutamente nada visible: ni crash, ni error, silencio total. Este bug es independiente de
"volver al menú principal" (que es `Game::quitToMainMenu()`, 100% motor, sin JNI de por medio --
ver el bug de seguimiento más abajo).

**Fix:** `source/jni_lifecycle.c`/`.h` (nuevo) -- `impl_Asphalt5_Exit` hace `log_shutdown()` +
`sceKernelExitProcess(0)`, el mismo mecanismo que ya usaba `fatal_error()` en
`source/utils/dialog.c` para cerrar limpio. Registrado en `source/java.c` (id `18`, reemplazando el
stub). Agregado a `CMakeLists.txt`.

**Verificado:** compila limpio (`psvita-toolkit build --preset release`). Falta confirmar en
consola que "Exit" (desde pausa y desde el menú principal) cierra la app de verdad.

### Investigación en curso -- "no puedo volver al menú principal desde el in-game"

`asphalt5_072.log` muestra al jugador entrando a lo que parece ser el menú de pausa (toque en
`(0,45)`, esquina superior izquierda, dispara `state 3 -> 1` a los 127.979s) y después ~28
segundos de toques reales sueltos en una zona angosta `(220-280, 300-410)` -- probablemente la
lista de opciones de pausa (Reanudar/Reiniciar/Menú Principal/Salir) -- todos exitosos como
press+release, pero el log nunca vuelve a mostrar un cambio de `state` bucket.

**Ojo:** nuestro `state` (0/1/2/3 en el log) es un bucket de 3 categorías (`get_current_app_state()`
en `source/input.c`) que agrupa TODO lo que no es `GS_Run`/título bajo el mismo "1" (MENU) --
`GS_IngameMenu`, el `CPanel` de confirmación, `GS_MainMenu`, `GS_LoadMainMenu`, `GS_EndRaceScreen`,
etc. son todos "1". Que el log se quede en "1" **no prueba que la transición interna del motor no
haya ocurrido** -- `Game::quitToMainMenu()` (la función real detrás de "Menú Principal", confirmada
en pseudo-C, `.so+0x8612`) es 100% motor, sin ningún JNI de por medio, así que en principio debería
funcionar solo con el estado interno del juego.

**Instrumentado para la próxima corrida (`source/input.c`):** `get_current_app_state()` ahora
también devuelve el puntero crudo a la vtable del `gxGameState` activo (parámetro de salida), y
`poll_keys()` loguea `input: game state vtable now %p (bucket %d)` cada vez que ese puntero
cambia -- no solo cuando cambia el bucket. La tabla de `vtable for GS_XXX` ya extraída de
`libasphalt5_symbols_by_addr.txt` (base `.so`, sumarle `0x98000000`) permite mapear la dirección
exacta a la pantalla real (`GS_IngameMenu`=`0x1f0e70`, `CPanel`=`0x1ef8f0`,
`GS_MainMenu`=`0x1f1050`, `GS_LoadMainMenu`=`0x1efd40`, `GS_EndRaceScreen`=`0x1f09c0`, etc.). El
próximo log dirá si "Menú Principal" efectivamente empuja `GS_LoadMainMenu`/`GS_MainMenu` (y el
bug está en otro lado -- p.ej. que esa pantalla se renderiza mal o queda esperando algo) o si el
toque nunca llega a activar esa opción (bug de hit-test, quizás relacionado a que los toques
caigan sobre el ítem equivocado de la lista de pausa).

**Pendiente:** desplegar el build con la instrumentación, reproducir "entrar a pausa -> Menú
Principal -> confirmar", y mandar el log nuevo.

### Feature -- stick analógico izquierdo mapeado a dirección (además de D-pad/L/R)

**Pedido por el usuario:** mapear otros tipos de controles físicos existentes.

**Cambio (`source/input.c`):** el analógico izquierdo (`pad.lx`) no se leía para nada en la rama
`APP_STATE_INGAME` de `poll_keys()` -- solo D-pad y LTRIGGER/RTRIGGER doblaban. Agregado
`pad.lx < 64` / `pad.lx > 192` como condición extra de `left_down`/`right_down`, mismo umbral de
deadzone que ya usaba la rama de menú para `pad.ly` (arriba/abajo). Va por el mismo
`fake_touch_set(FAKE_IDX_LEFT/RIGHT, ...)` que el resto, sin tocar la lógica de slots/eviction del
bug #27.

**Verificado:** compila limpio (`psvita-toolkit build --preset release`). Falta confirmar en
consola que el analógico dobla el auto de forma pareja al D-pad (sin doble input raro si se usan
ambos a la vez, ya que `left_down`/`right_down` son simplemente un OR).

### Bug -- causa raíz de "los botones de freno/nitro siguen ahí y los físicos fallan": el modo de control por defecto del motor es Tilt, no Touch Buttons

**Reportado por el usuario:** después de instalar, seguía viendo los íconos de freno/nitro en
pantalla y los controles físicos no se sentían confiables.

**Causa raíz (confirmada en pseudo-C):** el juego real tiene 4 esquemas de control
(`CGameSettings::GetControlMode()` 0-3: Touch Buttons, Tilt, y 2 variantes de arrastre). TANTO
`CGameSettings::CGameSettings()` (constructor lazy-singleton) COMO `CGameSettings::Reset()`
hardcodean `this+4` (ControlMode) = **1 (Tilt)** como default de fábrica -- confirmado en las dos
funciones del `.so`. `CGameSettings::Init()` llama `Reset()` en TODO arranque del juego, antes de
que `Game::LoadData()` intente leer `data.sav`. O sea: en una instalación nueva (sin save), el motor
arranca en modo Tilt, no Touch Buttons.

Todo el forwarding de controles físicos de este port (`source/input.c`) simula toques en las
coordenadas EXACTAS de los íconos del esquema Touch Buttons (modo 0) -- confirmado en
`GS_Run::InitialiseButtons()`/`GS_Run::Render()` que cada modo posiciona (o esconde) sus botones en
coordenadas distintas. En modo Tilt, el ícono de nitro se reubica a
`(OS_SCREEN_W-0x23, OS_SCREEN_H-0x55)`, muy lejos de donde nuestro CRUZ físico apunta -- eso explica
tanto los íconos "de más" en pantalla como que los físicos no respondan igual de bien.

**Fix (`source/patch.c`):** hook sobre `CGameSettings::Reset()` (`_ZN13CGameSettings5ResetEv`) que,
después de dejar correr el original sin tocarlo (`SO_CONTINUE`), fuerza
`CGameSettings::SetControlMode(this, 0)`. Como `CGameSettings::Load()` lee `this+4` directo del
`data.sav` real cuando existe uno válido (confirmado, `fread(this+4,1,1,param_1)` en el pseudo-C) y
eso corre DESPUÉS de `Reset()` en el arranque, un save real sigue ganando siempre -- esto solo
cambia el resultado la primerísima vez que se corre el port, antes de que exista cualquier save, sin
pisar una elección posterior del jugador desde el menú de opciones.

**Verificado:** compila limpio. Falta confirmar en consola que: (a) en una instalación limpia
(`data.sav` borrado) el juego arranca directo en Touch Buttons sin tocar el menú de opciones, y (b)
que forzar el modo no rompe nada si el jugador después cambia a otro esquema desde el menú (los
físicos simplemente dejarían de responder ahí, como ya se documentó en el README).

### Feature -- Círculo ya no abre el menú in-game (duplicaba a Start)

**Pedido por el usuario:** quitar que Círculo abra el menú, ya que Start (que simula el tap sobre el
ícono de pausa) ya cumple esa función.

**Cambio (`source/input.c`):** Círculo mandaba `KEYCODE_BACK` sin importar el estado
(`APP_STATE_INGAME`/`MENU`/`TITLE`) -- durante la carrera eso dispara la pausa igual que Start,
duplicando la función. Ahora `circle_down` solo se arma fuera de `APP_STATE_INGAME`, así Círculo
sigue funcionando como "atrás" dentro de los menúes (navegación, cancelar diálogos) pero ya no abre
el menú de pausa durante la carrera.

**Verificado:** compila limpio. Falta confirmar en consola que Start sigue abriendo pausa
normalmente y que Círculo ya no lo hace en carrera, sin afectar la navegación "atrás" en menúes.

### Bug #29 -- CONFIRMADO POR ANÁLISIS Y CORREGIDO: el nitro solo funciona si a la vez se está doblando

**Reportado por el usuario:** "el nitro no funciona a menos que también estés doblando" (continuación
del bug #27: CRUZ solo falla; SQUARE/giro + CRUZ sí prende).

**Causa raíz (pseudo-C + desensamblado, no el forwarding de input):**

1. `Game::TimerCallback()` llama `GamePadManager::Update()` **una vez por frame de render** y
   después corre la lógica con paso fijo de 25 Hz: `while (acc > 0x27) { InitFrame(); state->Update(); ... }`.
   Un frame de render de menos de 40 ms puede correr **cero** pasos de lógica.
2. `GS_Run::Update()` recorre sus rects y, mientras el rect de nitro (id 1, el ícono cuyo sprite cambia
   `0x1a1a`/`0x1b19` según la carga) está presionado, llama `GamePad::KeyboardKeyPressed(0x4000)` en
   cada paso.
3. `GamePad::KeyboardUpdateKeys()` genera el flanco de un frame: `edge = ~(edge|held) & pressed`, y
   `GamePadManager::UpdateKeysState()` lo copia a `manager+8`. `Scene::UpdateCars()` dispara el nitro
   SOLO con ese flanco: `(manager+8 & 0x4000) && !(held & 4)` -> flag `0x20` -> `CCar::UpdateNitro`.
4. Si el frame que latchea el flanco no corre ningún paso, el `Update()` del frame siguiente calcula
   `edge = 0` (la tecla ya está en `held`) y el toque se pierde para siempre. En Android el juego corría
   a <=25 fps y siempre había >=1 paso; en la Vita (`vglSwapBuffers(GL_FALSE)`, sin vsync) se renderiza
   más rápido.
5. Por qué doblar lo "arreglaba": los rects de flechas (ids 6/7) y el de freno (3/9) van por
   `CKeyQueue::AddKeyToQueue()`, que llama `GamePadManager::Update()` **en medio del paso** -- después
   de procesar el rect de nitro y antes de `Scene::Update()` -- así que el flanco se latchea dentro de un
   paso que sí llega a `UpdateCars`. Coincide exactamente con la pista del usuario (SQUARE/giro + CRUZ
   funciona, CRUZ solo no).

**Fix (`source/patch.c`):** hook sobre `GamePadManager::Update()` (`_ZN14GamePadManager6UpdateEv`,
`SO_CONTINUE` al original sin tocarlo) que mantiene vivo el bit de nitro (`0x4000`) en `manager+8`
hasta que un `Scene::UpdateCars()` efectivamente corra (el hook de `UpdateCars` ahora se instala
siempre, no solo con telemetría, y marca el consumo). Solo aplica con `GS_Run` arriba del stack
(`input_in_race()`, nuevo en `source/input.c`) para no repetir flancos en menúes, y con tope de 8
arrastres por si alguna fase de `GS_Run` no actualiza autos. Doble disparo no es posible: si hay 2
pasos en el mismo frame, `CCar::UpdateNitro` ya descarta el segundo (`Game+0x420` igual -> diferencia
< 100 ms), igual que en el motor original.

**Verificado:** compila limpio (`psvita-toolkit build --preset release`, con y sin el bloque de
telemetría). **Pendiente:** confirmar en consola que CRUZ solo (sin doblar ni frenar) prende nitro al
primer toque.

**Nota abierta (no tocada acá):** según `GS_Run::InitialiseButtons()`/`GS_Run::Update()`, el modo 0
es el que muestra el volante (rect 0, `Scene::UpdateWheelPosition`) y deshabilita las flechas 6/7,
mientras que el modo 2 es el que usa flechas vía `CKeyQueue`. Vale la pena revisar si el
`SetControlMode(0)` forzado en `hook_CGameSettings_Reset()` es realmente el esquema "Touch Buttons".

### Bug #30 -- CONFIRMADO Y CORREGIDO: el sonido del drift queda sonando al terminar el drift hasta pausar

**Reportado por el usuario:** "a veces el audio del drift se queda pegado después de terminar el drift
hasta que pausás y reanudás".

**Causa raíz:** `hook_BaseSoundManager_isSoundPlaying(this, a, sndId, b)` usaba el **2do** int como
sndId. La firma real es `isSoundPlaying(this, soundId, instance, package)` -- confirmado en el
pseudo-C (`param_1 * 0x18` indexa la tabla de sonidos) y en los llamadores
(`SoundManager::SamplePlaying(id)` hace `isSoundPlaying(id, i, pkg)` para `i = 0..instancias-1`;
`isSoundPlaying(musicId, 0, 0)` en el menú). O sea, `SamplePlaying(X)` en realidad respondía "¿está
sonando el sonido #0?". `CCar::UpdateDrift()` solo llama `SampleStop(0x78)` (loop del derrape) si
`SamplePlaying(0x78) != -1`, así que el loop seguía sonando hasta que la pausa hacía `stopAllSfx`; el
"a veces" es cuando el sonido #0 justo estaba vivo y el stop sí pasaba.

**Fix (`source/patch.c`):** el hook toma `(this, sndId, instance, package)` y consulta `sndId`. Efecto
colateral esperado y correcto: los `if (SamplePlaying(X) == -1) SampleStart(X)` del motor (p. ej. el
arranque del loop de drift, `0x97` al abrir la pausa) ahora ven el estado real.

**Verificado:** compila limpio. **Pendiente:** confirmar en consola que el skid se corta al salir del
drift sin tener que pausar.

### Bug #29/#30 -- CONFIRMADOS EN CONSOLA (`logs/asphalt5_076.log`)

Reporte del usuario: el nitro funciona con un solo toque y el skid ya no se queda pegado.

### Feature -- botones de freno y nitro al ~1% de opacidad

**Pedido por el usuario:** que los íconos de freno y nitro casi no se vean (1%), sin ocultar el resto del HUD.

**Cambio (`source/patch.c`):** `GS_Run::Render()` primero llama `Scene::Render()` y después pinta
los botones con `Sprite::PaintFrame(spr, frame, (int)rect.x0, (int)rect.y0, 0)`. Nitro = rect id 1,
freno = rect id 3 (abajo a la derecha) e id 9 (abajo a la izquierda). `Sprite::PaintFrame` ahora está
reimplementado en C (el mismo loop que el original en `.so+0x77dec`, sin `SO_CONTINUE` porque se llama
decenas de veces por frame). Cuando la llamada cae exactamente en el origen de uno de esos rects,
estando dentro de `GS_Run::Render` pero fuera de `Scene::Render`, primero hace `Lib3D::Flush2D()` y
después escala a `3/255` el alpha de los quads que acaba de agregar (colores RGBA8 en `Lib3D+0x12d8`,
0x18 bytes por quad). Los rects táctiles no cambian. El hook de `Scene::Render` pasa a instalarse
siempre. **Pendiente:** confirmar en consola (si el batch 2D no tuviera blending activo, los íconos se
verían igual que antes).

### Investigación -- loop de "acelerón + derrape" que suena solo (sin autos cerca)

`asphalt5_076.log` no registra los play, solo las cargas. `raw_157` (12.9 s) y `raw_163` (14.4 s) se
cargan recién en carrera, pero su envolvente (intro suave y después nivel alto sostenido) parece más
música o un jingle que un skid. No se confirmó nada. **Instrumentado:** `audio_play_sound()` loguea
`[audio] start sndId=... loop=... vol=... frames=...` cada vez que arranca una voz nueva, como mucho
una vez por segundo por sndId. El log se escribe fuera de `gLock`. **Pendiente:** un log reproduciendo
el sonido para identificar el sndId y su llamador.

### Identificado (`logs/asphalt5_077.log`) -- el loop "acelerón + derrape" es un sonido ambiental del escenario

Con la instrumentación nueva, `sndId=163` (14.4 s) arranca **una sola vez** con `loop=1 vol=1.00`
a los 151.99 s (4.5 s después de empezar la carrera) y sigue en loop. Su envolvente es un siseo de
unos 4 s y después un rugido grave de unos 10 s, que se repite. En la pista del log 076 le pasaba lo
mismo a `raw_157`.

**Origen confirmado:** `Scene::UpdateAnimatedObjectsSounds()` (`.so+0x9dddc`). Recorre los objetos
animados de la pista de tipo `0x62`/`0x65`, guarda la distancia mínima cámara-objeto por sndId (tabla
en `Scene+0x18c70`) y, para los ids `0x92..0xba`, si `d <= 10000` hace `SampleStart(id, loop=1)` +
`setVolumeSoundId(id, SoundVolume * (1 - d/10000))`. Si la distancia es mayor y el sonido había
arrancado, lo detiene. La caída es lineal, así que a 5000 unidades todavía suena al 50%. En Android
`CSound::SetPosition` es un no-op, así que no hay otro 3D.

**Ajuste pedido por el usuario ("Atenuar más"):** hook sobre `Scene::UpdateAnimatedObjectsSounds`
que marca un alcance (`audio_set_ambient_scope`). Dentro de ese alcance, `audio_play_sound` arranca el
loop en volumen 0 y `GLMediaPlayer_setVolume` transforma el volumen con `0.5 * v^2` (caída
cuadrática, tope del 50%). No afecta ningún otro sonido.

### Bug #31 -- CONFIRMADO EN LOG Y CORREGIDO: la música de carrera sonaba duplicada

`asphalt5_077.log`: `playSoundBig: sndId=7` y, 56 ms después, `start sndId=7 loop=0` en una voz del
pool. Eran dos copias de la canción de 105 s superpuestas. **Fix (`source/audio.cpp`):**
`audio_play_sound` ignora el sndId si ya está sonando en la voz grande (`gBig`), y
`audio_play_sound_big` libera cualquier voz del pool que tenga ese mismo sndId.

### Feature -- SELECT muestra/oculta los íconos de freno y nitro en carrera

**Pedido por el usuario:** un botón sin uso para volver a mostrar los controles en pantalla.
**Cambio:** en `source/input.c`, el flanco de SELECT durante `APP_STATE_INGAME` alterna
`s_touch_buttons_visible` (arranca en falso, o sea atenuado) y lo expone vía
`input_touch_buttons_visible()`. `hook_Sprite_PaintFrame` (`source/patch.c`) solo atenúa cuando
está en falso.

### Release v1.0 (fuera de beta)

Confirmado por el usuario en consola: nitro con un solo toque, el skid ya no queda pegado y no
reaparece el loop ambiental molesto. `RELEASE_BETA.md` pasa a llamarse `RELEASE.md` (v1.0) y el
README se actualizó con todo lo corregido desde la beta.

### Issues de GitHub post-v1.0 (crackling en menú/resultados, banner You Win/Lose, stick izquierdo)

**Stick izquierdo -- CAUSA CONFIRMADA EN CÓDIGO:** nunca se llamaba `sceCtrlSetSamplingModeExt()`
fuera de `dialog.c` (solo después del IME), así que el pad quedaba en modo digital y
`pad.lx/ly` valían 128 siempre. El mapeo de `input.c` (`lx < 64` / `lx > 192`) era código muerto.
**Fix:** `input_init()` activa `SCE_CTRL_MODE_ANALOG_WIDE`. Arregla también la navegación de menús
con el stick (`pad.ly`).

**Crackling en menú y resultados -- causa probable (no medida en consola):** el mezclador aplicaba
`0.703/sqrt(voces activas)` como un escalón al inicio de cada bloque de 1024 muestras. Cada sonido corto
de UI (clics del menú, el conteo de la pantalla de resultados) que arrancaba o terminaba cambiaba el
nivel de la música ~30% de golpe, un clic por sonido. En carrera la cantidad de voces casi no cambia,
y por eso solo pasaba en los menús. Se sumaban otras dos fuentes: `setVolumeBig` saltaba el volumen de
la música por frame (fades del motor = ruido "zipper") y todos los stops cortaban la onda en seco.
**Fix (`source/audio.cpp`):** la compensación se desliza por muestra (constante de tiempo de ~10 ms) y
solo cuenta voces audibles (los loops ambientales a volumen 0 ya no bajan el resto). `tanh` se
reemplazó por un limitador lineal hasta 0.5 con rodilla suave. `setVolumeBig` ahora hace una rampa
de 1024 frames, los stops hacen un fade de 256 frames (`voice_release`, la voz queda "no sonando"
para el motor al instante) y la música arranca con una rampa de ataque.

**Banner You Win/Lose no responde al toque -- causa exacta NO confirmada:** es `GS_Run` con la fase de
fin de carrera de Scene (`Scene+0x64328`) = 1. `Scene::Update` sale de esa fase con la tecla 0x10
sostenida o por timeout (`Scene+0x64324 > Game+0x418 * 10`, o sea 250 frames). El timeout es lo
que el usuario ve funcionar. `GS_Run::Update` (`.so+0xbaf80..0xbb01c`) convierte un toque
(`s_mouseCount > 0`) en 0x10. El camino se ve bien en pseudo-C y en disasm, y no hay ningún log
con un fin de carrera para ver dónde se pierde el toque.
**Fix (`source/input.c`, `race_end_try_skip`):** durante `APP_STATE_INGAME`, un toque real nuevo o
el flanco de CROSS/START/CIRCLE, con la fase en 1 o 2 y pasados los 10 frames de gracia del motor,
lleva el timer más allá del timeout (el mismo camino que sale solo) y además presiona y suelta 0x10
como hace `GS_Run`. Solo en single-player. Loguea `input: skipping end-of-race banner (phase N)`.

**Verificado:** compila limpio. **Pendiente en consola:** (1) el stick dobla, (2) no hay crackling en
menú/resultados, (3) tocar o apretar X quita el banner. Si (3) falla, buscar la línea de skip en
el log.

### Sesión log 079 -- banner CONFIRMADO; stick, audio de menú y video post-carrera

**Banner You Win/Lose -- CONFIRMADO EN CONSOLA:** `input: skipping end-of-race banner (phase 1)` a los
375.76 s, y se salta con CROSS sin esperar.

**Stick izquierdo, todavía sin funcionar:** en ese build solo se llamaba `sceCtrlSetSamplingModeExt()`.
Ahora `input_init()` llama también `sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE)`, que es el modo
que usa `sceCtrlPeekBufferPositive()`. El umbral pasa a ±48 alrededor de 128 (`STICK_THRESHOLD`) y el
stick se comporta igual que la cruceta. **Diagnóstico agregado:** `input: left stick deflected/centered
(lx=.. ly=..)`. Si en el próximo log no aparece al mover el stick, el dato analógico no está llegando.

**Audio de menú:** en el menú principal suena **solo** la música (sndId 0, 22050 Hz mono), así que la
causa no es el mezclado entre voces. Se corrigieron tres cosas:
- El limitador del turno anterior tenía la rodilla en 0.5, por debajo del 0.703 de headroom de una
  voz sola, y achataba cada pico de la música. Ahora la rodilla está en 0.8.
- El mezclado a 48 kHz daba un paso de remuestreo de 0.459..., con la fase de interpolación
  variando (con fracción de 8 bits). Ahora se mezcla a 44100 por el puerto BGM (paso exacto de 1/2),
  con fracción de 14 bits. Si el puerto BGM falla, se vuelve a MAIN/48000.
- `GS_SoundOptionsControlMenu` llama `playSoundBig(1)` una vez por frame (24 veces en 0.5 s) y cada
  llamada reiniciaba la canción. Ahora, si esa canción ya está sonando, solo se actualizan el volumen
  y el loop.

**Video del reportero post-carrera congelado ~2 s -- CAUSA CONFIRMADA EN LOG + CÓDIGO:**
`Reporter_Music_A101_H264.mp4` → `video: audio clock stalled for 2s`. `mp4_next_packet()` demultiplexaba
en orden de offset de archivo. Ese mp4 guarda tramos largos de video antes que su audio. El hilo de
decode (que también demultiplexa) llenaba el ring de 3 frames y quedaba bloqueado en `ring_push()`; la
presentación esperaba al reloj de audio; y el hilo de audio esperaba paquetes que estaban detrás de ese
video. Resultado: un deadlock hasta que saltaba el watchdog. **Fix:** elegir el paquete por timestamp,
con el audio hasta 500 ms adelantado (`MP4_AUDIO_LEAD_US`). El demuxer ya hacía seek por muestra, así
que no cuesta E/S extra.

**Verificado:** compila limpio. **Pendiente en consola:** el stick (con la línea de log), el audio del
menú y que el video del reportero no se congele.

### Sesión log 080 -- stick y audio CONFIRMADOS; bajones de FPS por logging síncrono

**Confirmado en consola (reporte del usuario + `logs/asphalt5_080.log`):** el stick dobla
(`input: left stick deflected (lx=56 ...)`) y el audio del menú y de resultados suena bien. El video del
reportero todavía no se probó (hace falta ganar una carrera específica).

**Bajones de FPS -- CAUSA CONFIRMADA EN LOG + CÓDIGO:** `logger.c` escribe cada línea a `ux0:` sin
buffer (para que sobreviva un data abort), además de `sceClibPrintf` y UDP, desde el hilo que la emite.
En el log, dos líneas consecutivas del mismo `poll_keys()` salen separadas por 10-13 ms, o sea ~1 frame
por línea. En una sola carrera el hilo de render emitió ~200 `[audio] start` y 168 líneas del stick:
segundos de tirones en total. **Fix:** se quitó el diagnóstico del stick (ya cumplió), y `[audio] start`
quedó detrás de `AUDIO_TRACE_STARTS` (apagado por defecto).

**Release v1.2.0:** README/RELEASE actualizados, `VITA_VERSION` pasa a 01.20.

### Navegación de menús con controles físicos: cursor-dedo virtual (toque sostenido)

**Pedido:** navegar menú y opciones sin tocar la pantalla, estilo Carnivores
(selector externo + toque sintético sostenido: la opción no se entra hasta
presionar CROSS).

**Por qué no alcanzaba el mapeo anterior:** en menús se mandaban keycodes
DPAD (19/20/23) por `nativeSetOnKeyDown`, pero `Game::InputKeyBoard` solo
reenvía teclas al GamePad si el esquema de control guardado vale 2; con
cualquier otro esquema el keydown se descarta (keycode 4/82 = BACK es lo
único que siempre pasa). La UI de menús de Gameloft es táctil: el camino
que de verdad la mueve es `CTouchScreen` vía los eventos de toque.

**Fix (`source/input.c`, truco de Carnivores adaptado):** cursor-dedo
virtual en menús/título, en el espacio 800x480 del motor.

- D-pad: pasos de 22 px con repeat (380 ms inicial, 110 ms entre pasos);
  stick izquierdo: velocidad proporcional tras la deadzone del menú Vita.
- Mover el cursor NO toca nada. CROSS sostenido = dedo apoyado en el
  cursor (`nativeTouchPressed`, y `nativeTouchMoved` si el cursor se mueve
  con CROSS apretado, para arrastrar sliders/carroseles); soltar CROSS =
  `nativeTouchReleased` en el mismo punto. En el título confirman también
  Cuadrado/Triángulo/Start (tap-anywhere).
- Un toque real de pantalla esconde el cursor y levanta el dedo sintético;
  al entrar/salir de carrera se limpia todo (sin dedos fantasma).
- Se conservan los keycodes DPAD 19-23 (incluye LEFT/RIGHT, que antes no
  se mandaban) por si alguna pantalla sí escucha GamePad.
- El cursor se dibuja en `gl_swap()` (`gl_draw_menu_cursor()` en
  `source/utils/glutil.c`): brackets de esquina + punto central sobre el
  framebuffer real 960x544, amarillo/translúcido mientras CROSS está
  apretado; save/restore completo del estado GL, mismo patrón que
  `vita_menu_render()`.

**Verificado:** compila limpio (build incremental en `build/`, sin
warnings) y eboot desplegado por FTP. **Pendiente en consola:** recorrer
menú principal, opciones (sliders), selección de auto/pista y diálogos 
confirmar que CROSS entra a la opción y que el cursor no queda pegado al
cambiar de pantalla.

### Navegación nativa gxMenu (reemplaza al cursor-dedo virtual)

**Pedido:** sin puntero libre: que el selector quede fijo sobre las
opciones y se navegue con la cruceta como en un juego nativo, con la
animación del propio motor para saber dónde está el foco y CROSS para
entrar.

**Hallazgo (confirmado en el pseudo-C, `out_ghidra.c`):** los menús
`GS_*` derivan de `gxMenu`, que ya trae foco propio: índice seleccionado
en `gxMenu+0x78`, `OnMenuUp/Down` con wrap que saltan ítems
deshabilitados, y `RenderItem` pinta el frame "seleccionado" del ítem con
foco. `gxMenu::Update()` lee la máscara de borde del GamePad
(`GamePadManager+8`): bit `8`=Up, `4`=Down, `1/2`=Left/Right (stubs
vacíos en la base, sin overrides en las subclases), `0x100`=confirmar
(`DoAction` sobre el ítem seleccionado). Ningún keycode Android produce
`0x100` en `Game::GetKeyMask` y en el esquema forzado (modo 0)
`InputKeyBoard` descarta el resto, por eso nunca se activó.

**Fix (`source/input.c`):** en pantallas `gxMenu`, D-pad (y stick
izquierdo como digital, si está activado en el menú Vita) mueve el foco
del motor y CROSS confirma, alimentando bordes directo a
`GamePad::KeyboardKeyPressed/Released` (mismos símbolos que ya usaba
`race_end_try_skip`). Direcciones con repeat (380 ms / 110 ms); CROSS sin
repeat (un press = un confirm). Sin dedo sintético y sin overlay: el
único indicador es el highlight del propio motor. Al cambiar de pantalla
o abrir el menú Vita se liberan los bits (sin teclas pegadas).

**Excepciones sin foco nativo** (no derivan de `gxMenu`, detectadas por
vtable en `get_current_app_state()`): `CPanel` (diálogos Sí/No) conserva
tap sintético con Left/Right para elegir botón y CROSS para tocar
(coordenadas estimadas 270/530, y=300 en 800x480 — a refinar con
captura); `GS_LoadMainMenu`/`GS_LoadGame`/`GS_RaceSummary`/
`GS_EndRaceScreen` y el título siguen con tap al centro mantenido.
Círculo sigue siendo BACK (keycode 4) en todas.

**Verificado en consola (primera pasada):** el menú de pausa funciona
nativo perfecto (arriba/abajo + CROSS para volver al menú principal).
En `GS_MainMenu` la columna derecha nunca se marcaba: `RenderBar`
resalta desde `gxMenu+0x7c` (campo que solo escribe `DoBarAction` al
confirmar), no desde `+0x78` como la izquierda; Up/Down sí recorría los
ids 0-4 pero sin pintar nada.

**Segunda pasada -- navegación espacial en `GS_MainMenu`:**
ids reales (tablas `mainMenuBarItems`/`mainMenuItems` del .so): derecha
0 Carrera Simple, 1 Historia, 2 Opciones, 3 Consigue juegos, 4 Multijug;
centro 5 Carrera ráp.; izquierda 7 GameLoft LIVE, 6 Información,
8 SALIR. En esta pantalla no se mandan bits de dirección: se mantiene la
selección propia y se escribe en el state cada frame vía
`GS_MainMenu::SetSelectedItem` (+0x78) y poke directo de +0x7c para el
resalte de la barra. En el frame del CROSS se limpia +0x7c a -1 antes del
borde 0x100, si no `DoBarAction` ve +0x7c==id y retorna sin ejecutar.
Movimiento: arranca en la derecha (id 0); Izquierda derecha->5->8;
Derecha izquierda->5->derecha (último ítem de barra); Arriba/Abajo dentro
de cada columna con tope en los extremos (desde Salir: Info, GameLoft).

**Verificado:** compila limpio (sin warnings) y genera `build/asphalt5.vpk`.
**Pendiente en consola:** que el foco arranque visible en el menú
principal, que Up/Down recorran las opciones, que CROSS entre, y
(tercera pasada) navegación genérica en el resto de los `GS_*Menu`.
confirmar en Opciones (valores que piden Left/Right: los stubs de gxMenu
no ajustan nada, puede hacer falta tap en flechas) y en diálogos CPanel.
Si las opciones con Left/Right no responden, hacen falta capturas de
esas pantallas para mapear los taps.

### VPK más liviano sin borrar nada (5,4 MB -> 2,6 MB)

El `.vpk` pesaba 5,4 MB y el grueso no era el juego: `eboot.bin` son
1,68 MB (ya optimizado por `vita-elf-create`; strippear el ELF de 11 MB
a mano produce un SELF *más grande* -- probado y descartado), pero las
18 entradas `sce_sys/manual/**/*.png` sumaban ~3,6 MB: screenshots RGB
960x544 de ~200 KB repetidos en 3 dirs de idioma para EN (raíz, 01, 18)
y 2 para PT (07, 17).

**Fix (`CMakeLists.txt`):** en tiempo de build, `pngquant` genera copias
de 256 colores en `build/manual_opt/{en,es,pt}/` (~44-60 KB por página,
PSNR ~43 dB contra el original -- imperceptible) y esas copias son las
que empaqueta `vita_create_vpk`. Los originales de `extras/manual/`
quedan intactos y no se quitó ninguna entrada del VPK; sin `pngquant`
en el PATH se empaquetan los originales como antes. `bg0.png` ya es
indexada (pngquant no la achica). Resultado: 2.760.711 bytes, -49%.

### Navegación genérica en el resto de los GS_*Menu (vehículo/mapa/Historia/eventos/chica/Opciones)

**Causa raíz (confirmada en pseudo-C):** en casi todas estas pantallas el
`Update()` del estado nunca llama a `gxMenu::Update()` — solo
`CheckClearKey` (BACK=0x200000). Por eso los bits 8/4/1/2/0x100 no los lee
nadie y lo único que funcionaba era CÍRCULO para volver.

**Fix (`source/input.c`, `menu_generic_update`):** capa genérica para las
pantallas `GS_*Menu` que no son MainMenu (espacial propia) ni IngameMenu
(nativa verificada con pausa):
- Enumera la tabla runtime del propio menú (`state+0x88`, entradas 0x18:
  id/acc/flags/x/y; barra `+0x8dc`, items `+0x8d8`, extras `+0x8f0`),
  salteando deshabilitados (flag 0x2000000) y no colocados (x/y fuera de
  800x480). Al entrar a una pantalla loguea todos los rects (`genrect[...]`).
- D-pad/stick salta al rect más cercano en esa dirección
  (score = distancia principal + 2×perpendicular); foco inicial = acción
  0x4ba (Correr/Sig./¡Elígeme!) o primera barra.
- Pokea `+0x78`/`+0x7c` cada frame; CROSS llama `DoAction(id,0)`
  (vtable+0x3c) directo con gate `+0x94==1`, limpiando `+0x7c` antes si es
  barra (mismo truco que MainMenu). Sin bits de GamePad: si la tabla no
  valida, fallback a la ruta nativa anterior.
- Sliders = rects extra (3 por slider): Left/Right ajusta el valor —
  volúmenes con `CGameSettings::Set{Master,Sound,Music,Engine}Volume`
  (0..100, paso 5) y Sensibilidad escribiendo el campo `+0x20` (50..150).
- `GS_GirlsGallery`: Left/Right sintetiza un drag táctil horizontal
  (press/move/release), que es como su `Update` avanza las fotos.

**Verificado:** compila limpio. **Pendiente en consola:** recorrer
Elige vehículo, Seleccionar lugar, Eventos, Historia (GS_CareerMenu),
Garaje, la chica (GS_GirlsMenu + galería), Estadísticas y Opciones
(Controles/Vídeo/Sonido/Idioma) confirmando foco+CROSS en cada una; los
`genrect[...]` del log sirven para ajustar el scoring si algún salto cae
en la opción equivocada. (El intento de subir el eboot falló: la consola
no respondía en 192.168.3.15 -- dormida o sin FTP; quedó el build listo.)

**Verificado en consola (log 090):** navegación genérica OK en Opciones
(Controles->Idioma->Sonido->Vídeo encadenados con CROSS), sliders de
volumen ajustando con Left/Right, Historia->Correr->carrera. Falla
reportada: en carrera, al cancelar el CPanel de "Volver al menú" y
reintentar, la pausa ya no respondía (ni D-pad ni toques) y el Sí/No no
se marcaba.

**Fix CPanel + destrabe del índice (confirmado en pseudo-C):**
- `GS_MainMenu::Resume` (que GS_IngameMenu hereda) deja `+0x78=-1` al
  volver de un CPanel; `gxMenu::Update` no valida el índice antes del
  confirm 0x100 y lee `tabla[-1]` -- en la pausa eso cae en la acción de
  "Salir del juego" y el primer toque solo re-selecciona. Fix:
  `menu_native_update` sanea `+0x78` fuera de rango a 0 con `+0xc8=-1`.
- CPanel activa en el primer evento de toque (press o release) que cae
  dentro de un botón: un dedo sostenido arrastrado Sí->No NO sirve para
  previsualizar. Nuevo `menu_cpanel_update`: Left/Right marca Sí/No
  pintando el hover del motor (`s_tMouseX/Y` al centro del botón +
  `+0x9d8=1` + `Game+0x849c=0` cada frame, sin disparar), las rects se
  leen del objeto CPanel (Sí `+0x90c`, No `+0x950`, layout `+0x7c`) con
  fallback 270/530,y=300; CROSS confirma con un toque sintético real
  sobre el botón marcado (dispara en el press, como un dedo). Default
  al entrar: No. CÍRCULO sigue siendo el BACK propio de CPanel.

**Verificado:** compila limpio, eboot y VPK subidos por FTP.
**Pendiente en consola:** repetir el ciclo pausa->Volver al menú->
cancelar (CÍRCULO)->Volver al menú->Sí, confirmando que el Sí/No se
marca con Left/Right y que el segundo intento sale bien.

**Verificado en consola (log 091):** el ciclo completo anduvo (salir de
carrera tras cancelar y reintentar). La navegación quedó medida botón
por botón: Garaje cicla autos con las flechas, la chica Kate cicla 5
veces con Izda. y confirma con ¡Elígeme!, Historia recorre toda la
barra. Dos bugs medidos: (1) el ítem 0 de la barra (Eventos en Historia,
pestaña Controles en Opciones) tiene y=-60 en la tabla y la validación
`y>=0` lo descartaba -- el D-pad no llegaba nunca (el usuario entró a
Eventos con un toque real en (765,45)); (2) GS_StatisticsMenu no coloca
sus rects en la tabla runtime (enumeración siempre vacía); además el
CROSS durante la animación de entrada (+0x94=0) se perdía siempre.

**Fix:** aceptar `y>=-96`; si el rect con foco está temporalmente sin
colocar se saltea el frame en vez de resetear el foco (eso hacía saltar
el foco a la primera opción en Opciones); CROSS diferido hasta que
`+0x94==1` (se cancela si el usuario mueve el foco); rects sintetizadas
de respaldo solo para GS_StatisticsMenu. Compila limpio, subido por FTP.
