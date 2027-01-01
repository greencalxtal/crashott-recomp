# Conexión online: plan por fases

Estado al 31 de diciembre de 2026, rama `online-conexion` (cambios sin confirmar incluidos), contrastado leyendo
el código. Las pruebas de la ronda 1 son unitarias (`tests/unit/native_tests.cpp`) y `tests/online/security.py`;
no hay prueba de partida desde otra red todavía. Líneas de `runtime/online/`.

## Hoy

- Anfitrión: MULTIPLAYER > HOST GAME; el código se ve por defecto en la pantalla de espera o en el lobby del HUB; SELECT (BACK) lo oculta o lo muestra.
  Invitado: FIND GAME > SERVER LIST (red local) o ENTER CODE (código o `IP[:puerto]`), con 6 s de espera.
- El código lleva todas las direcciones del anfitrión (hasta 6), el puerto y el identificador de la partida,
  con comprobación CRC-32 (`mp_code.cpp`). Detalle en `multiplayer.md`, "Joining".
- UPnP abre el UDP 47810 con una concesión de 2 h y lo borra al cerrar la sesión. STUN de Google/Cloudflare para la IP pública. Discord local;
  GitHub para actualizar. No hay servidor propio ni relay (quitado en esta rama).
- No se ha visto ninguna vía directa de ejecución remota de código en una partida normal.

## Problemas de uso (estado)

1. Mientras comprueba internet, el código da solo las direcciones locales: sin revisar en esta ronda.
2. "Internet: open" solo significa que el router aceptó; nadie prueba la entrada desde fuera. Pendiente.
3. Errores sin salida: hecho en parte; los motivos de rechazo dicen el siguiente paso (VPN, cortafuegos, UDP 47810).
4. Tras fallar, el campo conserva lo escrito: hecho. La contraseña errónea sigue avisándose como WRONG PASSWORD.
5. Copiar y pegar el código: hecho (RB copia el código; Ctrl+V y LB en el campo).
6. Idiomas: hecho para los textos nuevos (los siete de `settings::Tr`); el resto, sin revisar.
7. Versiones distintas: hecho. Un código de otra versión con CRC bueno dice "update the game"; la lobby dice
   DIFFERENT VERSION. Códigos de 7 o 10 letras: ya no hay dos formatos, ahora un solo formato.
8. La IP no se enseña en pantalla: hecho (el código se ve por defecto y SELECT lo oculta; los registros y el secreto de
   Discord no lo llevan).

## Seguridad

| Gravedad | Fallo | Estado |
|---|---|---|
| Alta | `HostReceive` acepta mandos por el número de jugador, sin mirar la dirección | hecho (paquetes del canal híbrido, `mp_net.cpp`) |
| Alta | ROSTER envía el `token` de cada jugador a todos | hecho (protocolo 20: cada uno solo el suyo) |
| Media | Contraseña FNV sin sal ni límite de intentos; tráfico sin cifrar ni autenticar | pendiente (fase 3) |
| Media | Discord: códigos e IP en los registros | hecho (el secreto de unirse no se registra) |
| Media | Puertos que pueden quedar abiertos tras un cierre brusco | pendiente (fase 0C) |
| Media | El actualizador comprueba un SHA-256 de la misma publicación | pendiente |
| Baja/media | SSDP acepta cualquier dirección de la red local; nombres sin limpiar; nivel sin comprobar rango | hecho en lo de nombres y nivel; SSDP sin revisar |

Las órdenes de prueba siguen permitiendo al anfitrión ejecutar Lua en un cliente arrancado con `CRASH_MP_TEST`
(`RunLuaCode` en `mp_test.cpp`): pendiente (fase 0D). Sospecha: falta protección SIGPIPE en
`mp_nat.cpp`: pendiente (fase 0C).

## Fase 0: seguridad

- 0A `mp_net.cpp`: hecho. Mandos solo desde la dirección del jugador.
- 0B `mp_lobby.cpp`: hecho en ROSTER (tokens), nombres (`CleanName`), jugador y nivel, tope de 16 en la lista.
  Pendiente: tope de intentos de contraseña.
- 0C `mp_nat.cpp`: pendiente: renovar y cerrar puertos, SIGPIPE, tiempo máximo.
- 0D: pendiente: excluir las órdenes de prueba de las versiones públicas.

## Fase 1: interfaz (idea inicial)

Sustituida por la ronda 1 de abajo.

## Fases siguientes

- 2: NAT-PMP, puerto visto por STUN e IPv6. Sin servidor; no resuelve todas las redes de operador.
- 3: clave secreta en el código y tráfico autenticado y cifrado con una biblioteca conocida.
- 4: servidor propio y autoalojable para abrir paso y de reserva. Salas secretas, límites y reenvío solo al
  destinatario. El relay anterior se quitó; no se porta nada de él.

## Ronda 1 (rama `online-conexion`): unirse por IP

Por qué fallaba Tailscale: el anfitrión solo mostraba la IP local o la pública; el menú no dejaba teclear "." ni ":";
una IP sin puntos se leía como un código; la lista usa difusión, que Tailscale no transporta.

| Pieza | Archivos | Estado |
|---|---|---|
| S1 | `mp_net.cpp`, `mp.h` | hecho: el relay y `SendToDirect` quitados; mandos solo desde la dirección del jugador |
| S2 | `mp_lobby.cpp` | hecho: ROSTER con tokens propios, nombres limpios, nivel y jugadores validados |
| A | `mp_addresses.h`, `_win32.cpp`, `_posix.cpp` | hecho: IPv4 activas, sin loopback, enlace local ni multidifusión; Docker, VM y WSL al final |
| B | `gpu/window*`, `kernel/pc_input.cpp`, `settings/keyboard.*` | hecho: copiar, pegar (Ctrl+V, LB), "." y ":" |
| C | `settings/settings.*` | no hecho: no hay direcciones recientes |
| D | `mp_lobby.*` | en parte: un código con todas las direcciones, consulta a todas a la vez, versión distinta visible. Sin recientes |
| E | `mp_menu.cpp`, `config/run.toml` | en parte: ENTER CODE acepta IP[:puerto]. JOIN no es una sola lista: siguen SERVER LIST y ENTER CODE |
| F | `mp_menu.cpp` | no hecho: HOW TO JOIN |
| G | `multiplayer.md`, este archivo | hecho en esta pasada |

Pendiente para cerrar la ronda: C, F, la lista única (E) y comprobarlo con dos equipos por Tailscale, con
`tests/online/security.py` y los escenarios de `tests/online/` antes de dar la ronda por buena.
