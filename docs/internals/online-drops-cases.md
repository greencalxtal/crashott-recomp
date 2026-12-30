# Objetos soltados: casos límite y plan

Análisis del 30 de diciembre sobre `049a3bc` (solo el host crea los objetos soltados; ver
[multiplayer.md](multiplayer.md#dropped-items)), hecho leyendo el código y los registros de las pruebas. La tabla de
estado es posterior, ya con las fases 1 y 2.

En 26 parejas de registros (unos 950 objetos) el cliente creó todos los que dijo el host. Uno desapareció en el
cliente y se rehízo unos 3 s después. No se ha visto ningún cierre ni un bloqueo de la historia.

## Estado tras las fases 1 y 2 (30 de diciembre)

Hechas las dos, probadas en un solo PC. Cómo funciona: [multiplayer.md](multiplayer.md#dropped-items).

| # | Caso | Estado |
|---|---|---|
| 1 | Lo que recogía otro jugador no contaba en el cliente | Arreglado (`drops_shared.mpt`) |
| 2 | Versión anterior, o `CRASH_MP_DROPS=0` solo en el host | Arreglado: versión 16 y anuncio del host |
| 3 | El cliente vuelve de otro nivel | Arreglado en el código; la prueba no comprueba el caso |
| 5, 6 | Fantasmas y borrados atrasados al reiniciar | Arreglado (`drops_restart.mpt`; sin ver que fallara antes) |
| 7 | Otro jugador montado en un titán | Arreglado en el código, sin prueba |
| 8, 10 | El objeto de otro desaparecía sin volar hacia él | Arreglado: se lleva a la copia del ganador |
| 9 | Dos cogían la misma máscara o vida | Arreglado para los **soltados** (`drops_race.mpt`, probado con mojo). Los de nivel los siguen recibiendo los dos |
| 11, 12 | Recogida sin completar o cliente que se va | La reserva caduca a los 6 s; sin prueba |
| 4, 13 | Objeto de nivel que falta; golpe a rompible perdido | Sin hacer (fase 4) |
| 14-18, 25 | Ver «No compensa» | Sin hacer |

Encontrado al probar, anterior a estos cambios: si el cliente va solo a otro nivel y vuelve con la orden de pruebas
(`drops_return.mpt`), su Crash queda invisible en su pantalla y el marcador de mojo no coincide. Sale igual con el
código anterior; no se ha visto si puede pasar jugando.

## Ya resuelto

Entrar tarde o volver con objetos en el suelo; aviso de un nivel que aún se está cargando; pérdida o desorden de los
avisos (van por un canal fiable y ordenado); recoger un objeto en pleno vuelo; más de 4 objetos por fotograma;
reserva de objetos agotada; jugadores ocultos o que se fueron (no chocan); pausa (el juego no se detiene en línea).
El reparto de puestos con 3-8 jugadores es correcto en el código, sin ejecutar.

## Sin saber todavía

| Duda | Cómo se comprueba |
|---|---|
| Muerte de todos y recarga de punto de control con objetos en el suelo | Ampliar `fall.mpt`; registrar cuándo cambia el nivel |
| Parón de 5 s del host o del cliente | Orden nueva del director `stall <quién> <s>` |
| Jugador KO encima de un objeto; cinemática en pleno vuelo | Escenario sin invencibilidad con el objeto debajo |
| Objetos que vuelan directos a un jugador (nunca ha pasado en las pruebas) y la ruta `sub_82136DA0` | Registrar quién la llama y jugar L1-L3 |
| Plantilla sin cargar en el cliente (podría cerrar el juego) | Registrar la carga de cada `Collectables:` en cada nivel |
| Tres jugadores | `mp_test.py` solo compara dos; hace falta un tercer proceso |

## Lo que queda

- **Fase 3:** los experimentos de «Sin saber todavía». Uno ya está respondido: el premio llega al final del vuelo.
  `sub_82136DA0` es un envoltorio de `sub_821363E8` (lo llaman `sub_82107368` y `sub_821DCF90`), y una plantilla sin
  cargar podría cerrar el juego (leído en el código, sin ejecutar).
- **Fase 4:** solo si las pruebas lo piden: volver a crear cualquier objeto que le falte al cliente (4) y enviar los
  golpes a rompibles por el canal fiable (13).

## No compensa

14 y 15 se arreglan solos; 16 y 25 necesitan demasiadas coincidencias; 18 solo es tráfico de más; el sitio exacto donde
queda cada objeto ya se corrige.
