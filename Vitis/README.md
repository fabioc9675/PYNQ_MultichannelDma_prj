# Vitis (bare-metal, PYNQ-Z2)

Workspace de Vitis 2022.2. La **plataforma no se versiona**: se regenera desde el XSA con
`platform.tcl`. La aplicación (`mcdma_app/`) y su *system project* sí se versionan.

Hay dos aplicaciones, una por iteración. Los tres scripts aceptan un argumento:

| | Iteración 1 (loopback) | Iteración 2 (rampas en el PL) |
|---|---|---|
| XSA | `Products/mcdma_bd_wrapper.xsa` | `Products/mcdma_ramp_bd_wrapper.xsa` |
| Plataforma | `xsct.bat platform.tcl` → `mcdma_platform/` | `xsct.bat platform.tcl ramp` → `mcdma_ramp_platform/` |
| Aplicación | `xsct.bat app.tcl` → `mcdma_app/` | `xsct.bat app.tcl ramp` → `ramp_app/` |
| Compilar | `app build -name mcdma_app` | `app build -name ramp_app` |
| Ejecutar | `xsct.bat run.tcl` | `xsct.bat run.tcl ramp` |
| Guía | [docs/03](../docs/03_vitis_baremetal.md) | [docs/06](../docs/06_vitis_rampas.md) |

Lo que sigue explica la iteración 1; para la 2 cambia los nombres según la tabla.

## Requisito

`../Products/mcdma_bd_wrapper.xsa`, generado desde la raíz del repo con:

```bash
./hog.sh WORKFLOW -recreate mcdma
```

## Crear plataforma y aplicación (Git Bash)

```bash
export PATH="/c/Xilinx/Vitis/2022.2/bin:$PATH"   # solo para esta terminal
cd /c/GitHub/PYNQ_MultichannelDma_prj/Vitis
xsct.bat platform.tcl     # crea mcdma_platform/ (standalone, ps7_cortexa9_0)
xsct.bat app.tcl          # crea mcdma_app (1a vez) o la importa (clon nuevo)
```

> En Git Bash usa siempre **`xsct.bat`**: `xsct` (sin `.bat`) es el script de Linux y falla
> con `xlsclients is not available`. En Vitis 2022.2 tampoco existe la opción `-nodisp`.

Cada vez que cambie el hardware (nuevo XSA), borra `mcdma_platform/` y vuelve a correr
`xsct.bat platform.tcl`.

## Compilar

```bash
xsct.bat -eval "setws .; app build -name mcdma_app"
```

O desde la GUI: *Vitis → File → Open Workspace →* esta carpeta `Vitis/`.

### Sin el servidor de Vitis (si `app build` se cuelga o da `Invalid Workspace`)

`app.tcl` y `app build` usan el servidor de Vitis (`eclipse.exe`); en algún PC se queda colgado.
Basta con que `platform.tcl` haya generado el BSP (`libxil.a`): se compila directo con el gcc
de Vitis, en ~1 s (Git Bash, desde esta carpeta; ejemplo para `ramp_app`, cambia `C:` por tu
disco si Xilinx está en otro):

```bash
export PATH="/c/Xilinx/Vitis/2022.2/bin:/c/Xilinx/Vitis/2022.2/gnu/aarch32/nt/gcc-arm-none-eabi/bin:$PATH"
B=mcdma_ramp_platform/export/mcdma_ramp_platform/sw/mcdma_ramp_platform/standalone_domain
mkdir -p ramp_app/Debug
arm-none-eabi-gcc -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard -O0 -g -Wall \
  -specs=ramp_app/src/Xilinx.spec -I$B/bspinclude/include -L$B/bsplib/lib \
  -Wl,-T,ramp_app/src/lscript.ld ramp_app/src/main.c \
  -Wl,--start-group,-lxil,-lgcc,-lc,--end-group -o ramp_app/Debug/ramp_app.elf
```

`run.tcl` no usa ese servidor (solo `hw_server`) y toma bitstream y `ps7_init` de
`<plataforma>/hw/`.

## Ejecutar en la placa (JTAG)

1. PYNQ-Z2 con el jumper de boot en **JTAG**, USB conectado y encendida.
2. Abre un terminal serie en el COM de la placa a **115200 8N1** (PuTTY, por ejemplo).
3. Desde esta carpeta, en Git Bash:

   ```bash
   xsct.bat run.tcl
   ```

   `run.tcl` hace lo mismo que *Run As → Launch Hardware* de la GUI: resetea el sistema,
   programa el bitstream, corre `ps7_init` y descarga y ejecuta el `.elf` en el CPU0.

## Estructura

```
platform.tcl         Regenera la plataforma desde el XSA
app.tcl              Crea / importa la aplicación
mcdma_app/src/       Tu código (main.c, ...)
mcdma_app_system/    System project (lo usa la GUI para Run/Debug)
mcdma_platform/      Generado, ignorado por git
```
