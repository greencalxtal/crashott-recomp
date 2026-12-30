# Roadmap del instalador: elegir dónde se extrae el juego

Para la rama principal. No tiene que ver con el modo online.

## Lo que se quiere

Después de elegir la `.iso`, poder escoger la carpeta donde se van a extraer los archivos del juego.

## Lo que pasa hoy

- El instalador gráfico (`UnpackIso`, `launcher/installer.inc`) extrae en una carpeta nueva junto a la `.iso`,
  `<nombre> (game files)`. Pide confirmación enseñando esa ruta, pero solo se puede aceptar o cancelar.
- Solo deja elegir otra carpeta si la de la `.iso` está protegida o no tiene espacio.
- Por terminal (`setup.py --game juego.iso` y `appimage_install.py`, con `unpack_iso` de `tools/setup.py`) se
  extrae siempre junto a la `.iso`.
- El instalador de un solo archivo copia después el juego a `game\` dentro de la carpeta de instalación, así que
  los archivos quedan dos veces en el disco.

## Fases

| Fase | Qué | Estado |
|---|---|---|
| 1 | Elegir la carpeta en el instalador gráfico | Pendiente |
| 2 | Lo mismo por terminal | Pendiente |
| 3 | No dejar el juego dos veces en el disco | Pendiente |

### Fase 1: instalador gráfico

1. La ventana de confirmación pasa a tener tres opciones: **Extraer aquí**, **Elegir otra carpeta** y
   **Cancelar**, con la ruta y el tamaño a la vista. Por defecto, junto a la `.iso`, como hoy.
2. Al elegir otra carpeta se crea dentro `<nombre> (game files)` y se comprueba que se puede escribir y que hay
   espacio; si no, se vuelve a preguntar (el bucle ya existe).
3. Se vuelve a enseñar la ruta final antes de empezar.
4. `--autostart` sigue sin preguntar nada.

Cuidado: en Windows la confirmación es un `MessageBox`, que no permite botones con texto propio; hará falta
`TaskDialog` o un cuadro propio. En Linux, `AskButtons` ya admite tres botones.

Se da por hecha cuando, en Linux y en Windows: se extrae en la carpeta elegida; cancelar no escribe nada; una
carpeta sin espacio o protegida vuelve a preguntar; y una segunda pasada a la misma carpeta aprovecha los
archivos que ya estaban enteros.

### Fase 2: terminal

- Opción `--extract-to CARPETA` en `tools/setup.py` y `tools/appimage_install.py`, usada por `unpack_iso`.
- Sin ella, todo sigue como hoy. En modo interactivo se pregunta; con `--yes`, no.

### Fase 3: una sola copia

Permitir que la `.iso` se extraiga directamente en `game\` de la carpeta de instalación. Hoy la `.iso` se
extrae al arrancar, antes de elegir dónde instalar, así que habría que dejar la extracción para el paso
INSTALL o mover los archivos en vez de copiarlos.

## Por decidir

- Si se elige una carpeta vacía, ¿extraer directamente en ella en vez de crear `<nombre> (game files)` dentro?
- ¿Recordar la última carpeta elegida para la próxima instalación?
