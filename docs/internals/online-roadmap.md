# Roadmap del online

Objetivo: que jugar en línea sea como jugar en el mismo sofá, cada uno con su cámara y sin retraso en sus mandos.
Cómo se comprueba cada cambio: [online-testing.md](online-testing.md). Cómo funciona por dentro:
[multiplayer.md](multiplayer.md).

| Fase | Qué | Estado |
|---|---|---|
| 0 | Enemigos, titanes y objetos iguales en las dos pantallas; batería de pruebas | Hecha (v1.11.0-online.1), probada en un solo PC |
| 1 | Prueba con dos ordenadores reales | Primera ronda hecha el 30 de diciembre; fallos abajo |
| 1.0 | Pruebas que reproduzcan los fallos de la prueba real | Implementada, probada en un PC |
| 1.1 | Arreglos pequeños: mensajes, reinicio al morir, pausa; 60 FPS por defecto | Implementada, probada en un PC |
| 1.2 | Enemigos, objetos soltados y mojo | Implementada, probada en un PC; a veces un objeto suelto queda distinto |
| 1.3 | Power-up visible y movimiento del otro jugador | Implementada, probada en un PC |
| 1b | El jugador 2 no aparece hasta que ha cargado de verdad | Implementada, probada en un PC (volver a entrar, sin probar) |
| 2 | Distancia máxima entre jugadores y cuenta atrás para volver | Implementada, probada en un PC |
| 3 | Cinemáticas: las ven los dos | Inicio de nivel probado; mitad de nivel solo leído en el código |

## Estado: conexión (31 de diciembre de 2026, rama `online-conexion`)

Un solo código con todas las direcciones del anfitrión, o `IP[:puerto]` a mano; el juego no muestra IPs.
Protocolo 20 (los dos con la misma versión). Diseño: [online-connection-plan.md](online-connection-plan.md).

**Funciona, en un solo PC:** unirse pegando el código copiado y por IP, con contraseña; `security.py` (mando desde
otro puerto descartado, cada uno solo ve su token); unitarias; `full`; compila en Linux.

**Sin probar:** dos PC reales, Tailscale u otra VPN, enlazado y ejecución en Windows (los archivos cambiados compilan
con zig), mando y ratón reales en los menús nuevos, invitación de Discord.

**Siguiente paso:** unirse desde otro PC por Tailscale.

## Estado actual (2 de enero de 2027, arreglados rompible de L1_E1 y falsos fallos de L1_E3 y L4_E4)

Todo en un solo PC, con 60 ms de ida, 0-20 ms de variación y 1 % de pérdidas. Protocolo 22: los dos ordenadores
necesitan la misma versión. Proton no es Windows real.

**Funciona** (prueba; Linux salvo que se diga):

- `levels_chain`: el anfitrión pasa por los 20 niveles; cargan en las dos máquinas y el cliente entra en todos, sin
  cierres ni cuelgues. El informe sigue en FAIL por accesorios y posiciones (punto 2).
- `play` de L1_E1 y L1_E2 (`--level`): las dos pantallas pasan al nivel siguiente. Con ayuda de pruebas: los titanes
  se aturden de un golpe.
- Sin fuego amigo (`game.friendly_fire = false`, manda el anfitrión): `friendly_fire` falla sin la regla y pasa con
  ella, a pie y titán contra titán. En local no se ha conseguido un golpe entre jugadores en una prueba.
- `quick`, `full`, `level_end` y `level_end_lobby` pasaron el 2 de enero, antes del protocolo 22; no repetidas.
- Rompible cíclico de L1_E1: `cycle_L1_E1` falla sin `mp_props` (26,9 s distinto) y pasa con él.
- Sala de mojo (1182): las dos salen solas.

**Falla o sin confirmar, por prioridad:**

1. L1_E3: dos `play` de 25 min sin cierres, ninguno llega al final. Límite de la prueba: el anfitrión se queda montado
   en un titán y el teletransporte no lo mueve (pulsar Y no lo bajó). El cliente llega a x,z de (-191, 24, 838), pero al
   suelo (y 9,4); no se sabe si ese volumen se puede cumplir así. Los proyectiles (`82018434`) «solo en una pantalla» y
   P0 «quieto» eran del detector: la partida grabada ya no da ningún FAIL (no se ha repetido la partida).
2. `load_L4_E4` (L4_E4 y paso a L5_E1) sigue en FAIL: gafas a 0,5-0,6 en el cliente durante 0,6 s (`F2E8E509F1FB44EA`) y
   la vida de un objeto (`820168AC`) distinta 4 s al entrar.
3. Cinemáticas de mitad de nivel, de final y de jefe: nunca ejecutadas en sesión. Riesgo: las secuencias repetidas de
   L5_E1 podrían retener 10 s cada vez.
4. Piezas móviles con un jugador encima, sin probar (falta `board`). El progreso solo se guarda en el anfitrión.
5. `autoplay` no gana los combates que piden ir montado. Sin lobby el cliente se queda en la pantalla de fin.
6. Sin probar: Windows real, dos PC, sala de mojo desde el HUB, desconexión en la pantalla de fin, `entities_*`.

**Explicado, los detectores ya no lo suspenden** (no volver a investigarlo):

- Gafas a 16-61 m: cada máquina las reparte entre enemigos iguales a su manera. Gafas y asiento a 0,5-1,1 m: la
  animación va a otro compás. Posición «no numérica» al cargar L5_E1 (se atribuía a L4_E4): es la altura del cuerpo físico
  de unos enemigos, sale también con `CRASH_MP_FOLLOW=0` y se dibujan en su sitio. Guiones y plataformas lejos de los jugadores: cada máquina los para donde estaban. Vida
  7/0: la foto cae entre dos muertes.

**Siguiente paso:** encontrar cómo bajar del titán en `autoplay` (comprobarlo con un escenario corto) antes de otro
`play --level L1_E3`; y jugar dos personas L1_E1 y L1_E2 con lobby.

## Fase 1: dos ordenadores reales

Todo lo medido hasta ahora es con los dos juegos en el mismo PC. Instalar **la misma versión** en los dos.

1. Host: MULTIPLAYER > HOST GAME (NEW GAME o LOAD GAME). En el HUB, COPIAR CÓDIGO para pasárselo al otro.
2. Cliente: MULTIPLAYER > FIND GAME: SERVER LIST en la misma red local, ENTER CODE si no. Puerto UDP 47810 del
   host (cortafuegos; por internet el juego intenta abrirlo solo con UPnP).
3. Host: CONTINUE STORY.

Qué mirar: que aparecéis juntos; enemigos sin atascarse ni dar tirones; montar titanes los dos; recoger objetos;
morir y reaparecer; cambiar de nivel; salir y volver a entrar.

Si algo falla: anotar la hora y qué se veía (mejor un vídeo de cada pantalla) y copiar de **los dos** ordenadores
`userdata/crashrecomp_log.txt` (y `crashrecomp_log_prev.txt` si el juego se cerró).

Trabajo de esta fase: que `tools/mp_state.py` compare registros de dos PC (hoy da por hecho un mismo reloj), para
poder grabar una partida real con `CRASH_MP_WATCH=1` y pasarle los mismos detectores.

### Primera ronda (30 de diciembre)

Host a 120 FPS, cliente en un portátil a 30 FPS (el valor por defecto). Registros de los dos en
`build/logs_2pc_20261230/`. Sin trazas, así que parte sale solo de leer el código.

| Fallo | Causa | Visto en |
|---|---|---|
| El cliente ignora al host durante ratos | El host usa dos contadores de secuencia (mandos por `hybrid::State()`, fotos y resúmenes por `Peer(slot)`); el cliente acepta los dos en uno y descarta el que va por detrás | Registros y código |
| Objetos soltados duplicados | Cada PC suelta los suyos; el nombre lleva la posición donde cae su cadáver | Registros |
| Los golpes del host no se ven en el cliente | Tras golpear, el cliente ignora 700 ms la vida y el estado que manda el host | Código |
| Mojo distinto | El cliente solo sube su total; lo duplicado cuenta dos veces | Código |
| Teletransporte en bucle al morir | El host repite el reinicio en cada fotograma y el cliente, más lento, lo ejecuta con retraso | Registros (4 reinicios) y código |
| La pausa no responde en el host | Tras «Reanudar» (salida 1103, pasa por el nodo 630) se espera 45 s al cliente como si cargara un nivel. Antes de la primera espera hay tres pulsaciones sin explicar | Registros y código |
| La pierna azul no se ve en el otro | No se envía. Parece freejack (`sub_821529A0`, 12 s); la máscara es además un objeto de cada PC | Código |

Las pruebas no lo vieron: 60 contra 60 FPS, jugadores invencibles, sin pausa, y los objetos que solo están en una
pantalla solo avisan. Además `tools/mp_test.py` no lee la línea `# env:` de los escenarios.

Regla para todo lo que sigue: nada depende de los FPS de cada PC, los eventos se envían una vez con un número y las
duraciones van en milisegundos. El mojo es uno para los dos: el total del host.

### 1.0 Pruebas

- `mp_test.py`: FPS por lado (`--fps-host`, `--fps-client`) y arreglar `# env:`. Sobre todo 60/60 y 120/60; una sola
  pasada a 30.
- Las esperas del director (`mp_test.cpp`) en milisegundos, no en fotogramas.
- Registro corto siempre activo en los dos: mojo, objetos creados y recogidos, KO, nodo y salida de los menús, Start,
  huecos en los resúmenes.
- Cada prueba nueva tiene que fallar antes de arreglar nada.

### 1.1 Arreglos pequeños

1. Un solo contador de secuencia por enlace; envío de mandos limitado por tiempo. Prueba: sin huecos de más de 5 s en
   los resúmenes con el host moviéndose.
2. Un solo KO por muerte, con número; el cliente ignora los repetidos. Prueba `fall.mpt` sin invencibilidad.
3. En el nodo 630 esperar solo si se viene de cargar un nivel, no de la pausa. Prueba `pause.mpt`: «Reanudar» y
   Start, de vuelta en menos de 1 s y se puede volver a pausar. Apuntar el motivo de las pulsaciones sin efecto.
4. **60 FPS por defecto** (`fpsLimit` en `runtime/settings/settings.h`), también para un solo jugador; actualizar el
   README. Quien ya tenga `fps_limit = 30` guardado en `settings.toml` se queda en 30 hasta que lo cambie en opciones.

### 1.2 Enemigos, objetos y mojo

1. Cada golpe del cliente lleva número; el host devuelve el último aplicado y el cliente mantiene su predicción solo
   hasta entonces. La muerte que diga el host manda.
2. El host es el único que crea objetos soltados; envía identificador, plantilla, sitio y velocidad. Recoger es una
   petición por identificador. No tocar los objetos puestos por el nivel.
3. El total de mojo es el del host, hacia arriba y hacia abajo; lo que recoja el cliente suma ahí. Comprobar las
   mejoras que se desbloquean por mojo.

Prueba `shared_fight.mpt`: los dos pegan a los mismos enemigos, también con retraso y pérdidas. Falla si la vida o el
estado difieren tras 500 ms, un objeto está en un solo lado tras 1 s o el mojo difiere tras 2 s.

Riesgo: en el cliente, un objeto soltado aparece con el retraso de la red.

### 1.3 Power-up y movimiento

- Enviar el power-up activo y el tiempo que le queda; la otra máquina lo aplica a la copia.
- Los jugadores ajenos se mueven con un solo sistema (`mp_follow`); el suavizado usa tiempo real.

Build nueva para probar en dos PC tras 1.1 y otra tras 1.3. En la prueba: primera pelea pegando los dos al mismo
enemigo, máscara dorada en cada lado, caída del jugador 2, pausa cerrada de las dos formas y un titán (sin probar en
dos PC).

## Fase 1b: el jugador 2 aparece solo cuando ha cargado

### Lo que pasa hoy

Cuando el host empieza el nivel, el muñeco del jugador 2 ya está ahí aunque el cliente siga cargando.

### Lo que se quiere

El muñeco **no existe en pantalla** hasta que el cliente está jugando de verdad. Entonces aparece junto al host.

### Cómo

Ya existe la forma de sacar a un jugador del nivel y volver a mostrarlo (`mp::RemovePlayer` / `mp::RestorePlayer`,
hoy solo para quien abandona la sesión):

1. Al empezar un nivel, el host oculta al jugador de cada cliente que aún no está jugando: no se ve, no choca,
   no recibe golpes, los enemigos no le atacan y no cuenta como KO.
2. Con el primer paquete del cliente que dice que está jugando, el host lo muestra junto a su jugador.
3. Lo mismo al volver a entrar y en cada cambio de nivel.

Por comprobar al hacerlo: que la cinemática inicial (que espera a los clientes como mucho 45 s) no dependa del
muñeco, y que los objetivos o teletransportes que esperan a dos jugadores no se queden atascados mientras está
oculto.

Prueba: un escenario en el que el cliente entra tarde; antes de que entre, el host solo tiene un jugador visible;
después, los dos, juntos, en las dos pantallas.

## Fase 2: distancia máxima entre jugadores

### Lo que hay hoy

- En una sesión todas las salas del nivel se quedan cargadas (`CRASH_MP_STREAM=all`) y los enemigos siguen vivos
  cerca de cualquier jugador, así que separarse no rompe la carga.
- Hay una correa antigua (`CRASH_MP_LEASH`), apagada desde el 29 de octubre: quitaba la parte del mando que
  alejaba al jugador, con 15 unidades, y se jugaba mal. No se recupera así.
- Visto en pruebas: un jugador solo y muy lejos (unas 300 unidades) puede resbalar de una plataforma y caer.

### 2a. Calcular la distancia (primero)

No hay un número del que fiarse todavía; se mide. Escenario nuevo `distance.mpt`: el host quieto y el cliente
alejándose a 10, 20, 40, 60, 80, 120, 160 y 300 unidades, con enemigos en los dos sitios. En cada paso, los
detectores dicen qué deja de verse igual (animaciones, choques, estados) y se anota el fotograma medio.

- Límite técnico: la distancia mayor sin ningún fallo.
- Límite de juego: lo que ocupa una zona de combate de cada nivel (se saca de las salas del nivel). La correa no
  puede saltar en mitad de una arena o de un tramo de plataformas normal.
- Distancia de aviso = la menor de las dos, con margen. Si sale distinta por nivel, una tabla por nivel.

### 2b. Aviso y cuenta atrás

Propuesta:

1. Al pasar la distancia de aviso: flecha hacia el compañero y texto "VUELVE" con cuenta atrás de 10 s en la
   pantalla de quien se ha separado; en la del otro, solo el aviso.
2. Si vuelve (con un margen, para que no parpadee), se cancela.
3. Al llegar a cero: aparece junto al compañero (el mismo movimiento que ya se usa al entrar en la partida).
4. No cuenta durante cinemáticas, cargas, KO ni los primeros segundos de un nivel.

Quién tiene que volver: el cliente, porque el host lleva los objetivos. Alternativa: el que esté más lejos del
objetivo actual (más justo, pero hay que saber dónde está el objetivo).

### 2c. Prueba

`distance.mpt` comprueba que el aviso sale a la distancia fijada, que se cancela al volver y que a los 10 s el
jugador está junto al otro en las dos pantallas.

## Fase 3: cinemáticas

### Lo que hay hoy

- Las cinemáticas arrancan a la vez: cada máquina espera a las demás antes de empezarla (como mucho 45 s al inicio
  de un nivel y 10 s en mitad de él).
- Solo el host puede saltarla, y al saltarla la saltan todos.
- Al terminar, todos aparecen junto al host.
- Comprobado el 30 de diciembre con `mp_cine_host` + `mp_cine_c1`: la cinemática inicial de L1_E1.

### Lo que falta

1. Comprobar las de **mitad de nivel**, sobre todo cuando las dispara un jugador y el otro está lejos. Si la
   máquina del otro no llega a empezarla, el host espera 10 s y sigue solo.
2. Comprobar los vídeos y las de final de nivel y de jefe.
3. Arreglar lo que salga: que el host avise de qué cinemática empieza y el cliente la lance aunque no la haya
   disparado.
4. Escenario de prueba sin saltar cinemáticas que falle si una máquina ve una y la otra no.

## Fallos conocidos (sin fase asignada)

Los de [online-testing.md](online-testing.md#límites-conocidos-2026-12-30): máscara en otro enemigo al entrar
tarde, tirones del titán ajeno con mala red, objetos soltados en un KO. Sin probar: jefes, titanes distintos de
Spike y Windows.
