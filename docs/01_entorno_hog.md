# 1. Entorno y flujo de trabajo con Hog

## 1.1 Board files de la PYNQ-Z2 (recomendado)

Tu Vivado 2022.2 trae los board files de la PYNQ-Z1 pero **no** los de la PYNQ-Z2. Con ellos el
bloque ZYNQ7 PS se configura (DDR, MIO, relojes) con *Run Block Automation → Apply Board Preset*.
Si no, tendrías que configurar a mano la DDR3 (MT41K256M16 RE-125) y los MIO.

Los board files de la PYNQ-Z2 están **versionados en el repo**, en [boards/](../boards)
(copiados del Vivado Store). No hay que instalar nada en Vivado:

- [tcl/vivado_init.tcl](../tcl/vivado_init.tcl) registra `boards/` con `set_param board.repoPaths`
  solo para el proceso de Vivado que lanza [hog.sh](../hog.sh).
- `hog.conf` tiene `BOARD_PART_REPO_PATHS=boards`. Hog compara las rutas dentro del repo como
  relativas, así que coincide en cualquier máquina (sin CRITICAL WARNING ni versión 0).

> ¿Por qué no usar los boards del Store? Vivado en modo batch no los ve
> (`Board 49-71 ... board_part definition was not found`), y su ruta es del perfil del usuario.

Verifica en la consola Tcl de Vivado:

```tcl
get_board_parts *pynq-z2*
```

Debe devolver `tul.com.tw:pynq-z2:part0:1.0`, que es el `BOARD_PART` que ya está en
[Top/mcdma/hog.conf](../Top/mcdma/hog.conf).

## 1.2 Cómo piensa Hog

- El proyecto `.xpr` **no se versiona**. Lo que se versiona es la *receta*:
  - `Top/<proyecto>/hog.conf` → part, board, propiedades de runs.
  - `Top/<proyecto>/list/*.src` → qué archivos entran al proyecto.
  - Los propios fuentes: `BD/…/*.bd`, `src/*.vhd`, `.xci`, `.xdc`…
- `CREATE` regenera el proyecto desde cero en `Projects/<proyecto>/`.
- Hog embebe en el bitstream la versión (tag `vX.Y.Z`) y el hash de git: así cualquier
  bitstream es trazable al commit exacto que lo generó. Por eso Hog exige que exista al menos un
  tag `v0.0.0` y prefiere que el repo esté limpio (sin cambios sin commit) al sintetizar.
- El top por defecto se llama **`top_<proyecto>`** (`top_mcdma`). Se puede cambiar en la lista
  con la propiedad `top=`; aquí usamos el wrapper VHDL del BD: `BD/mcdma_bd/hdl/mcdma_bd_wrapper.vhd top=mcdma_bd_wrapper`.
- El lenguaje del proyecto es **VHDL** (`TARGET_LANGUAGE = VHDL` en `hog.conf`).

## 1.3 Comandos (Git Bash, desde la raíz del repo)

| Acción | Comando |
|---|---|
| Crear / recrear el proyecto | `./hog.sh CREATE mcdma` |
| Recrear + síntesis + implementación + bitstream + XSA | `./hog.sh WORKFLOW -recreate mcdma` |
| Ver todas las opciones | `./hog.sh HELP` |

[hog.sh](../hog.sh) no toca nada fuera del repo: pone Vivado 2022.2 primero en el `PATH` **solo
para su propio proceso** (Hog lanza otro `vivado` para exportar el XSA y debe ser 2022.2) y carga
`tcl/vivado_init.tcl`.

Resultados (carpetas ignoradas por git):

- `bin/mcdma-<versión>/`: `.bit`, `.xsa`, reportes de timing y utilización (nombre trazable a git).
- `Products/mcdma_bd_wrapper.xsa`: copia con nombre fijo para Vitis
  (la hace [Top/mcdma/post-bitstream.tcl](../Top/mcdma/post-bitstream.tcl)).

Reglas:

- **Haz commit antes del WORKFLOW**: si el repo no está limpio, Hog pone la versión en 0.
- **Cierra cualquier Vivado** que tenga abierto `Projects/mcdma` antes de `-recreate`
  (si no, falla con `Failed to remove the directory ... mcdma.runs`).
- Para editar el BD, abre `Projects/mcdma/mcdma.xpr` en la GUI. Después usa los **botones
  de Hog** para regenerar listas y `hog.conf`, revisa con `git diff` y haz commit.
- No ejecutes `source Hog/Tcl/launch.tcl` desde la consola de la GUI: termina con `exit` y
  cierra Vivado.

## 1.4 Regla de oro

> Todo archivo nuevo que añadas al proyecto debe **vivir fuera de `Projects/`** y estar
> **listado en un `.src`**. Si no, la próxima vez que hagas `CREATE` desaparece.
