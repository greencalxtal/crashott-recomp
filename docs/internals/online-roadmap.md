# Roadmap del online

Objetivo: que jugar en línea sea como jugar en el mismo sofá, cada uno con su cámara y sin retraso en sus mandos.
Cómo se comprueba cada cambio: [online-testing.md](online-testing.md). Cómo funciona por dentro:
[multiplayer.md](multiplayer.md).

| Fase | Qué | Estado |
|---|---|---|
| 0 | Enemigos, titanes y objetos iguales en las dos pantallas; batería de pruebas | Hecha (v1.11.0-online.1), probada en un solo PC |
| 1 | Prueba con dos ordenadores reales | Siguiente |
| 2 | Distancia máxima entre jugadores y cuenta atrás para volver | Pendiente |
| 3 | Cinemáticas: las ven los dos | Inicio de nivel hecho; las de mitad de nivel, sin comprobar |

## Fase 1: dos ordenadores reales

Todo lo medido hasta ahora es con los dos juegos en el mismo PC. Instalar **la misma versión** en los dos.

1. Host: MULTIPLAYER > HOST GAME (NEW GAME o LOAD GAME). En el HUB aparecen un código y una dirección.
2. Cliente: MULTIPLAYER > FIND GAME: SERVER LIST en la misma red local, ENTER CODE si no. Puerto UDP 47810 del
   host (cortafuegos; por internet el juego intenta abrirlo solo con UPnP).
3. Host: CONTINUE STORY.

Qué mirar: que aparecéis juntos; enemigos sin atascarse ni dar tirones; montar titanes los dos; recoger objetos;
morir y reaparecer; cambiar de nivel; salir y volver a entrar.

Si algo falla: anotar la hora y qué se veía (mejor un vídeo de cada pantalla) y copiar de **los dos** ordenadores
`userdata/crashrecomp_log.txt` (y `crashrecomp_log_prev.txt` si el juego se cerró).

Trabajo de esta fase: que `tools/mp_state.py` compare registros de dos PC (hoy da por hecho un mismo reloj), para
poder grabar una partida real con `CRASH_MP_WATCH=1` y pasarle los mismos detectores.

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
