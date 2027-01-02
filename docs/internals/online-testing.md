# Pruebas del online

Batería de pruebas dentro del juego: dos ventanas en el mismo PC (host y cliente), un director que ejecuta un
guion en las dos, un registro fotograma a fotograma de lo que muestra cada una y un comparador que dice si se ve
lo mismo. **Cualquier cambio en `runtime/online/` se pasa por aquí antes de darlo por bueno.**

No recorre los niveles: nada más aparecer, el guion crea en L1_E1 lo que hay que comprobar (enemigos con
accesorios, titanes, mojo, rompibles) y hace con los dos jugadores a la vez todo lo que tiene que verse igual.

## Piezas

| Pieza | Qué hace |
|---|---|
| `runtime/online/mp_test.{h,cpp}` | Director dentro del juego. Solo actúa con `CRASH_MP_TEST=<escenario>`. El host lleva el guion y manda al cliente sus acciones. |
| `runtime/online/mp_watch.{h,cpp}` | Escribe `state_host.tsv` y `state_client.tsv`: posición, cuerpo, giro, animación, vida, aturdimiento, visibilidad, objetivo y a qué está enganchado cada actor, más golpes, mojo y marcas del director. |
| `tools/mp_state.py` | Compara los dos ficheros y decide qué se ha visto distinto (los detectores). |
| `tools/mp_test.py` | Lanza host y cliente, recoge logs y estados, aplica `mp_state.py` y la comparación de puntos de control, y escribe el informe. |
| `tests/online/*.mpt` | Escenarios. |
| `tools/objective_compare.py` | Compara los pasos de objetivos de cada máquina. |
| `tools/tests/test_mp_test.py`, `test_mp_state.py`, `mp_events_test.cpp` | Pruebas del comparador, de los detectores y del canal fiable (sin juego). |

## Cómo se ejecuta

Hace falta `build/CrashRecomp` al día y la copia del juego del usuario.

```bash
ninja -C build CrashRecomp -j4
python3 tools/tests/test_mp_state.py
python3 tools/tests/test_mp_test.py
python3 tools/mp_test.py quick
python3 tools/mp_test.py quick --lag 80 --jitter 30 --loss 5
python3 tools/mp_test.py full
python3 tools/mp_test.py controls
python3 tools/mp_test.py quick --fps-host 60 --fps-client 30
python3 tools/mp_test.py quick --env-client CRASH_DEV_ONE_HIT_TITANS=1
python3 tools/mp_test.py play --all-levels
```

Red por defecto: cada pasada corre con `--lag 60 --jitter 20 --loss 1`. Es una estimación para jugar por Tailscale o
VPN, no una medida: unos 50 ms de ida y vuelta en el mismo continente, unos 15 ms de Wi-Fi y, si Tailscale va por un
relé DERP (más lento que la conexión directa), unos 50 ms más; eso da ~115 ms, o sea ~60 ms de ida. Jitter 0-20 ms y
1 % de pérdidas. Caso peor para probar a mano: `--lag 150 --jitter 40 --loss 2` (relé lejano, otro continente).
Fuentes: https://tailscale.com/docs/reference/connection-types; las cifras de ping y Wi-Fi son de guías, no medidas.

Capturas en `build/runs`: si el escenario pasa, se borran sus `screenshot_*.png` (las del informe ya están copiadas en la
carpeta de salida); si no pasa, se conservan las de los 10 fallos más recientes. Los logs y el resto no se borran. Las
pasadas interrumpidas o lanzadas con `run_game.py` a mano no se tocan.

Opciones del lanzador (`tools/mp_test.py`):

| Opción | Efecto |
|---|---|
| `--lag MS` / `--jitter MS` / `--loss PCT` | Red de cada juego (por defecto 60, 20 y 1). Cada una sustituye solo su valor; `--lag 0 --jitter 0 --loss 0` la quita. La `# env:` del escenario o `--env` que fije `CRASH_MP_LAG/JITTER/LOSS` gana a estas opciones. El informe dice con qué valores corrió cada juego. |
| `--all-levels` | Corre el escenario una vez por cada nivel de la historia (carpetas `L<n>_E<n>` de los archivos del juego), cada una en `<fecha>/<nivel>/`. El informe añade la tabla «Levels»: terminado (los dos pasaron al siguiente nivel), atascado (se quedó en un objetivo) o cerrado (un fallo fatal o falta un log). No se combina con `--level` ni `--compare`. Tarda el escenario por nivel: con `play`, hasta unos 9 min cada uno. |
| `--fps-host N` / `--fps-client N` | Límite de imágenes por segundo de la ventana del host o del cliente (`fps_limit` de `run_game.py`). Sin ella, el que fija su perfil en `config/run.toml` (`mp_test_host` y `mp_test_client`, 60). El informe dice a cuántos fps corrió cada lado, en la columna «fps limit». |
| `--env CLAVE=VALOR` | Variable para los dos juegos (repetible). |
| `--env-host CLAVE=VALOR` / `--env-client CLAVE=VALOR` | Variable solo para el juego del host o solo para el del cliente (repetible). |
| `--level NAME` | Nivel para los dos juegos en lugar de la cabecera `# level:` de cada escenario (p. ej. `L1_E2`). El informe lo marca con «(--level)» en la sección Playthrough. |

Un valor sin `=` o un fps que no sea un entero positivo se rechaza antes de lanzar nada. La cabecera `# env:` del
escenario pone variables en los dos juegos, igual que `--env`.

Cada pasada deja `build/mp_tests/<fecha>/` (o `--out DIR`): `report.md`, `report.json` y, por escenario, `host.log`,
`client.log`, `state_*.tsv.gz` y capturas lado a lado. Para volver a analizar sin lanzar el juego:

```bash
python3 tools/mp_test.py --compare DIR/host.log DIR/client.log --state DIR/state_host.tsv.gz DIR/state_client.tsv.gz
```

Reglas:

- **Una pareja de juegos a la vez** (el lanzador tiene un candado). Antes, `pgrep -x CrashRecomp`: si hay un juego
  abierto que no es de la prueba, esperar. No cerrar el de otra persona.
- **PC sin otras cargas pesadas.** Con el equipo ahogado el resultado sale `UNRELIABLE` y no vale.
- Con un monitor vertical, el lanzador apila las ventanas en él: host arriba, cliente abajo.
- Las pruebas llevan al jugador invencible. Las `CRASH_*` del shell **no** llegan al juego: usar `--env CLAVE=VALOR`,
  `--env-host` / `--env-client`, o la cabecera `# env:` del escenario.
- Un PC distinto del de desarrollo va a otro ritmo: si el cliente de prueba va más lento, fijar los dos lados con
  `--fps-host` y `--fps-client` (p. ej. 60 y 60) antes de comparar pausas o movimientos, y anotar el dato en el
  informe.
- Para recompilar mientras corre una batería, copiar antes el ejecutable y pasar `--exe build/<copia>`.

### Windows desde Linux (Proton, solo para pruebas)

Hace falta llvm-mingw (la versión de `tools/toolchain.py`) y compilar en `build/win` con CMake
(`CMAKE_SYSTEM_NAME=Windows`), con `dxcompiler.dll` y las DLL de FFmpeg de `tools/setup.py` junto al exe. El código
incluye cabeceras con mayúsculas (`Windows.h`): en Linux se resuelven con cabeceras puente en `build/win/shim`.

```bash
python3 tools/mp_test.py quick --exe tools/proton_game.py          # Windows contra Windows
python3 tools/mp_test.py full --exe-host tools/proton_game.py      # anfitrión Windows, cliente Linux
```

El reloj monotónico de Wine no coincide con el de Linux. Por eso cada `state_*.tsv` anota en su cabecera el reloj
del proceso (`clock=`) y la hora del sistema (`unix=`), y `tools/mp_state.py` compara por la hora del sistema. En una
mezcla, los dos ejecutables tienen que estar recompilados con esa cabecera.

## Escenarios

| Escenario | Dura | Cubre |
|---|---|---|
| `quick` | ~2 min 15 s | Aparecer junto al host; moverse y usar los botones a la vez; enemigos con accesorios; separarse y volver; pelea; mojo; rompibles y recogida; puerta; dos titanes, uno por jugador: montar, andar, atacar y bajarse; cambio de nivel. Con `CRASH_DEV_ONE_HIT_TITANS=1`. |
| `full` | ~4 min | Lo que `quick` no: el cliente entra con la pelea empezada, se va lejos, un titán con el otro a pie, titán muerto con el jugador encima, dos cambios de nivel (uno solo pedido al cliente). |
| `controls` | ~2 min | Prueba de los detectores: el cliente enseña a propósito cada fallo (congelar, elevar, temblar, girar, accesorios sueltos, retrasar, mal asiento, mala animación, hacer desaparecer, aparecer lejos) y todos tienen que saltar. |
| `fall` | sin medir | Un jugador del host muere una vez: exactamente un KO en cada lado y todos vuelven a jugar. Sin invencibilidad (`# invincible: no`). |
| `fall_twice` | sin medir | Como `fall`, con dos muertes seguidas: las rondas repetidas de KO del anfitrión no cuentan como objetivos distintos. |
| `shared_fight` | sin medir | Los dos golpean los mismos enemigos a la vez: misma vida, muertes, objetos y mojo en los dos. |
| `distance` | ~30 s de juego (calculado, sin medir) | Distancia máxima (`# env: CRASH_MP_MAX_DISTANCE=30`): una vuelta rápida cancela la cuenta atrás; una ausencia de 14 s devuelve al cliente junto al host. |
| `powerup` | sin medir | Cada jugador coge una máscara dorada; las fotos `pair_*.png` enseñan si la otra pantalla muestra su poder (el detector no lo mira). |
| `levels_chain` | ~6 min | El anfitrión carga los 20 niveles uno tras otro; en cada uno el cliente tiene que entrar y aparecer junto a él. No juega los niveles. |
| `friendly_fire` | sin medir | Con `CRASH_FRIENDLY_FIRE=0` (fuego amigo desactivado): los dos se golpean a pie y montados (`duel`). `hpmark all` antes de cada grupo y `unhurt all` después: falla si la vida del propio jugador o de su titán baja. |
| `probe` | ~1 min | El banco está puesto: uno de cada cosa en las dos máquinas. |
| `baseline` | ~1 min | El juego solo, sin online, en la misma pelea: de ahí salen los límites. |
| `drops_shared` | sin medir | Objetos de nivel (mojo, máscara dorada) recogidos solo por el host y solo por el cliente; luego los objetos que sueltan los enemigos muertos, recogidos por los dos. Termina con punto de control. |
| `mojo_room` | sin medir | Objetos de la sala de mojo (puntuación, estadística 24) recogidos solo por el host y solo por el cliente. El total de los dos debe coincidir. Termina con punto de control. |
| `drops_race` | sin medir | Los dos teletransportados sobre el mismo objeto a la vez (`both`), tres objetos uno tras otro. Solo uno lo recibe. Luego tres enemigos sueltan objetos y los dos van a por cada uno a la vez (`both collect`). |
| `drops_restart` | sin medir | Los enemigos sueltan objetos que se quedan en el suelo; el host vuelve a cargar L1_E1 (`level host`). Lo del cliente tras la recarga debe coincidir. |
| `drops_rest` | sin medir | Los objetos se quedan en el suelo sin que nadie los recoja hasta desaparecer. Sitio, parpadeo y borrado deben coincidir (`drop_path`). |
| `drops_ko` | sin medir | Como `drops_rest`, pero el jugador del cliente está KO mientras los objetos parpadean. Su máquina sigue en el nivel y debe recibir el parpadeo (`drop_path`). |
| `spike_volume` | sin medir | L1_E1 con el nivel entero cargado: andar hasta `PlaySpike` lanza la escena del Spike y el Spike que crea se monta (`wait objective`). Falla si el registro de volúmenes sigue teniendo 75 entradas. |
| `jack_lunge` | sin medir | L1_E1: el jugador del cliente embiste a un titán para montarlo. Lo que decide es que no se cierre; a veces marca además `twitch` por un vaivén de menos de 1 s del jugador del cliente en el anfitrión durante la embestida. |
| `drops_return` | sin medir | Los enemigos sueltan objetos; el cliente va a L2_E1 y vuelve a L1_E1 (`level client`). Debe ver lo mismo que el host. Requiere `levels=2`. |
| `level_end` | ~2 min | L1_E1: salta al último activador y pasa las pantallas de fin. El cliente pulsa A, Y y B antes que el anfitrión y no debe moverse de la suya; después el anfitrión las pasa (`continue`) y las dos acaban en el juego del nivel siguiente (`screen ... 638`). Espera antes a que el cliente haya entrado. Las pantallas de fin y el cambio de nivel no se comparan: cada máquina carga a su ritmo. |
| `level_end_lobby` | ~3 min | Como `level_end`, entrando por el menú principal y el lobby (`# lobby: yes`): el anfitrión pasa las pantallas y elige CONTINUE STORY en su lobby. |
| `play` | ~25 min | Un nivel de principio a fin con `autoplay 1400 8 20 0` en los dos juegos (sin observar, punto de control cada 20 s, y uno final); `autoplay` termina al salir la pantalla de fin y `continue` la pasa. Compara los puntos de control como cualquier escenario; además la sección Playthrough dice los niveles que cargó cada lado, los fallos fatales y la espera donde se quedó el objetivo. Los titanes se aturden con un golpe (`CRASH_DEV_ONE_HIT_TITANS`). Con `--all-levels` lo corre en todos los niveles y da la tabla «Levels». Un PASS solo dice que no hubo diferencias: mira en Playthrough si se llegó al nivel siguiente. |
| `play_solo` | ~20 min | `play` con el host solo. Sirve para saber si un atasco es del online o del autoplay. |

Para jugar otro nivel sin editar el escenario: `python3 tools/mp_test.py play --level L1_E2`. Cada nivel es una pasada.

`autoplay` solo pelea, recoge, espera a los pasos de objetivo (`Unblock`) y pone puntos de control. Ante una espera de
interacción va junto al objeto, pulsa B (`use`) y después A en los dos jugadores, que cierra el cuadro de tutorial. Si el mismo paso
de un objetivo sale tres veces sin avanzar, lo da por hecho y lo apunta en el registro
(`[mp][test] forced objective=…`): un nivel con muchos forzados no demuestra que una persona pueda pasarlo. A los titanes no los golpea, solo los monta: a uno que se queda con 0 de vida por un golpe de prueba no se le puede montar
ni cuenta como derrotado. Montado y con una espera a menos de 45 m, el jugador del anfitrión anda hasta allí atacando
(`walk`); más lejos pide un teletransporte que no lo mueve mientras siga montado. `autoplay` no pulsa botones de menú: termina al salir la pantalla
de fin y `continue` la pasa. Tampoco envía ninguna orden para saltar cinemáticas. No llega siempre al final: hay combates que solo se ganan
montado y el tiempo que tarda cambia mucho de una pasada a otra (L1_E1: de 11 a más de 18 minutos).

Los escenarios de objetos (`drops_*`) usan `Collectables:c_mojoL` y `Collectables:c_freeJack` (máscara dorada). No hay
plantilla confirmada de vida extra en el repositorio: no se prueba.

Los `.mpt` se generan con un script (`build/test_plan/gen.py`, fuera del repositorio); se pueden editar a mano.

## Todas las entidades

```bash
python3 tools/mp_test.py tests/online/entities_*.mpt
```

Ocho partidas cortas, una por nivel, que entre todas generan los 23 tipos de enemigo, titán y jefe junto a los dos
jugadores. Van en niveles distintos porque un personaje solo tiene sus animaciones en un nivel que lo use (generarlo en
otro cierra el juego), y en partidas separadas porque generar después de `level all` también lo cierra (cambiar de
nivel sin generar funciona). No cubre objetos, plataformas ni montar los titanes.

Un titán llega a 0 de vida con un golpe fuerte y sigue vivo: solo en los enemigos pequeños (`Fodder`) 0 es muerte.
El juego (`DiesAtZero`) y el analizador (`alive`) lo tienen en cuenta.

## Cuándo pasar qué

| Cambio | Mínimo |
|---|---|
| Cualquiera del online | las dos pruebas de Python y `quick` |
| Actores, golpes, muertes, titanes, niveles | + `full` |
| Enemigos o titanes (seguimiento, vida, animaciones) | + `tests/online/entities_*.mpt` |
| Red (paquetes, canal, interpolación) | + `quick --lag 80 --jitter 30 --loss 5` |
| `mp_state.py` o `mp_watch.cpp` | + `controls` |

## Qué suspende

Cada fallo sale en `report.md` con el detector, el instante y el actor. Los límites están en el diccionario `L` de
`tools/mp_state.py`; la referencia es el host para todo menos para un jugador y lo que monta, que manda su máquina.

| Detector | Salta cuando |
|---|---|
| `zone` | Los jugadores no están juntos al entrar el cliente. |
| `apart`, `height`, `yaw` | Algo está en otro sitio, a otra altura o mirando a otro lado durante más de 1 s. Se muestrea por tiempo: lo que está parado escribe pocas líneas y cuenta igual. |
| `jump` | Se mueve a saltos bastante más que en su propia máquina. |
| `twitch` | Vibra adelante y atrás (microcorrecciones). |
| `stuck`, `frozen`, `treadmill` | Allí anda y aquí no; se queda clavado; anda sin avanzar. |
| `body` | El cuerpo físico y el dibujo tiran en direcciones distintas. |
| `accessory` | Gafas o casco fuera de su sitio en quien los lleva (vale cualquier sitio que tengan en el host en ±1,5 s: la cabeza se mueve con la animación). En una oleada cada máquina reparte las gafas a su manera: si en el cliente las lleva otro enemigo de la misma clase, se juzgan sobre ese y solo avisa. |
| `ride`, `seat` | Montado en una máquina y no en la otra, o mal sentado (vale cualquier postura que tenga en su máquina en ±1,5 s: la animación va a otro compás). Con el mundo parado en las dos (la animación de ese Crash no avanza: tutorial, fin de nivel) ni `seat` ni `height` juzgan a ese jugador. |
| `anim` | Hace movimientos que su máquina no está haciendo. |
| `missing`, `late` | Está en un lado y no en el otro; muere a destiempo. Un objeto recogible (orbe, pickup) que solo está en un lado más de 1 s también salta: en vuelo llega en menos de 1 s y no cuenta. |
| `hp`, `stun`, `visible`, `state`, `prop` | Vida, aturdimiento, visibilidad, estado u objetos del escenario distintos. |
| `mojo` | El mojo total no coincide entre las dos máquinas durante más de 3 s. |
| doble premio | En todo escenario con los dos registros: un objeto soltado que el host dice que ganó otro jugador (`[mp][drop] NOMBRE won by player n`, n ≠ 2) y que el cliente registró como recogido (`[mp][pickup] took NOMBRE`). Falla con `double reward: item NOMBRE won by player n and also taken by the client`. Los objetos de nivel no cuentan: no tienen línea `won by`. Un `took` repetido cuenta una vez. |

Además: puntos de control (`checkpoint`), pasos de objetivos, un paso del guion fallido, `[crash]`, y los
requisitos `# require:` (suspende si no llegó a pasar lo que la prueba dice probar, p. ej. segundos montado o
enemigos en movimiento).

En los puntos de control (`cp NOMBRE ...` del registro del director): el mojo total (`stat mojo=`, y el 21 de la
línea `stats`) distinto en las dos máquinas falla; un objeto en una sola máquina falla si sigue ahí en dos puntos
de control seguidos (un punto suelto puede ser un objeto en vuelo y solo avisa); los demás contadores solo avisan. La vida de un enemigo distinta en un solo punto suelto también avisa (uno puede
morir justo entre las dos fotos); falla si dura dos seguidos o está en el último.

Lo que no cuenta, a propósito: las piezas del escenario (`prop`) mientras algún jugador está a más de 60 unidades
(el juego no las mueve y cada máquina las deja donde pararon), los 3 primeros segundos del cliente (el juego lo
lleva junto al host), lo que está a más de 60 unidades de los jugadores (la reserva de enemigos y objetos fuera del
mapa) y, en los escenarios que recargan el nivel solo en el cliente, los pasos de objetivos que repite.

## Escribir un escenario

Fichero de texto en `tests/online/`. Cabecera: `# level:`, `# timeout:` (segundos del host), `# client_delay:`,
`# description:`, y opcionales `# require:`, `# env: CLAVE=VALOR ...` (en los dos juegos), `# solo: yes`,
`# controls: yes`, `# invincible: no` (los jugadores pueden morir; por defecto son invencibles). Después, un comando por
línea. `<quién>` es `host`, `client` o `all`; `<tipo>` es `enemy`, `titan`, `ridden`, `fodder`, `boss`, `pickup`,
`breakable` o `interactable`.
`# lobby: yes` arranca por los perfiles `mp_lobby_host` y `mp_lobby_c1` (menú principal, sala y huecos de guardado) en
vez de cargar el nivel directamente. Las pulsaciones del escenario llegan también a los menús propios (lobby), y
mientras uno está abierto el juego no las recibe.

| Comando | Efecto |
|---|---|
| `wait client timeout S` | Hasta que el cliente está jugando. Primera línea siempre. |
| `wait <tipo> <op> N [timeout S]` | Condición (`>=`, `<=`, `==`). |
| `wait objective <hash> <op> N [timeout S]` | Pasos que lleva ejecutados ese objetivo del anfitrión (el `id` de los puntos de control). |
| `sleep S` / `observe S etiqueta` | Espera; `observe` deja además una marca en los registros. |
| `both A \|\| B` | A en el host y B en el cliente a la vez. |
| `together` | En este instante los jugadores tienen que estar juntos. |
| `checkpoint NOMBRE` | Las dos máquinas vuelcan actores, jugadores, estadísticas y objetivos. |
| `teleport <quién> x y z` | Mueve a ese jugador. |
| `goto` / `hit <quién> <tipo> [daño]` / `killall` | Ir junto a uno, golpearlo, golpear a todos. |
| `approach` / `engage <quién> S` | Acercarse a los enemigos; además pegarles durante S segundos. |
| `stun <quién>` / `jack <quién>` | Aturde el titán libre más cercano / lo aturde y lo monta. |
| `collect <quién>` | Recoge el objeto más cercano. |
| `press <quién> BOTÓN [S]` / `stick <quién> x y [S]` | Mando. |
| `continue [S]` | Pasar las pantallas de fin de nivel en el anfitrión: A en la cuenta y en las de guardado, Y en el HUB (A si hay lobby), hasta volver al juego. |
| `screen <quién> <nodo> [S]` | Esperar a que el menú de ese juego esté en el nodo (638: jugando; 1175: fin de nivel). |
| `duel <quién> S [botón]` | Andar hasta el otro jugador (o el titán que monta) y golpearlo durante S segundos (fuego amigo). |
| `hpmark <quién>` | Anota la vida de su propio jugador y la del titán que monta (si monta). Sin vida conocida falla con `hp unknown`. |
| `unhurt <quién>` | Falla si esa vida ha bajado (tolerancia 0,01) o el titán anotado ya no existe o nadie lo monta. Detalle: `player 30 -> 21, titan 30 -> 14`. |
| `walk <quién> x z [S]` | Andar con la palanca hasta el punto, pulsando Y y X por turnos (`S` segundos como mucho). Sirve montado: así se rompe la puerta del Spike. |
| `use <quién> x y z` | Ir junto a algo que se usa (un portal, una piedra) y pulsar círculo/B cada 0,5 s, 6 s como mucho. El autoplay lo hace en el primer intento de una espera de interacción. |
| `photo etiqueta` / `shot <quién> [N] [FOTOGRAMAS]` | Capturas de las dos a la vez / de una. |
| `lua <quién> <código>` | Lua del juego (ver `dev-tools.md`). Para crear cosas, mismo nombre en las dos. |
| `level <quién> <nivel>` | Carga otro nivel. Después: `sleep`, `wait client`. |
| `fault client <fallo>` | Solo en `controls`: el cliente enseña mal algo a propósito (`off` lo quita). |
| `stall <host\|client> S` | Congela el hilo de juego de ese lado S segundos (máx. 25; el host espera 30 s la respuesta del cliente). El otro lado sigue. Solo uno de los dos, nunca `all`. |

Solo se pueden crear enemigos cuyas plantillas estén cargadas en el nivel (en L1_E1: Chiratta y Spike); si no, el
juego se cae. Lo creado con `lua` antes de que entre el cliente no se le replica.

## Delegar la ejecución en subagentes

Los juegos no pueden ir en paralelo, así que los subagentes (Haiku basta) se lanzan **uno detrás de otro**. A cada
uno: leer este documento; un escenario por comando (`timeout` de la herramienta: 600000 ms); no editar ni hacer
commit; informar resultado y líneas `FAIL` del `report.md`, y decir `UNRELIABLE` como tal. Quien coordina separa
fallos del guion de fallos del juego y repite lo dudoso.

## Límites conocidos (2026-12-30)

No cubre: las peleas de jefe (los jefes solo se generan sueltos), cinemáticas (los perfiles de prueba las saltan), muerte y reaparición
de un jugador, mandos reales, dos PC por red real, Windows, guardado entre sesiones ni salir y volver a entrar.

Fallos que se han visto y siguen abiertos:

- Si el cliente entra con el host ya muy avanzado en el nivel, una máscara puede quedar en un enemigo del grupo
  distinto del que la lleva en el host, y un enemigo que ya había muerto tarda unos segundos en desaparecer.
- Con 80 ms de latencia, 30 de variación y 5 % de pérdidas, el titán que monta el otro jugador avanza a veces con
  pequeños tirones al embestir.
- Lo que suelta un jugador al quedar KO puede no verse en la otra máquina (observado una vez).
- Un jugador solo y muy lejos del otro puede resbalar fuera de una plataforma; el juego lo da por caído.
