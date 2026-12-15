# PYNQ-Z2 · AXI MCDMA (DMA multicanal)

Proyecto de aprendizaje para entender y usar el **AXI MCDMA de Xilinx** (DMA multicanal,
siempre en Scatter-Gather) sobre la placa **PYNQ-Z2** (Zynq-7020, `xc7z020clg400-1`).

Es la continuación de [PYNQ_DmaScatterGatter_prj](https://github.com/fabioc9675/PYNQ_DmaScatterGatter_prj):
mismo flujo, mismas herramientas, ahora con 4 canales TX y 4 canales RX que comparten un stream
y se distinguen por `TDEST`.

- **Iteración 1:** loopback con 4 canales (`MM2S → FIFO → S2MM`), controlado primero desde una
  aplicación bare-metal en **Vitis 2022.2** y después desde **PYNQ** (Python, Jupyter).
- **Iteración 2:** 4 generadores de rampa en el PL → S2MM → PS: datos que nacen en la FPGA.
- **Iteración 3:** el MCDMA desde **C en Linux** (espacio de usuario, sin driver del kernel):
  primero en el Linux de PYNQ y después en **PetaLinux** con UIO.

El proyecto de Vivado se versiona con [Hog](https://hog.readthedocs.io) (CERN), incluido como submódulo.

## Requisitos

| Herramienta | Versión |
|---|---|
| Vivado / Vitis | 2022.2 |
| Git (con Git Bash en Windows) | ≥ 2.30 |

Los board files de la PYNQ-Z2 están en [boards/](boards): no hay que instalar nada en Vivado.

## Clonar

```bash
git clone --recursive https://github.com/fabioc9675/PYNQ_MultichannelDma_prj.git
# si ya clonaste sin --recursive:
git submodule update --init
```

## Crear el proyecto de Vivado con Hog

Desde la raíz del repo, en **Git Bash** (Windows) o Linux:

```bash
./hog.sh CREATE mcdma                 # crear / recrear el proyecto
./hog.sh WORKFLOW -recreate mcdma     # recrear + bitstream + XSA
```

No modifica nada fuera del repo (ver [docs/01_entorno_hog.md](docs/01_entorno_hog.md)).
El XSA queda en `Products/mcdma_bd_wrapper.xsa`.

El proyecto queda en `Projects/mcdma/mcdma.xpr` (carpeta ignorada por git: **nunca se versiona**;
se regenera siempre desde `Top/` y `BD/`).

## Estructura

```
Hog/                 Submódulo Hog (CERN), fijado a v10.58.0
Top/mcdma/           Proyecto Hog de la iteración 1 (loopback)
  hog.conf           Part, board, propiedades de síntesis/implementación
  list/*.src         Lista de fuentes que Hog añade al proyecto
  post-bitstream.tcl Copia el XSA a Products/
Top/mcdma_ramp/      Proyecto Hog de la iteración 2 (rampas en el PL)
BD/                  Block design (.bd y wrapper VHDL versionados)
boards/              Board files PYNQ-Z2 (para no depender de la instalación)
tcl/vivado_init.tcl  Registra boards/ en el Vivado que lanza hog.sh
hog.sh               Ejecuta Hog con Vivado 2022.2 (Git Bash)
src/                 HDL propio (VHDL): axis_ramp.vhd
sim/                 Testbench de axis_ramp y su script (xsim)
Vitis/               Workspace Vitis: platform.tcl, app.tcl, run.tcl
PYNQ/                get_overlay.sh (extrae .bit + .hwh del XSA) y el notebook
docs/                Guía paso a paso
```

Carpetas generadas (ignoradas): `Projects/`, `bin/`, `Products/`, `Vitis/mcdma_platform/`.

## Guía

1. [Teoría: AXI MCDMA](docs/00_teoria_mcdma.md)
2. [Entorno y flujo con Hog](docs/01_entorno_hog.md)
3. [Block design (lo haces tú)](docs/02_block_design.md)
4. [Aplicación Vitis bare-metal por etapas](docs/03_vitis_baremetal.md) ([Vitis/README.md](Vitis/README.md))
5. [PYNQ: el mismo MCDMA desde Python](docs/04_pynq.md)
6. [Iteración 2: rampas en el PL → S2MM (hardware)](docs/05_rampas_pl.md)
7. [Iteración 2 en Vitis: las rampas llegan a la DDR](docs/06_vitis_rampas.md)
8. [Iteración 2 en PYNQ: las rampas en Python, con gráficas](docs/07_pynq_rampas.md)
9. [Iteración 3: el MCDMA desde C en Linux, sin driver](docs/08_linux_c.md)
10. [Iteración 3 en PetaLinux: UIO, sin reconstruir la imagen](docs/09_petalinux.md)
11. [KR260: 8 rampas → MCDMA → PetaLinux](docs/10_kria_kr260.md)
