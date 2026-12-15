# 10. KR260: 8 rampas → AXI MCDMA → PetaLinux (C, UIO, XRT)

Esta guía es **completa por sí sola**: explica qué se construye, qué necesitas y cada paso, desde
clonar el repositorio hasta ver los datos en la placa. No hace falta leer nada más del repo.

## Qué vas a construir

Un sistema de adquisición de prueba en la **Kria KR260** (SOM K26, Zynq UltraScale+,
`xck26-sfvc784-2LV-c`):

- En la **lógica programable (PL)**, **8 generadores de rampa** hacen de ADC: cada uno produce
  muestras a un ritmo fijo y las agrupa en paquetes. Como el valor es una rampa (0, 1, 2, …), en
  la DDR se puede comprobar que no falta ni sobra ninguna muestra.
- Un **AXI MCDMA** (*Multichannel DMA* de Xilinx) escribe los paquetes en la **DDR**, cada canal
  en sus propios buffers, sin que la CPU copie nada.
- En **Linux (PetaLinux)**, un programa en **C en espacio de usuario**, sin driver del kernel
  para el DMA, prepara los buffers, arranca las rampas, recibe una interrupción cada pocos
  paquetes, revisa los datos y devuelve los buffers al DMA. Así, en continuo.

Todo se monta **encima del diseño base de Kria** (`kria_bd`: PS, relojes de 100 y 200 MHz,
controlador de interrupciones, LEDs y ventilador), que viene en el repo.

## Qué necesitas

| | |
|---|---|
| Placa | **KR260** con fuente, cable Ethernet (o USB-UART, 115200) |
| SD | Una imagen **PetaLinux 2022.2 para K26/KR260** que tenga: FPGA Manager (`fpgautil`, y `xmutil`/`dfx-mgr` si quieres la opción A del paso 9), `gcc` y `make`, **XRT** (`xrt`, `xrt-dev`) con el driver **`zocl`**, el driver **UIO** (`uio_pdrv_genirq`) y una **CMA** grande (`cma=` en la línea de arranque). La imagen `Kria_Petalinux_OS` cumple todo (`cma=900M`): **no hace falta reconstruir PetaLinux**. El paso 7 comprueba tu imagen |
| PC | Windows con **Vivado 2022.2** y **Vitis 2022.2** (para `bootgen`), **Git for Windows** (Git Bash) |
| Compilar el overlay | `dtc`: en la placa (si la imagen lo trae) o en cualquier Linux (`sudo apt install device-tree-compiler`) |

Todo lo necesario está en [`Kria/kr260_mcdma8/`](../Kria/kr260_mcdma8):

| Archivo | Qué es | Dónde se usa |
|---|---|---|
| `src/axis_ramp.vhd` (raíz del repo) | La rampa: genera un "ADC" por canal | Vivado (module reference) |
| `base_design/kria_bd.tcl` | El block design base de Kria (PS, relojes, interrupciones, LEDs, ventilador) | Vivado (consola Tcl) |
| `base_design/constraints/fan_pinout.xdc`, `uf_leds.xdc` | Pines del ventilador y de los LEDs del base | Vivado (constraints) |
| `kr260_mcdma8_add.tcl` | Añade las 8 rampas, el MCDMA y lo demás al `kria_bd` | Vivado (consola Tcl) |
| `Top/kr260_mcdma8/` (raíz del repo) | El proyecto Hog: `hog.conf`, listas de fuentes y *hooks* | `./hog.sh` y la GUI (§10.2) |
| `build.tcl` | Alternativa sin Hog: proyecto, base, añadido, bitstream, XSA (en `out/`) | Vivado batch |
| `kr260_mcdma8.dtsi` | Device tree overlay: bitstream, reloj, AFI, `zocl`, UIO | `dtc` → `.dtbo` |
| `shell.json` | Descripción del "app" para `xmutil`/`dfx-mgr` | placa |
| `uio_bind.sh` | Engancha los nodos `generic-uio` al driver UIO | placa |
| `sw/` (`mcdma8.h/.c`, `ramp_test.c`, `stream8.c`, `Makefile`) | Librería y programas en C | placa (`make`) |

La rama de git es **`devFabian`**.

---

## 10.0 Conceptos

Lo mínimo para entender el diseño y leer la salida de los programas.

### AXI4-Stream

Es el bus de datos entre los bloques del PL: sin direcciones, solo un flujo de palabras. Señales:

| Señal | Significado |
|---|---|
| `TDATA` (32 bits) | la palabra |
| `TVALID` / `TREADY` | la palabra pasa en el ciclo en que **los dos** están a 1 (el que recibe puede frenar al que envía bajando `TREADY`) |
| `TLAST` | marca la última palabra de un **paquete** |
| `TDEST` (4 bits) | a quién va el paquete: el MCDMA lo usa para elegir el **canal** (`TDEST` 0 → canal 1, …, 7 → canal 8) |
| `TID` (8), `TUSER` (16) | etiquetas libres; el MCDMA las guarda junto al paquete (*sideband*) |

### La rampa (`src/axis_ramp.vhd`)

Un bloque VHDL por canal, con dos *generics*: `CHANNEL` (1..8) y `PKT_WORDS` (512).

- Entrada `ctrl` (32 bits, de un AXI GPIO): bit `CHANNEL − 1` = **enable** de esa rampa;
  `[31:16]` = **periodo** P en ciclos de 100 MHz (P = 100 → una muestra por µs).
- Cada P ciclos genera una muestra. `TDATA` = **canal en `[31:28]`** y **número de muestra en
  `[27:0]`**, que sigue contando de un paquete al siguiente. Paquetes de 512 palabras (2 KB).
- `TUSER` = **número de paquete**, `TDEST` = canal − 1, `TID` = canal.
- Como un ADC de verdad, **no espera**: si en el momento de la muestra la salida está ocupada
  (`TREADY` = 0 demasiado tiempo), la muestra se pierde y suma 1 en su salida **`overflow`**
  (8 bits, se queda en 255). En los datos se ve como un salto en la rampa.
- Al activar el enable empieza desde la muestra 0; al quitarlo termina el paquete en curso.

### El AXI MCDMA en modo S2MM con *scatter-gather*

**S2MM** (*stream to memory-mapped*) es la dirección "del stream a la DDR"; aquí no usamos la
otra (MM2S). El MCDMA no tiene una dirección de destino fija: cada canal sigue una **lista de
descriptores** en la DDR que le preparamos nosotros. Cada descriptor (64 bytes, alineado a 64)
dice dónde escribir **un paquete**:

| Offset | Campo | Quién lo escribe |
|---|---|---|
| `0x00`/`0x04` | `NXTDESC` (64 bits): dirección **física** del siguiente descriptor | el programa |
| `0x08`/`0x0C` | `BUFFER_ADDRESS` (64 bits): dirección **física** del buffer | el programa |
| `0x14` | `CONTROL`: tamaño del buffer en bytes | el programa |
| `0x18` | `STATUS`: bit 31 **`Cmplt`**, bits 30..28 errores, bit 27 `SOF`, bit 26 `EOF`, `[22:0]` bytes recibidos | el DMA |
| `0x1C` | *sideband*: `TID` `[31:24]`, `TDEST` `[19:16]`, `TUSER` `[15:0]` del paquete | el DMA |

Un paquete completo de 2 KB deja `STATUS = 0x8C000800` (`Cmplt` + `SOF` + `EOF` + 0x800 bytes).

Los descriptores de un canal forman un **anillo** (el último apunta al primero). Dos registros
del canal mandan:

- **`CURDESC`**: por dónde empieza el DMA (se escribe una vez, antes de arrancar).
- **`TAILDESC`**: hasta dónde puede llegar. Escribirlo **arranca o reanuda** el canal. Cuando el
  DMA completa el descriptor de la cola, se para (*idle*).

El trabajo del programa en continuo es: esperar descriptores con `Cmplt`, revisar el paquete,
**borrar su `STATUS`** (el DMA no acepta un descriptor que ya tiene `Cmplt`) y **mover `TAILDESC`**
a él: así el DMA siempre tiene descriptores libres por delante. Si se le acaban, los paquetes que
llegan a ese canal **se descartan** (no frena el stream) y se cuentan en un registro
(`PKTDROP`).

Registros (base del MCDMA + `0x500` para S2MM; los de canal, + `(canal − 1) × 0x40`):

| Offset | Registro | Para qué |
|---|---|---|
| `0x500` | `CCR` | bit 0 `RS` (en marcha), bit 2 `RESET` |
| `0x504` | `CSR` | bit 0 `Halted`, bit 1 `Idle` |
| `0x508` | `CHEN` | un bit por canal habilitado |
| `0x510` | `ERR` | errores comunes |
| `0x514` | `CPKTDROP` | paquetes descartados, todos los canales |
| `0x540` | `CR` canal | bit 0 `Fetch` (arrancar el canal); bits 5..7 habilitan las IRQ (`IOC`, `Delay`, `Err`); `[23:16]` **coalescing** |
| `0x544` | `SR` canal | bits 5..7 IRQ pendientes (se borran escribiendo 1); bit 4 *packet drop*; bit 0 canal idle; `[23:16]` paquetes que faltan para la siguiente IRQ |
| `0x548`/`0x54C` | `CURDESC` | (64 bits) |
| `0x550`/`0x554` | `TAILDESC` | (64 bits; el programa escribe la parte baja y luego la alta, en el mismo orden que el driver de Xilinx) |
| `0x558` | `PKTDROP` canal | descartados en ese canal (**se borra al leerlo**) |

**Interrupciones y *coalescing*.** Cada canal tiene su interrupción. Con *coalescing* N, el canal
avisa **cada N paquetes** (la interrupción `IOC`), no en cada uno: menos interrupciones, menos CPU.

### Linux sin driver del DMA

El kernel trae un driver para el MCDMA (`xilinx_dma`), pero está pensado para otros drivers del
kernel, no para un programa. Aquí lo hacemos todo desde el programa, con tres piezas de Linux:

- **Device tree overlay** (`.dtbo`): le dice al kernel qué hay en el PL y con qué bitstream
  programarlo. Lo carga el **FPGA Manager** (`fpgautil` o `xmutil`) junto con el bitstream.
- **UIO** (*Userspace I/O*): por cada nodo `generic-uio` del overlay aparece un `/dev/uioN`. Con
  `mmap()` se ven los **registros**; con `read()` se **espera la interrupción** y con `write()` de
  un 1 se vuelve a habilitar.
- **XRT** (con el driver `zocl`): da memoria **físicamente contigua** (de la CMA), mapeada **sin
  caché** (lo que escribe el DMA se ve sin más), y su **dirección física**, que es la que va en
  los descriptores. El programa usa la dirección **virtual** para leer y escribir, y la **física**
  para el DMA.

## 10.1 Arquitectura

```
 PL (clk_wiz_0/clk_out1 = 100 MHz, proc_sys_reset_1)
 ┌──────────────┐   ┌───────────────┐
 │ axis_ramp_0  │──▶│ FIFO 2048 pkt │──┐
 │  CHANNEL = 1 │   └───────────────┘  │   ┌──────────────┐   ┌──────────────────┐   ┌──────────┐
 │     ...      │         ...          ├──▶│ AXIS Switch  │──▶│ AXI MCDMA S2MM   │──▶│ axi_mem_ │──▶ S_AXI_HP0_FPD ──▶ DDR
 │ axis_ramp_7  │──▶│ FIFO 2048 pkt │──┘   │ 8:1, TDEST   │   │ 8 canales, 64 b  │   │ intercon │
 │  CHANNEL = 8 │   └───────────────┘      │ arb. en TLAST│   │ SG + S2MM        │   └──────────┘
 └──────▲───────┘                          └──────────────┘   └───┬──────────────┘
        │ ctrl [7:0] enables, [31:16] periodo                    │ s2mm_ch1..8_introut
 ┌──────┴──────┐  ┌──────────┐                                   ▼
 │ ramp_gpio   │  │ ovf_gpio │  ◀── overflow de las rampas       concat ──▶ pl_ps_irq1[7:0] (GIC 136..143)
 └──────▲──────┘  └────▲─────┘
        └──── ps8_0_axi_periph (M_AXI_HPM0_LPD, el del diseño base) ──── también: MCDMA S_AXI_LITE
```

- **Rampa** (`axis_ramp.vhd`, §10.0): 8 instancias, `CHANNEL` = 1..8, todas con el mismo `ctrl`.
- **FIFO en modo paquete** (2048): el switch solo ve un paquete cuando está completo; sin esto una
  rampa lenta retendría el switch hasta su `TLAST` y las demás se desbordarían.
- **Switch 8:1**: enruta por `TDEST` (0..7) y **re-arbitra solo en `TLAST`**. Por defecto arbitra
  palabra a palabra y deja el caudal a la mitad; y por defecto `M00` solo acepta `TDEST` 0.
- **MCDMA**: solo S2MM, 8 canales, **direcciones de 64 bits** (en la KR260 la DDR llega hasta
  `0x8_7FFF_FFFF` y la CMA puede quedar por encima de 4 GB).
- **Registros** en el `ps8_0_axi_periph` que ya tiene el diseño base (HPM0_LPD), tres maestros
  más; el interconnect cruza de 200 MHz (`clk_out2`) a 100 MHz (`clk_out1`).
- **Interrupciones** en `pl_ps_irq1` (el `pl_ps_irq0` es del `axi_intc` del diseño base).

| Bloque | Dirección | Tamaño | Nodo UIO |
|---|---|---|---|
| `axi_intc_0` (base) | `0x8000_0000` | 64K | — |
| `uf_leds` (base) | `0x800A_0000` | 64K | — |
| `axi_mcdma_0` | **`0x8010_0000`** | 64K | `mcdma` |
| `ramp_gpio`: ch1 salida `ctrl`, ch2 entrada overflow 1..4 | **`0x8011_0000`** | 64K | `ramp_gpio` |
| `ovf_gpio`: entrada overflow 5..8 | **`0x8012_0000`** | 64K | `ovf_gpio` |

| Interrupción | `pl_ps_irq1` | GIC | SPI (device tree) | Nodo UIO |
|---|---|---|---|---|
| `s2mm_ch1_introut` .. `s2mm_ch8_introut` | 0 .. 7 | **136 .. 143** | **104 .. 111** | `s2mm_ch1` .. `s2mm_ch8` |

**Caudal.** Cada rampa da 400/P MB/s; las 8, **3200/P MB/s**. El stream del S2MM (32 bits a
100 MHz) admite **400 MB/s** como máximo; en la práctica algo menos (en una Zynq-7000, con este mismo
diseño a 4 canales, se midieron ~354 MB/s sostenidos). Por eso el periodo por defecto es **P = 16** (200 MB/s en total). Con P = 8 (400 MB/s)
habrá pérdidas seguro.

---

## 10.2 Hardware en Vivado 2022.2, con Hog

### Qué es Hog y por qué lo usamos

Un proyecto de Vivado (`.xpr` y sus carpetas) pesa cientos de MB, cambia en cada build y no se
lleva bien con git. **Hog** (*HDL on git*, del CERN) es un conjunto de scripts Tcl que **recrea el
proyecto de Vivado a partir de unos pocos archivos de texto del repo**. En git solo se guarda:

| Archivo | Qué dice |
|---|---|
| `Top/kr260_mcdma8/hog.conf` | parte (`xck26-sfvc784-2LV-c`), placa (`kr260_som` 1.1), lenguaje VHDL |
| `Top/kr260_mcdma8/list/xil_defaultlib.src` | fuentes HDL (la rampa y el wrapper del BD, que es el *top*) |
| `Top/kr260_mcdma8/list/ips.src` | el block design (`BD/kria_bd/kria_bd.bd`) |
| `Top/kr260_mcdma8/list/constraints.con` | las `.xdc` del diseño base (ventilador y LEDs) |
| `Top/kr260_mcdma8/post-creation.tcl` | se ejecuta al crear el proyecto: la conexión con el carrier KR260 |
| `Top/kr260_mcdma8/post-bitstream.tcl` | se ejecuta al terminar el bitstream: copia `.bit` y XSA a `Kria/kr260_mcdma8/out/` |
| `BD/kria_bd/kria_bd.bd` y `BD/kria_bd/hdl/kria_bd_wrapper.vhd` | el block design y su wrapper (los harás tú en el paso 2) |

El proyecto de Vivado se crea en **`Projects/kr260_mcdma8/`**, que git ignora: se puede borrar y
recrear cuando quieras. Además Hog **graba en el bitstream la versión de git** (tag y commit) y
**comprueba al sintetizar** que el proyecto coincide con las listas. Por eso hay una regla: **haz
commit antes de construir**; si hay cambios sin commit, la versión sale como `-dirty` (o 0).

Hay dos formas de construir, y las dos dan lo mismo:

- **En la GUI** (pasos 1–3): tú haces el block design y lanzas el bitstream. Es la de esta guía.
- **Por comandos** (al final de esta sección): una línea recrea el proyecto y lo construye todo,
  sin abrir la GUI. Sirve una vez que el block design está en git.

### Paso 0 — Requisitos

- **Vivado 2022.2** (y Vitis 2022.2 para `bootgen`, paso 4). Los archivos de placa de la KR260
  vienen con Vivado; compruébalo en **Git Bash** (cambia `/c/` por `/d/` si instalaste en `D:`):

  ```bash
  ls /c/Xilinx/Vivado/2022.2/data/xhub/boards/XilinxBoardStore/boards/Xilinx | grep kr260
  ```

  Debe listar `kr260_carrier` y `kr260_som`.
- **Git Bash** (Git for Windows). Todos los comandos de esta guía en el PC son de Git Bash.
- El repo **con sus submódulos** (Hog es un submódulo):

  ```bash
  git clone --recurse-submodules https://github.com/fabioc9675/PYNQ_MultichannelDma_prj.git
  cd PYNQ_MultichannelDma_prj
  git checkout devFabian
  git submodule update --init
  ls Hog/Tcl/launch.tcl
  ```

- `./hog.sh` (en la raíz del repo) lanza Vivado 2022.2 en modo batch con Hog. Busca Vivado en
  `C:\Xilinx` o `D:\Xilinx`; si está en otro sitio: `XILINX_ROOT=/e/Xilinx ./hog.sh ...`. Solo
  cambia el `PATH` de su propio proceso: no toca nada de Windows ni de tu instalación.

### Paso 1 — Crear el proyecto con Hog

En **Git Bash**, en la raíz del repo, **con la GUI de Vivado cerrada** (si tienes abierto este
mismo proyecto, los dos procesos chocan):

```bash
./hog.sh CREATE kr260_mcdma8
```

Tarda un par de minutos. Al final debe decir:

```
INFO: [Hog:...] KR260 carrier connection: som240_1_connector xilinx.com:kr260_carrier:som240_1_connector:1.0 som240_2_connector xilinx.com:kr260_carrier:som240_2_connector:1.0
INFO: [Hog:CreateProject-0] Project kr260_mcdma8 created successfully in Projects/kr260_mcdma8.
```

Abre la GUI normalmente (menú Inicio → **Vivado 2022.2**) y **File → Open Project →
`<repo>/Projects/kr260_mcdma8/kr260_mcdma8.xpr`**. En *Sources* ya están `axis_ramp.vhd` y las dos
`.xdc`; en *Settings → General* la placa es **Kria KR260 Robotics Starter Kit SOM** con su
*connection* al carrier.

> **Nunca** ejecutes `source Hog/Tcl/launch.tcl` desde la consola Tcl de la GUI: Hog termina con
> `exit` y cierra Vivado. Hog se usa desde Git Bash con `./hog.sh`.

### Paso 2 — El block design, en la GUI

**a. Crear el BD dentro del repo.** *Flow Navigator → IP INTEGRATOR → Create Block Design*:

- *Design name*: **`kria_bd`**
- *Directory*: despliega la lista, *Choose Location...* y elige **`<repo>/BD`** (no
  `<Local to Project>`). **Es lo más importante del paso**: así el `.bd` queda en
  `BD/kria_bd/kria_bd.bd`, dentro de git; si queda en `Projects/`, se pierde al recrear.
- *Specify source set*: *Design Sources*. **OK**: se abre un BD vacío.

**b. El diseño base de Kria.** En la consola Tcl (abajo), con **barras normales** `/` en la ruta:

```tcl
cd C:/<ruta>/PYNQ_MultichannelDma_prj
source Kria/kr260_mcdma8/base_design/kria_bd.tcl
```

El script ve que hay un BD vacío llamado `kria_bd` y lo construye dentro (`Constructing design in
IPI design <kria_bd>`): el PS de Zynq UltraScale+, `clk_wiz_0` (`clk_out1` 100 MHz, `clk_out2`
200 MHz), `axi_intc_0`, los LEDs y el ventilador por `ps8_0_axi_periph` (HPM0_LPD). Pulsa
*Regenerate Layout* para verlo ordenado.

**c. Las 8 rampas y el MCDMA.** Esta tabla es lo que hay que añadir, en orden. Hazlo **a mano**
en la GUI si quieres aprender cada bloque (*Add IP* con el `+`; *Add Module* con clic derecho en el
lienzo para `axis_ramp`; doble clic para configurar):

| # | Bloque | Configuración |
|---|---|---|
| 1 | `zynq_ultra_ps_e_0` | Doble clic → *PS-PL Configuration*: en **PS-PL Interfaces → Slave Interface → AXI HP → AXI HP0 FPD** = 1 (128 bits, por defecto); en **General → Interrupts → PL to PS → IRQ1[0-7]** = 1 (**IRQ0[0-7]** ya está activado: es del `axi_intc_0` del diseño base, déjalo). Aparecen los pines `S_AXI_HP0_FPD`, `saxihp0_fpd_aclk` y `pl_ps_irq1[7:0]`. `saxihp0_fpd_aclk` ← `clk_wiz_0/clk_out1` |
| 2 | **AXI MCDMA** `axi_mcdma_0` | MM2S **desactivado**; S2MM con **8 canales**; *Width of Buffer Length Register* **23**; **Address Width 64**; interrupciones por canal (por defecto) |
| 3 | **AXI GPIO** `ramp_gpio` | ch1 *All Outputs* 32 bits, valor por defecto 0 (rampas paradas); *Dual*; ch2 *All Inputs* 32 bits |
| 4 | **AXI GPIO** `ovf_gpio` | *All Inputs* 32 bits |
| 5 | 2 × **Concat** `concat_ovf_lo/hi` | 4 entradas de 8 bits: `overflow` de rampas 1..4 → `ramp_gpio/gpio2_io_i`; 5..8 → `ovf_gpio/gpio_io_i` |
| 6 | 8 × **`axis_ramp`** (Add Module) | `axis_ramp_0..7` con **CHANNEL = 1..8**; `ctrl` ← `ramp_gpio/gpio_io_o` |
| 7 | 8 × **AXI4-Stream Data FIFO** | **FIFO depth 2048**, **packet mode Yes**; `axis_ramp_N.m_axis → axis_data_fifo_N.S_AXIS` |
| 8 | **AXI4-Stream Switch** `axis_switch_0` | **8 esclavos, 1 maestro**; `S0N_AXIS ← FIFO N`; `M00_AXIS → axi_mcdma_0/S_AXIS_S2MM`. Se configura en el paso 12 |
| 9 | `ps8_0_axi_periph` (del base) | `NUM_MI` 2 → **5**: `M02` → MCDMA `S_AXI_LITE`, `M03` → `ramp_gpio`, `M04` → `ovf_gpio`; `M02..M04_ACLK` ← `clk_out1`, `ARESETN` ← `proc_sys_reset_1/peripheral_aresetn` |
| 10 | **AXI Interconnect** `axi_mem_intercon` | 2 esclavos, 1 maestro: `S00` ← `M_AXI_S2MM`, `S01` ← `M_AXI_SG`, `M00` → `S_AXI_HP0_FPD` |
| 11 | relojes y resets | todo lo nuevo a **`clk_wiz_0/clk_out1`** (100 MHz) y **`proc_sys_reset_1/peripheral_aresetn`** (en el base ese reset ya existe y estaba libre) |
| 12 | **Concat** `concat_mcdma_irq` | 8 entradas: `s2mm_ch1..8_introut` → **`pl_ps_irq1`** |
| 13 | switch (tras validar) | **Arbitrate on TLAST = Yes**, luego **max transfers = 0**; *Routing*: **M00 High TDEST = 0x7** |
| 14 | *Address Editor* | MCDMA `0x8010_0000`, `ramp_gpio` `0x8011_0000`, `ovf_gpio` `0x8012_0000` (64K); los espacios SG y S2MM del MCDMA → HP0 (DDR baja y alta), *Assign All* |

**Dos relojes, a propósito.** Lo del diseño base (el `ps8_0_axi_periph`, el `axi_intc_0`, los
LEDs) va a **200 MHz** (`clk_out2`, con el reset `proc_sys_reset_2`). **Todo lo nuevo va a 100 MHz**
(`clk_out1`, con **`proc_sys_reset_1`**): el periodo de las rampas se cuenta en ciclos de 100 MHz
(P = 100 → 1 µs) y los programas en C calculan los tiempos con ese reloj. No hay que sincronizar
nada a mano: el `ps8_0_axi_periph` es un AXI Interconnect y cruza de reloj en cada puerto (su `ACLK`
y `S00_ACLK` siguen a 200 MHz; los `M02..M04_ACLK` nuevos, a 100), y el puerto HP0 acepta el reloj
que le des en `saxihp0_fpd_aclk`. La regla: **cada reloj con su reset** (100 MHz con
`proc_sys_reset_1/peripheral_aresetn`, 200 MHz con `proc_sys_reset_2`); un bloque a 100 MHz con el
reset de 200 es un error típico que *Validate* no siempre detecta.

**Relojes y resets de cada bloque nuevo** (todos a 100 MHz):

| Bloque | Pines de reloj → `clk_wiz_0/clk_out1` | Pines de reset → `proc_sys_reset_1/peripheral_aresetn` |
|---|---|---|
| `axi_mcdma_0` | `s_axi_lite_aclk` (registros) y `s_axi_aclk` (SG y datos) | `axi_resetn` |
| `ramp_gpio`, `ovf_gpio` | `s_axi_aclk` | `s_axi_aresetn` |
| `axis_ramp_0..7` | `aclk` | `aresetn` |
| `axis_data_fifo_0..7` | `s_axis_aclk` | `s_axis_aresetn` |
| `axis_switch_0` | `aclk` | `aresetn` |
| `axi_mem_intercon` | **todos**: `ACLK`, `S00_ACLK`, `S01_ACLK`, `M00_ACLK` | **todos**: `ARESETN`, `S00/S01/M00_ARESETN` |
| `ps8_0_axi_periph` (del base) | solo los nuevos `M02_ACLK`, `M03_ACLK`, `M04_ACLK` | solo `M02/M03/M04_ARESETN` |
| `zynq_ultra_ps_e_0` | `saxihp0_fpd_aclk` | — |

En `ps8_0_axi_periph`, `ACLK`, `S00_ACLK`, `M00_ACLK` y `M01_ACLK` **siguen a 200 MHz**
(`clk_out2`, `proc_sys_reset_2`), como en el base.

**Cuidado con *Run Connection Automation*.** Al conectar el `S_AXI_LITE` del MCDMA o de los GPIO al
`ps8_0_axi_periph`, propone **el reloj de ese interconnect, el de 200 MHz**. Dos formas de evitarlo:

1. **Conectar a mano** (recomendado): sube *Number of Master Interfaces* del `ps8_0_axi_periph` a
   5, arrastra `M02_AXI` → `axi_mcdma_0/S_AXI_LITE`, `M03_AXI` → `ramp_gpio/S_AXI`, `M04_AXI` →
   `ovf_gpio/S_AXI`, y conecta los relojes y resets de la tabla.
2. **Con la automatización**, cambiando en su ventana, para cada interfaz marcada, **Clock source
   for Slave interface** a **`/clk_wiz_0/clk_out1 (100 MHz)`** (deja *Clock source for driving
   Bridge IP* como esté). Después revisa que **no haya creado** un reset nuevo
   (`rst_clk_wiz_0_100M` o parecido: bórralo y usa `proc_sys_reset_1`) ni un SmartConnect o
   interconnect nuevo (todo cuelga del `ps8_0_axi_periph` que ya existe).

**Comprobación** (consola Tcl; lista el reloj y el reset de todos los bloques nuevos):

```tcl
foreach c [get_bd_cells -regexp {axi_mcdma_0|ramp_gpio|ovf_gpio|axis_ramp_.|axis_data_fifo_.|axis_switch_0|axi_mem_intercon}] { foreach p [get_bd_pins -of_objects $c -filter {TYPE == clk || TYPE == rst}] { puts "[get_property NAME $c]/[get_property NAME $p] <- [get_bd_nets -quiet -of_objects $p]" } }
foreach p {M02_ACLK M03_ACLK M04_ACLK M02_ARESETN M03_ARESETN M04_ARESETN} { puts "ps8_0_axi_periph/$p <- [get_bd_nets -quiet -of_objects [get_bd_pins ps8_0_axi_periph/$p]]" }
```

Todos los relojes deben salir en la red **`clk_wiz_0_clk_out1`** y todos los resets en
**`proc_sys_reset_1_peripheral_aresetn`** (si conectaste a mano, el nombre de la red puede ser otro:
lo que importa es que sea la misma para todos y que salga de `clk_out1` / `proc_sys_reset_1`).
Ninguna línea debe quedar vacía después de `<-`.

O todo de una vez, con el script que hace exactamente esa tabla (en la consola Tcl):

```tcl
source Kria/kr260_mcdma8/kr260_mcdma8_add.tcl
```

Con el script, al final imprime la comprobación del switch; a mano, compruébalo tú (consola Tcl):

```tcl
foreach p {CONFIG.ARB_ON_TLAST CONFIG.ARB_ON_MAX_XFERS CONFIG.M00_AXIS_HIGHTDEST} { puts "$p = [get_property $p [get_bd_cells axis_switch_0]]" }
```

Debe dar:

```
CONFIG.ARB_ON_TLAST = 1
CONFIG.ARB_ON_MAX_XFERS = 0
CONFIG.M00_AXIS_HIGHTDEST = 0x00000007
```

**Vuelve a comprobarlo cada vez que edites el BD.** Si re-customizas el switch, Vivado lo devuelve a
sus valores de fábrica: arbitra **palabra a palabra** (el caudal cae a la mitad) y `M00` solo
acepta **`TDEST` 0** (los paquetes de los canales 2..8 se descartan). No da ningún error: solo se
ve en la placa.

**d. Validar.** *Validate Design* (F6, o el botón del check): **sin errores**. Los *critical
warnings* de direcciones no asignadas se arreglan con *Address Editor → Assign All*.

**e. El wrapper.** En *Sources*, clic derecho en `kria_bd` → *Create HDL Wrapper* → **Let Vivado
manage wrapper and auto-update**. Se crea `BD/kria_bd/hdl/kria_bd_wrapper.vhd` y queda como *top*
(en negrita). *File → Save Block Design* (Ctrl+S).

### Paso 3 — Registrar el BD en Hog, commit y bitstream

**a. Las listas de Hog.** El BD y el wrapper ya existen; ahora Hog tiene que saberlo. Edita los dos
archivos (con cualquier editor; guárdalos con finales de línea **LF**) y quita el `# ` del principio
de las líneas del BD:

`Top/kr260_mcdma8/list/ips.src`:

```
# Block design of the KR260 project. After creating it (docs/10_kria_kr260.md, step 3), remove the leading '# '.
BD/kria_bd/kria_bd.bd
```

`Top/kr260_mcdma8/list/xil_defaultlib.src`:

```
# Sources of the KR260 project. After creating the block design and its wrapper (docs/10_kria_kr260.md, step 3),
# remove the leading '# ' from the wrapper line.
BD/kria_bd/hdl/kria_bd_wrapper.vhd top=kria_bd_wrapper 93
src/axis_ramp.vhd 93
```

(`top=kria_bd_wrapper` le dice a Hog cuál es el *top*; `93` es la versión de VHDL.)

**b. Commit.** En Git Bash:

```bash
git status --short
```

Debe mostrar **solo** estas tres líneas (el `.gitignore` del repo ignora el resto de lo que Vivado
genera en `BD/kria_bd/`: `ip/`, `synth/`, `sim/`...):

```
?? BD/kria_bd/
 M Top/kr260_mcdma8/list/ips.src
 M Top/kr260_mcdma8/list/xil_defaultlib.src
```

y `git status --short -uall BD` debe listar solo `kria_bd.bd` y `hdl/kria_bd_wrapper.vhd`. Entonces:

```bash
git add BD/kria_bd Top/kr260_mcdma8/list
git commit -m "Add the KR260 block design: base design plus 8 ramps into the MCDMA"
```

**c. Bitstream.** En la GUI: *Flow Navigator → Generate Bitstream* (acepta lanzar síntesis e
implementación). Tarda 15–25 min. Hog interviene sin que hagas nada:

- antes de sintetizar comprueba que el proyecto coincide con las listas y escribe la versión de
  git en el diseño (en la consola: `INFO: [Hog:...]`);
- al terminar el bitstream deja todo en **`bin/kr260_mcdma8-<versión>/`** (`.bit`, `.xsa`,
  reportes) y nuestro `post-bitstream.tcl` copia a **`Kria/kr260_mcdma8/out/`**:
  `kr260_mcdma8.bit`, `kria_bd_wrapper.xsa` y `version.txt` (la versión de git).

La versión es la de `git describe` (por ejemplo `v0.0.3`, o `v0.0.3-5-gabc1234` si hay commits
después del tag). Si termina en **`-dirty`**, construiste con cambios sin commit: repite el paso b.
Si Vivado regenera el wrapper después del commit (solo cambian las líneas `--Date`/`--Host`), haz
commit también de eso, o el siguiente build saldrá `-dirty`.

**d. Timing.** *Open Implemented Design → Report Timing Summary*: **WNS positivo** (en mi build,
+1.07 ns). Si es negativo, no sigas: algo quedó a un reloj distinto del de la tabla.

### Construir por comandos (sin GUI)

Una vez que el BD está en git (paso 3b), todo el proyecto se puede recrear y construir con una
línea en Git Bash, **con la GUI cerrada** (`-recreate` borra `Projects/kr260_mcdma8` y lo vuelve a
crear desde las listas):

```bash
./hog.sh WORKFLOW -recreate kr260_mcdma8
```

Deja lo mismo que la GUI: `bin/kr260_mcdma8-<versión>/` y `Kria/kr260_mcdma8/out/`. Es la forma de
comprobar que lo que está en git basta para reproducir el diseño.

**Sin Hog** también se puede (por ejemplo, para probar algo rápido sin tocar `BD/`):
`Kria/kr260_mcdma8/build.tcl` crea su propio proyecto en `Kria/kr260_mcdma8/proj/` con el diseño
base y el añadido, y deja `.bit`, XSA y reportes en `out/` (unos 20 min):

```bash
cd Kria/kr260_mcdma8
PATH=/c/Xilinx/Vivado/2022.2/bin:$PATH vivado.bat -mode batch -source build.tcl
```

Ese proyecto no lleva versión de git ni comprobaciones de Hog.

### Resultado de referencia

Lo que salió en mi build (Vivado 2022.2, en el PC, sin KR260):

| | |
|---|---|
| Comprobación del switch | `ARB_ON_TLAST 1`, `ARB_ON_MAX_XFERS 0`, `M00_AXIS_HIGHTDEST 0x7` |
| Direcciones | MCDMA `0x8010_0000`, `ramp_gpio` `0x8011_0000`, `ovf_gpio` `0x8012_0000` (64K); las del base sin cambios; SG y S2MM ven `HP0_DDR_LOW` (2 GB en 0) y `HP0_DDR_HIGH` (32 GB en `0x8_0000_0000`) |
| Timing | **WNS +1.074 ns**, WHS +0.010 ns, 0 caminos fallando |
| Recursos | 8831 LUT (7,5 %), 12 655 FF (5,4 %), 2,5 BRAM, **8 URAM** (las 8 FIFO de 2048 van en UltraRAM), 0 DSP |
| PS en el XSA | HP0 (`SAXIGP2`) 128 bits, HPM0/1_FPD 128 (no usados), HPM0_LPD 32, `IRQ1` activado, `pl_clk0` 99,999 MHz |
| `bootgen -arch zynqmp` | `.bit` 3 693 069 B → `.bit.bin` 3 692 936 B |

## 10.3 Los archivos para la placa (en el PC)

### Paso 4 — El bitstream para el FPGA Manager: `.bit.bin`

El `.bit` de Vivado lleva una cabecera de texto; el FPGA Manager de Linux quiere solo los datos.
Lo convierte `bootgen` (de Vitis), con `-arch zynqmp`. El `.bit` ya está en
**`Kria/kr260_mcdma8/out/kr260_mcdma8.bit`** (lo dejó ahí Hog en el paso 3, o `build.tcl`). En
**Git Bash**:

```bash
cd Kria/kr260_mcdma8/out
cat version.txt                 # la versión de git del bitstream (solo con Hog)
cat > kr260_mcdma8.bif <<'EOF'
all:
{
  kr260_mcdma8.bit
}
EOF
/d/Xilinx/Vitis/2022.2/bin/bootgen.bat -image kr260_mcdma8.bif -arch zynqmp -process_bitstream bin -w on
ls -l kr260_mcdma8.bit kr260_mcdma8.bit.bin
```

(Con Vitis en `C:\Xilinx`, cambia `/d/` por `/c/`; en Linux, `bootgen` sin `.bat`.) El `.bit.bin`
debe salir unos cientos de bytes más corto que el `.bit` (la cabecera). Se tiene que llamar
**`kr260_mcdma8.bit.bin`**: es el `firmware-name` del overlay.

### Paso 5 — El overlay: `kr260_mcdma8.dtsi`

Un *device tree overlay* le cuenta al kernel qué hay en el PL cuando se carga. El nuestro
([`kr260_mcdma8.dtsi`](../Kria/kr260_mcdma8/kr260_mcdma8.dtsi)) tiene, pegado a nodos del árbol
de la placa por sus **etiquetas**:

| Fragmento | Para qué |
|---|---|
| `&fpga_full`: `firmware-name`, `resets` | programar el PL con `/lib/firmware/kr260_mcdma8.bit.bin`; las 4 líneas de reset del PL (`zynqmp_reset` 116..119) |
| `&amba` → `afi0` (`xlnx,afi-fpga`) | ancho de los puertos AXI PS-PL: HP0 128 bits (`0`), HPM FPD 128 (`0xa00`), **HPM0_LPD 32** (`0x000`), como en el diseño |
| `&amba` → `clocking0` (`xlnx,fclk`) | `pl_clk0` = reloj **71** del `zynqmp_clk` a **100 MHz** (entrada del `clk_wiz_0`) |
| `&amba` → `zyxclmm_drm` (`xlnx,zocl`) | el driver de XRT: crea `/dev/dri/renderD128`, de donde el programa pide memoria DMA (CMA) |
| `&amba` → `mcdma@80100000`, `ramp_gpio@80110000`, `ovf_gpio@80120000` (`generic-uio`, con `reg`) | los registros, que el programa mapea con `mmap()` de `/dev/uioN` |
| `&amba` → `s2mm_ch1..8` (`generic-uio`, `interrupts = <0 104..111 4>`) | una interrupción por canal: `0` = SPI, `104` = 136 − 32, `4` = nivel alto |

- **No hay nodo con el `compatible` del MCDMA** (`xlnx,axi-mcdma-1.00.a`): el `xilinx_dma` del
  kernel lo tomaría y nos pelearíamos por los registros. Tampoco del GPIO. Todo va por UIO.
- Bajo `amba` en ZynqMP las direcciones tienen **2 celdas** (`#address-cells = <2>`), por eso
  `reg = <0x0 0x80100000 0x0 0x10000>`.
- **No redefinas `#address-cells`/`#size-cells` en `&fpga_full`**: un overlay no puede cambiar
  esas propiedades de un nodo existente y el kernel rechaza el overlay entero (`OF: overlay:
  ERROR: changing value of #address-cells is not allowed`).
- `afi0`: los valores son los que genera PetaLinux para un diseño con todo a 128 bits salvo
  HPM0_LPD a 32. Si importas este XSA en un proyecto PetaLinux, compáralo con el `afi0` del
  `pl.dtsi` que genera (`components/plnx_workspace/device-tree/device-tree/pl.dtsi`).

### Paso 6 — Compilar el overlay

`dtc` no corre en Windows. Dos opciones:

- **En la placa**, si tiene `dtc` (`which dtc`): se copia el `.dtsi` y se compila allí.
- **En el servidor de PetaLinux** (Linux): `dtc` del sistema (`sudo apt install
  device-tree-compiler`) o el de PetaLinux.

```bash
dtc -@ -I dts -O dtb -o kr260_mcdma8.dtbo kr260_mcdma8.dtsi
```

`-@` genera `__fixups__` para resolver `&fpga_full`, `&amba`, `&zynqmp_clk`, `&zynqmp_reset` y
`&gic` contra el árbol de la placa al aplicarlo. Comprueba al revés (`dtc -I dtb -O dts
kr260_mcdma8.dtbo`): un warning `Could not get phandle node` al descompilar es normal (son los
huecos que rellena el kernel).

---

## 10.4 En la placa

Usuario `petalinux`; `sudo` pide su contraseña. **El rootfs de esta imagen es un initrd
(`root=/dev/ram0`): lo que copies a `/home` o `/lib/firmware` se pierde al reiniciar.** Guarda los
archivos en la partición FAT de la SD si quieres que queden (`/run/media/...` o `/boot`; mira
`mount`).

### Paso 7 — Reconocimiento (solo lectura)

```bash
uname -r
zcat /proc/config.gz | grep -E "CONFIG_UIO=|UIO_PDRV_GENIRQ|STRICT_DEVMEM|XILINX_DMA=|OF_OVERLAY|FPGA_MGR_ZYNQMP"
lsmod | grep -E "uio|zocl"
ls /proc/device-tree/__symbols__/ | grep -E "^(fpga_full|amba|zynqmp_clk|zynqmp_reset|gic)$"
which gcc make dtc fpgautil xmutil
ls /usr/include/xrt/xrt_bo.h /usr/lib/libxrt_coreutil.so*
sudo xmutil listapps
cat /sys/class/fpga_manager/fpga0/state
ls /dev/dri /dev/uio* 2>&1
grep -i cma /proc/meminfo
```

Qué buscar:

- Las **5 etiquetas** (`fpga_full`, `amba`, `zynqmp_clk`, `zynqmp_reset`, `gic`): si falta
  alguna, el overlay no se aplica; búscala en `ls /proc/device-tree/__symbols__/` y cambia el
  nombre en el `.dtsi`.
- `UIO_PDRV_GENIRQ`: `=m` (módulo) o `=y` (dentro del kernel). Cualquiera sirve con
  `uio_bind.sh` (paso 10).
- `gcc`, `make`, los headers y la librería de XRT: para compilar en la placa.
- `xmutil listapps`: qué app está cargada en el PL (en la columna *Active*). Hay que descargarla
  antes de cargar la nuestra.
- `CmaTotal` grande (con `cma=900M`): la memoria DMA sale de ahí.

### Paso 8 — Copiar los archivos

Desde el PC (Git Bash), con la IP de la placa. **`-O`** porque algunas imágenes no traen
`sftp-server` y el `scp` moderno lo necesita:

```bash
scp -O kr260_mcdma8.bit.bin kr260_mcdma8.dtbo Kria/kr260_mcdma8/shell.json Kria/kr260_mcdma8/uio_bind.sh petalinux@<IP>:~/
scp -O -r Kria/kr260_mcdma8/sw petalinux@<IP>:~/
```

(Si compilas el overlay en la placa, copia también `kr260_mcdma8.dtsi` y haz el paso 6 allí.)

### Paso 9 — Cargar el diseño

**Opción A — `xmutil` (la forma Kria).** `dfx-mgr` busca "apps" en
`/lib/firmware/xilinx/<nombre>/` con un `.bit.bin`, un `.dtbo` y un `shell.json`:

```bash
sudo mkdir -p /lib/firmware/xilinx/kr260_mcdma8
sudo cp ~/kr260_mcdma8.bit.bin ~/kr260_mcdma8.dtbo ~/shell.json /lib/firmware/xilinx/kr260_mcdma8/
sudo xmutil listapps
sudo xmutil unloadapp
sudo xmutil loadapp kr260_mcdma8
```

**Opción B — `fpgautil`**, si no usas `dfx-mgr`:

```bash
sudo xmutil unloadapp
sudo fpgautil -b ~/kr260_mcdma8.bit.bin -o ~/kr260_mcdma8.dtbo
```

Comprueba:

```bash
cat /sys/class/fpga_manager/fpga0/state
ls /proc/device-tree/axi/ | grep -E "clocking0|afi0|zyxclmm|mcdma|gpio|s2mm"
ls /dev/dri
dmesg | tail -20
```

Espero `operating`, los nodos nuevos bajo `/proc/device-tree/axi/` (la etiqueta `amba` es el nodo
`/axi`), `renderD128` en `/dev/dri` y en `dmesg` la carga del bitstream y `Initialized zocl`, sin
`OF: overlay: ERROR`. Avisos que **no** son errores: `memory leak will occur if overlay removed`,
`IRQ index 0 not found` (de `zocl`), `mkdir: ... /configfs: File exists` (de `fpgautil`).

Si un intento falla después de programar el PL, la región puede quedar ocupada (`Region already
has overlay applied`): `sudo xmutil unloadapp` o `sudo fpgautil -R`, y si no se limpia, reiniciar.

### Paso 10 — Enganchar los nodos UIO

```bash
sudo sh ~/uio_bind.sh
```

`uio_bind.sh` carga `uio_pdrv_genirq` (si es módulo) y, para cada dispositivo cuyo nodo tenga
`compatible = "generic-uio"`, le dice al kernel que use ese driver (`driver_override` + `bind`).
Sirve tanto si el driver es módulo como si está dentro del kernel, y no hace falta `of_id` ni
reconstruir nada. Debe listar **11** dispositivos UIO:

```
/sys/class/uio/uio0: mcdma
/sys/class/uio/uio1: ramp_gpio
/sys/class/uio/uio2: ovf_gpio
/sys/class/uio/uio3: s2mm_ch1
...
/sys/class/uio/uio10: s2mm_ch8
```

(los números pueden variar: el programa los busca por nombre). Y las interrupciones:

```bash
grep s2mm /proc/interrupts
```

8 líneas `GIC-0 136 Level s2mm_ch1` … `143 ... s2mm_ch8`, contadores en 0.

Alternativa sin el script, si `uio_pdrv_genirq` es módulo: `sudo rmmod uio_pdrv_genirq; sudo
modprobe uio_pdrv_genirq of_id=generic-uio` **antes** de cargar el overlay.

### Paso 11 — Compilar

```bash
cd ~/sw
touch *
make
```

`touch` evita el aviso de *clock skew* si la placa no tiene la hora bien. Debe compilar sin
warnings (`gcc` de la imagen, `-lxrt_coreutil`).

---

## 10.5 Etapa 1: una rampa (`ramp_test`)

```bash
sudo ./ramp_test
```

Rampa 1 a P = 100 (1 µs por muestra), 8 paquetes de 2 KB en 8 descriptores del canal 1, por
polling. Revisa **todas** las muestras.

Salida esperada (predicción: es la que dio este mismo programa, con 4 canales, en placas Zynq-7000):

```
=== KR260 stage 1: PL ramp -> S2MM ch1, C in Linux user space ===
mcdma: /dev/uioN, 65536 bytes of registers
ramp_gpio: /dev/uioN, 65536 bytes of registers
DMA memory (CMA through XRT): phys 0x00XXXXXXXX, 4194304 bytes, uncached
after reset:
S2MM: CCR 0x00010100  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010100  SR 0x00010101
ch1: 8 BDs at 0x..., buffers at 0x...
  BD 0: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 0 | 0x10000000 .. 0x100001FF
  ...
  BD 7: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 7 | 0x10000E00 .. 0x10000FFF
ch1: 8/8 packets in ~4100 us (ramp alone 4096 us), bad 0, TUSER wrong 0, wrong channel 0, first sample 0, gaps 0, ramp overflow 0, dropped after the last BD 1
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000  dropped (total) 1
ch1: CR 0x00010101  SR 0x00010131
PASS
```

- `STATUS 0x8C000800`: `Cmplt` (bit 31), `SOF`+`EOF` (27, 26), 0x800 = 2048 bytes.
- `0x1000_0000 .. 0x1000_01FF`: canal 1 en `[31:28]`, muestras 0..511; el BD 1 sigue en 512.
- `dropped ... 1`: tras el último BD la rampa termina el paquete en curso y el S2MM lo descarta
  (canal sin descriptores). `SR` bit 4 = *packet drop*.
- `CSR Halted` tras el reset y `Idle` al final; `CHEN 0x1`: el canal 1 viene habilitado de fábrica.

Si `phys` sale por encima de `0x1_0000_0000`, perfecto: es para eso el MCDMA de 64 bits.

---

## 10.6 Etapa 2: las 8 rampas en continuo (`stream8`)

```
sudo ./stream8 [periodo] [coalescing] [paquetes]        por defecto: 16 8 2000
```

- Un **anillo de 128 descriptores por canal** (128 × 2 KB). Cada paquete completo se revisa
  (status, `TID`/`TDEST`, saltos de `TUSER`, primera y última muestra) y su descriptor **vuelve al
  DMA al instante** (se borra `STATUS` y se mueve `TAILDESC` a él).
- **`coalescing` > 0: interrupciones.** El programa duerme en `poll()` sobre los 8 `/dev/uioN`.
  Al despertar, por cada canal listo: `read()`, **borra `SR` antes de recorrer el anillo** (si no,
  un paquete que llega mientras tanto se quedaría sin aviso), recorre el anillo y escribe 1 en
  `/dev/uioN` para rehabilitar la interrupción (el kernel la deshabilita en cada una porque es por
  nivel).
- **`coalescing` = 0: polling** (un núcleo al 100 %), para comparar.
- Mide la **CPU del proceso** durante la corrida y cuántas veces durmió.

### Prueba 1 — por defecto (P = 16, coalescing 8)

```bash
grep s2mm /proc/interrupts
sudo ./stream8
grep s2mm /proc/interrupts
```

Predicción: **8 × 2000/2000**, bad 0, TUSER jumps 0, gaps 0, `last sample 1023999`, overflow 0,
dropped 0, PASS. Rampas solas **163 840 µs**; todas terminan unas decenas de µs después. **250
interrupciones por canal** (`/proc/interrupts` +250 en cada una), hasta 9–10 paquetes por
interrupción. 200 MB/s. CPU: en una Zynq-7000 (Cortex-A9 a 650 MHz) con 4 canales y el mismo
coalescing fue 27,5 %; aquí hay el doble de canales pero a la mitad de ritmo cada uno, en un Cortex-A53 a
1,3 GHz: espero **menos del 20 %**, sin mucha confianza. Al final, `CR 0x000801A1` en los 8
canales y `SR` con `IOC` (bit 5) en 0.

### Prueba 2 — polling y otros coalescing

```bash
sudo ./stream8 16 0
sudo ./stream8 16 1
sudo ./stream8 16 40
```

- `0`: CPU ~100 %, mismo resultado.
- `1`: una interrupción por paquete (8000 en 164 ms = una cada ~20 µs). En una Zynq-7000 el
  proceso no llegó a dormirse y fue peor que el polling; aquí, con un procesador más rápido, puede que sí
  duerma. Nunca se pierde nada: cada recorrido recoge todo lo completado.
- `40`: 50 interrupciones por canal, la menor CPU, más latencia.

### Prueba 3 — subir el caudal hasta ver pérdidas

```bash
sudo ./stream8 12
sudo ./stream8 10
sudo ./stream8 8
```

267, 320 y 400 MB/s. El límite está en el stream del S2MM (32 bits a 100 MHz = 400 MB/s, menos lo
que se va en el arbitraje y en escribir descriptores): P = 8 **debe fallar** con `gaps` (muestras
perdidas dentro de los paquetes; `ramp overflow` 255) y **0 descartados** si el PS re-arma a
tiempo. Dónde está exactamente el límite en la KR260 es justo lo que mide esta prueba.

Leer un FAIL:

| Síntoma | Qué significa |
|---|---|
| `gaps` > 0, `ramp overflow` > 0, `TUSER jumps` 0 | el S2MM no da abasto: la rampa pierde muestras (ancho de banda) |
| `TUSER jumps` > 0, `dropped` > 0 | paquetes enteros descartados: el PS no re-armó a tiempo (anillo vacío) |
| `bad` > 0 | status de error o sideband/canal equivocado: revisar el switch (`TDEST`) y el MCDMA |
| `timeout: no interrupt in 1 s` | no llegan interrupciones: `/proc/interrupts`, `uio_bind.sh`, números SPI del overlay |

---

## 10.7 Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `no UIO device named mcdma` | overlay sin aplicar o nodos sin driver | paso 9 (`dmesg`), paso 10 (`uio_bind.sh`) |
| `xrtDeviceOpen(0) failed` | no hay `/dev/dri`: `zocl` no se cargó | `sudo modprobe zocl`, `dmesg` |
| `xrtBOAlloc(...) failed` | sin memoria CMA o `zocl` raro | `grep -i cma /proc/meminfo`; cerrar otras apps de XRT |
| `MCDMA reset did not finish` / el programa se cuelga al leer | PL sin programar o sin reloj | `fpga0/state`, que `clocking0` esté en `/proc/device-tree/axi/` |
| `Failed to apply Overlay`, `dmesg`: `changing value of ...` | el overlay redefine una propiedad existente | quitarla del `.dtsi` |
| `dmesg`: `Reference to non-existent node or label` | una etiqueta no existe en esta imagen | paso 7: buscar el nombre real en `__symbols__` |
| `Region already has overlay applied` | quedó otra app o un intento fallido | `xmutil unloadapp` / `fpgautil -R`; si no, reiniciar |
| datos correctos pero `phys` raro y fallos de bus (`ERR` ≠ 0) | ancho de HP0 distinto | revisar `afi0` contra el `pl.dtsi` de PetaLinux |
| todo el tráfico al canal 1, o solo llega el canal 1 | switch con `TDEST` 0..0 o arbitraje por palabra | comprobación Tcl del paso 2 |

---

## 10.8 Qué está probado y qué no

**Probado (en el PC, sin KR260):**

- El block design completo (`kria_bd.tcl` del base + `kr260_mcdma8_add.tcl`): valida, implementa y
  genera bitstream y XSA sin errores; timing cumplido con margen (tabla del paso 3). Lo construí con
  `build.tcl` del repo tal cual, en batch (`DONE`, `out/` con `.bit`, XSA y reportes).
- El flujo con Hog de §10.2, en una copia aparte del repo: `./hog.sh CREATE kr260_mcdma8` crea el
  proyecto con la placa y la conexión al carrier; el BD creado en `BD/kria_bd` + `kria_bd.tcl` +
  `kr260_mcdma8_add.tcl` (por Tcl, igual que en la GUI) da el switch bien configurado, y git solo
  ve el `.bd` y el wrapper. **No** llegué a construir el bitstream con Hog (ni en la GUI ni con
  `WORKFLOW`): el resultado de referencia es el de `build.tcl`, que hace el mismo diseño.
- `bootgen -arch zynqmp -process_bitstream bin` sobre ese bitstream.
- El código C compila y enlaza **sin warnings** para ARM64 (`aarch64-linux-gnu-gcc` de Vitis
  2022.2, `-O0` y `-O2`, `-Wall -Wextra`) contra cabeceras de XRT mínimas con las mismas
  firmas; no contra el XRT real de la imagen.
- La lógica de los programas ya pasó en una PYNQ-Z1 (Zynq-7000) con PetaLinux 2022.2, con 4
  canales: mismo re-armado, mismo manejo de UIO. Lo nuevo es: 8 canales, punteros de
  64 bits (`CURDESC`/`TAILDESC` y los campos MSB del descriptor), registros por UIO (`map0`) en
  lugar de `/dev/mem`, y memoria de XRT en ZynqMP.

**No probado (nada ha corrido en una KR260):**

- El overlay: no está compilado con `dtc` (no hay `dtc` en este PC). Puntos dudosos: los nombres de
  las etiquetas en el árbol de esta imagen (paso 7), los valores de `afi0` y las líneas de reset.
- `xmutil loadapp` con este `shell.json`, y `uio_bind.sh`.
- Que `xrtBOAlloc` sin `xclbin` funcione en el XRT de esta imagen (en la PYNQ-Z1, con XRT 2.14, sí).
- Los programas en la placa: las salidas de las etapas 1 y 2 son **predicciones**.


## Checklist

- [ ] Paso 1: `./hog.sh CREATE kr260_mcdma8`, proyecto abierto en la GUI.
- [ ] Paso 2: `kria_bd` en `BD/`, base + 8 rampas, switch comprobado, validado, wrapper.
- [ ] Paso 3: listas de Hog, commit, bitstream sin `-dirty`, WNS positivo, `out/` con `.bit` y XSA.
- [ ] Paso 4–6: `kr260_mcdma8.bit.bin` y `kr260_mcdma8.dtbo`.
- [ ] Paso 7: reconocimiento (etiquetas, UIO, XRT, `xmutil listapps`).
- [ ] Paso 9–10: overlay aplicado, 11 dispositivos UIO, 8 interrupciones en `/proc/interrupts`.
- [ ] Etapa 1: `ramp_test` PASS.
- [ ] Etapa 2: `stream8` PASS con P = 16; CPU con coalescing 0 / 1 / 8 / 40.
- [ ] Prueba 3: periodo mínimo sin pérdidas en la KR260.
