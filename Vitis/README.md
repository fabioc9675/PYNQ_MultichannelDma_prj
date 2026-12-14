# Vitis (bare-metal, PYNQ-Z2)

Workspace de Vitis 2022.2. La **plataforma no se versiona**: se regenera desde el XSA con
`platform.tcl`. La aplicación (`mcdma_app/`) y su *system project* sí se versionan.

Hay dos aplicaciones, una por iteración. Los tres scripts aceptan un argumento:

| | Iteración 1 (loopback) | Iteración 2 (rampas en el PL) |
|---|---|---|
| XSA | `Products/mcdma_bd_wrapper.xsa` | `Products/mcdma_ramp_bd_wrapper.xsa` |
| Plataforma | `./xsct.sh platform.tcl` → `mcdma_platform/` | `./xsct.sh platform.tcl ramp` → `mcdma_ramp_platform/` |
| Aplicación | `./xsct.sh app.tcl` → `mcdma_app/` | `./xsct.sh app.tcl ramp` → `ramp_app/` |
| Compilar | `app build -name mcdma_app` | `app build -name ramp_app` |
| Ejecutar | `./xsct.sh run.tcl` | `./xsct.sh run.tcl ramp` |
| Guía | [docs/03](../docs/03_vitis_baremetal.md) | [docs/06](../docs/06_vitis_rampas.md) |

Lo que sigue explica la iteración 1; para la 2 cambia los nombres según la tabla.

## Requisito

`../Products/mcdma_bd_wrapper.xsa`, generado desde la raíz del repo con:

```bash
./hog.sh WORKFLOW -recreate mcdma
```

## Crear plataforma y aplicación (Git Bash)

```bash
cd /c/GitHub/PYNQ_MultichannelDma_prj/Vitis   # o /d/GitHub/... según el PC
./xsct.sh platform.tcl     # crea mcdma_platform/ (standalone, ps7_cortexa9_0)
./xsct.sh app.tcl          # crea mcdma_app (1a vez) o la importa (clon nuevo)
```

`xsct.sh` no necesita ningún `export PATH`: busca Vitis 2022.2 en `/c/Xilinx` o `/d/Xilinx`
(o en `XILINX_ROOT=/e/Xilinx ./xsct.sh ...`), entra en esta carpeta y lanza `xsct.bat` con un
PATH corto **solo para ese proceso**; tu terminal conserva su PATH.

> Por dentro usa **`xsct.bat`**: `xsct` (sin `.bat`) es el script de Linux y en Git Bash falla
> con `xlsclients is not available`. En Vitis 2022.2 tampoco existe la opción `-nodisp`.

### Por qué `xsct.sh`

`xsct.bat` arranca un servidor Eclipse sin ventana. Antes de compilar, ese servidor ejecuta
`gnuwin\bin\which.exe sdscc` y solo lee su salida estándar. Como `sdscc` no existe, `which`
escribe en stderr `no sdscc in (<PATH entero>)`; si el mensaje no cabe en el buffer del pipe
(~4 KB), `which` se bloquea escribiendo y Eclipse esperando: `app build` no termina nunca y
quedan vivos un `eclipse.exe` y un `which.exe`. Vitis añade ~1,7 KB propios al PATH, así que
basta un PATH de Windows de ~2,3 KB para colgarlo. Síntomas: el `IDE.log` se queda en
"Platform repository initialization has completed" sin llegar a "Checking for BSP changes", y
`export/<plataforma>/hw` solo tiene el `.xsa` (el `.bit` y `ps7_init.tcl` se copian al compilar).
El "Connection reset" del `IDE.log` al terminar es normal: sale cada vez que xsct cierra.

Cada vez que cambie el hardware (nuevo XSA), borra `mcdma_platform/` y vuelve a correr
`./xsct.sh platform.tcl`.

## Compilar

```bash
./xsct.sh -eval "setws .; app build -name mcdma_app"
```

O desde la GUI: *Vitis → File → Open Workspace →* esta carpeta `Vitis/`.

## Ejecutar en la placa (JTAG)

1. PYNQ-Z2 con el jumper de boot en **JTAG**, USB conectado y encendida.
2. Abre un terminal serie en el COM de la placa a **115200 8N1** (PuTTY, por ejemplo).
3. Desde esta carpeta, en Git Bash:

   ```bash
   ./xsct.sh run.tcl
   ```

   `run.tcl` hace lo mismo que *Run As → Launch Hardware* de la GUI: resetea el sistema,
   programa el bitstream, corre `ps7_init` y descarga y ejecuta el `.elf` en el CPU0.

## Estructura

```
xsct.sh              Lanza xsct.bat con PATH corto (úsalo para todo)
platform.tcl         Regenera la plataforma desde el XSA
app.tcl              Crea / importa la aplicación
mcdma_app/src/       Tu código (main.c, ...)
mcdma_app_system/    System project (lo usa la GUI para Run/Debug)
mcdma_platform/      Generado, ignorado por git
```
