# Vitis (bare-metal, PYNQ-Z2)

Workspace de Vitis 2022.2. La **plataforma no se versiona**: se regenera desde el XSA con
`platform.tcl`. La aplicación (`mcdma_app/`) y su *system project* sí se versionan.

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
