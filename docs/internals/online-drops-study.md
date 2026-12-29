# Estudio: drops y progresión en el online (29-12-2026)

Pregunta: ¿cómo garantizar que los drops, y lo que depende de ellos, coincidan en las dos máquinas?

El lockstep está descartado (dio demasiados problemas) y no es una opción aquí.

## Conclusión

El problema no son solo los drops. El modo híbrido ejecuta los objetivos del juego en las dos máquinas, cada una
por su cuenta. La propuesta es que **el host decida cuándo avanza cada objetivo y el cliente lo siga**. El
juego tiene un único sitio donde hacerlo.

No recomiendo replicar la creación de cada drop: arregla lo que se ve y la historia sigue pudiendo divergir.

## Qué depende de los drops en este juego

Sacado de los `objectives.lua` descompilados de los 20 niveles `L*`.

| Qué | Dónde | Depende de |
|---|---|---|
| Combate que espera a que se recoja un `c_freeJack` (y lo repone 12 s después) | `L2_E2Combat5` | `WAIT_NumActorsInGroup` |
| Retos de sala mojo "recoge todo" | `L1_E4`, `L3_E4`, `L5_E1` | `WAIT_NumActorsInGroup` |
| Retos de mojo por cantidad | salas mojo | contador local `FakeMojoCount` |
| Muñecos ocultos | 61 esperas | `WAIT_HiddenIdolCollected` |
| Mejoras de Crash | motor (`CRequirementMojoUpgradeValue`) | mojo acumulado |
| Bajas exigidas | 60 esperas | contador local `FODDERKILLED` |

No encontré en los scripts un objetivo principal que pida recoger una pieza soltada por un enemigo, aparte del
free jack. Puede haberlo en código nativo, que no revisé a fondo. Los muñecos ocultos son opcionales
([crashmania](https://www.crashmania.net/en/encyclopedia/voodoo-dolls/)).

## Por qué divergen hoy

1. Cada máquina decide cuándo avanza un objetivo. Los disparadores usan la posición de los jugadores
   (`MID_POINT_OF_ALL_ACTIVE_PLAYERS`), y el jugador remoto va interpolado, con retraso.
2. Si el cliente recoge algo, el host no se entera: no existe ningún mensaje de recogida.
3. `ApplyRemovals` (añadido en esta rama) borra en el cliente los enemigos que el host ya no tiene. Borrar no es
   matar: según el código, no hay drop ni suma de bajas. Deducción, no medido.
4. Los 7 collectables que solo tenía el host encajan con lo anterior. También es deducción.

## Cómo lo resuelven otros

Lo que dicen las páginas leídas. Ninguna explica con detalle cómo se resuelve una recogida.

| Proyecto | Modelo | Idea útil |
|---|---|---|
| [sm64coopdx](https://github.com/coop-deluxe/sm64coopdx) | cada objeto tiene dueño (el jugador más cercano) | ids y semilla iguales en todas las máquinas ([sync_object.c](https://raw.githubusercontent.com/coop-deluxe/sm64coopdx/main/src/pc/network/sync_object.c)) |
| [Anchor](https://github.com/garrettjoecox/anchor) (Zelda OoT) | cada cliente lleva su juego; el servidor reenvía | se comparten objetos obtenidos y flags, no actores; quien entra tarde carga el estado de otro |
| [Skyrim Together](https://wiki.tiltedphoques.com/tilted-online/technical-documentation/overview.md) | servidor con autoridad parcial | el servidor numera las entidades; cada una es local en una máquina y remota en las demás |

La idea de Anchor es la que mejor encaja: compartir el progreso y lo recogido, no cada actor. Aquí cuesta más,
porque esos proyectos parten de código con nombres y nosotros de código recompilado.

## Cómo avanza un objetivo (leído en el ensamblador)

`CObjectiveManager::vf10` (`sub_8220AC38`) actualiza cada objetivo activo con `sub_822009A0`:

- Un objetivo es una lista de pasos (esperas `WAIT_` y acciones `DO_`). `+40` apunta al paso actual y `+28` al
  final.
- Por cada paso llama a `vf01` (¿terminado?). Si devuelve 1, llama a `vf02` (ejecutar) y pasa al siguiente.
- Un reinicio del objetivo apaga un bit en `+44` y corta el bucle.

Sustituyendo esa función en el cliente se controla todo lo que un objetivo decide: bajas, disparadores,
recogidas y contadores. Falta comprobar cómo identificar un objetivo por nombre en las dos máquinas, y que
saltarse la espera de un paso no deje nada a medias.

## Opciones

| | Historia | Drops visibles | Trabajo | Riesgo principal |
|---|---|---|---|---|
| **1. El host dirige los objetivos, más recogidas y bajas reales** | igual en las dos | iguales, salvo un retraso de red | medio-alto | forzar un paso desde fuera puede dejar estado a medias |
| 2. Replicar solo flags y contadores con nombre | igual en lo cubierto | sin cambios | medio | quedan fuera disparadores y grupos de actores |
| 3. Replicar la creación de drops | puede divergir | iguales | medio-alto | duplicados; no resuelve el problema de fondo |

Recomiendo la 1. La 2 es la reserva si la 1 falla en el paso 2.

## Plan

| Paso | Qué se hace | Se da por bueno si |
|---|---|---|
| 1. Observar | registrar en las dos máquinas cada cambio de paso (objetivo, índice), sin cambiar el juego | cada objetivo se identifica igual en ambas y se ve dónde divergen |
| 2. Seguir al host | el host envía los cambios de paso por el canal fiable; el cliente no avanza por su cuenta | `L1_E1` (primer combate) y `L2_E2Combat5` con el mismo estado en 5 pasadas con retardo y pérdida |
| 3. Recogidas | quien recoge avisa al host, el host confirma y los dos quitan el objeto | recoger con el cliente hace avanzar el objetivo en ambas |
| 4. Bajas | sustituir el borrado por la muerte del juego (`LandHit`) | el cliente suelta los drops y suma la baja |
| 5. Recuperación | volver a alinear tras una desconexión o una entrada tardía (mirar `CObjectiveManager::CSaveGameHandler`) | el cliente que entra a mitad de nivel queda en el mismo paso |

El paso 3 es obligatorio si se hace el 2: sin él, si el cliente recoge el free jack, el host sigue esperando y la
partida se atasca.

## Paso 1: hecho (29-12-2026)

Herramientas: `CRASH_MP_OBJECTIVE_PROBE=1` (registra cada cambio de paso), `tools/objective_compare.py HOST CLIENTE`
y `tools/dev_lua/mp_objective_clear.lua`. Perfiles `mp_m3_host` + `mp_m3_client`, modo híbrido, un PC.

- Identidad: el número de 64 bits en `objetivo+8` es el resumen del nombre (`h = h*65599 ^ c`). Los 136
  objetivos coinciden en host y cliente, y 135 se traducen a su nombre. `+16` es solo un contador.
- Pasada normal: los 136 con la misma secuencia de pasos, pero la historia casi no avanza (nadie mata a los
  enemigos), así que no demuestra que sigan iguales.
- Grupo del primer combate vaciado solo en el cliente, o solo en el host: en los dos casos `L1_E1_Combat1`
  termina en el cliente (6/6) y sigue esperando en el host (5/6).
- La causa es `ApplyRemovals`: el cliente borra enemigos que el host no tiene, su grupo queda a cero y su
  objetivo avanza. Hay que quitarlo o limitarlo en el paso 2.
- En el lado que vacía el grupo, `L1_E1_Combat1` vuelve del paso 5 al 3 y repone enemigos. El paso 2 tiene que
  aceptar que un objetivo retroceda.

No se ha medido el desfase de tiempo entre las dos: la sonda cuenta desde la primera línea de cada proceso.

## Pasos 2 a 5: implementados (29-12-2026)

| Qué | Cómo | Dónde |
|---|---|---|
| Objetivos | el host ejecuta y envía cada paso; el cliente ejecuta solo esos, también si el objetivo retrocede | `mp_objectives.cpp` |
| Transporte | flujo fiable y ordenado propio, con prueba aparte (`tools/tests/mp_events_test.cpp`) | `mp_events.cpp` |
| Entrada tardía | el host guarda el registro del nivel y lo manda entero al cliente que avisa | `mp_objectives.cpp` |
| Enemigos renumerados | el cliente empareja su copia con la del host (misma clase, la más cercana) | `PairCharacters` |
| Muertes y rompibles | lo que el host ya no tiene muere con la muerte del juego; solo se borra si no se puede | `ApplyRemovals` |
| Recogidas del cliente | avisa al host; si la copia del host no lo coge, se le acerca el objeto | `ApplyPickups` |
| Orbes propios del cliente | los que el host nunca tuvo ya no se borran | `CompareDigest` |
| Menú MULTIPLAYER | el modo híbrido es el normal (`CRASH_MP_MODEL=mirror` vuelve al anterior) | `mp_hybrid.cpp` |

Probado con dos ventanas en un PC: `mp_m3_*` (L1_E1, y el mismo arranque en L2_E2, L3_E4 y L5_E1) y
`mp_lobby_host` + `mp_lobby_c1` (con un cliente), con y sin 80 ms de retardo y 5 % de pérdida, y un cliente que
entra 45 s tarde. En todas las pasadas de la versión final de los objetivos, el cliente ejecutó los mismos pasos
que el host (salvo los últimos, aún en camino al cortar).

## Qué no está probado

- Jugar de verdad, con mandos: las pruebas empujan el nivel con guiones y con un golpe automático.
- Un nivel entero hasta el final, y el paso de un nivel al siguiente en la misma sesión.
- Dos PCs por una red real, y la compilación de Windows.
- Si una recogida necesaria para la historia (el free jack de `L2_E2Combat5`) funciona cuando la coge el cliente.
- Morir y reiniciar desde un punto de control; salir y volver a entrar en la partida.

## Lo que sigue distinto

- Los orbes que sueltan los enemigos son de cada máquina: cada jugador recoge los suyos y las cuentas de mojo
  pueden no coincidir.
- Quedan diferencias sueltas de actores menores (proyectiles, accesorios).
