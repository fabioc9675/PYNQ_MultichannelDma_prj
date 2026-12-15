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
| SD | Una imagen **PetaLinux 2022.2 para K26/KR260** que tenga: FPGA Manager (`fpgautil`, y `xmutil`/`dfx-mgr` si quieres la opción A del paso 9), `gcc` y `make`, **XRT** (`xrt`, `xrt-dev`) con el driver **`zocl`**, el driver **UIO** (`uio_pdrv_genirq`) y una **CMA** grande (`cma=` en la línea de arranque). La imagen `Kria_Petalinux_OS` cumple todo (`cma=900M`): **no hace falta reconstruir PetaLinux**. El paso 4 comprueba tu imagen |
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
| `axi_mcdma_0` | **`0x8001_0000`** | 64K | `mcdma` |
| `ovf_gpio`: entrada overflow 5..8 | **`0x8002_0000`** | 64K | `ovf_gpio` |
| `ramp_gpio`: ch1 salida `ctrl`, ch2 entrada overflow 1..4 | **`0x8003_0000`** | 64K | `ramp_gpio` |
| `uf_leds` (base; el diseño base la pone en `0x800A_0000`) | `0x8004_0000` | 64K | — |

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

- **Vivado 2022.2** (y Vitis 2022.2 para `bootgen`, paso 5). Los archivos de placa de la KR260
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

Lo que sigue va en dos vueltas: **primero se añaden y configuran todos los bloques** (c), sin
conectar nada; **después se conecta todo** (d), cuando ya existen todos los pines. Así nunca tienes
que volver atrás a buscar un bloque que aún no está.

Cómo se hace cada cosa en la GUI:

- **Añadir un IP**: botón **`+`** (*Add IP*) del lienzo, escribe el nombre y doble clic.
- **Añadir la rampa** (es VHDL, no un IP): clic derecho en el lienzo → **Add Module...** →
  `axis_ramp`.
- **Renombrar**: selecciona el bloque y, en **Block Properties** (abajo a la izquierda), cambia
  **Name**. Usa **exactamente** los nombres de esta guía: los comandos de comprobación, el overlay y
  los programas los buscan por nombre.
- **Configurar**: doble clic en el bloque (*Re-customize IP*).
- **Copiar un bloque ya configurado**: selecciónalo, Ctrl+C, Ctrl+V (la copia sale con la misma
  configuración y un nombre terminado en `_1`, `_2`...: renómbrala).
- **Conectar**: arrastra de un pin a otro. Las **interfaces** (un pin con `+`, como `S_AXIS` o
  `M_AXI_S2MM`) se conectan de interfaz a interfaz: una sola línea lleva todas sus señales. Para ver
  los pines sueltos de una interfaz (por ejemplo `gpio_io_o` dentro de `GPIO`), despliégala con su
  `+`.
- **No uses *Run Connection Automation* ni *Run Block Automation***: elige el reloj `clk_out2`
  (200 MHz) y crea bloques que no queremos (al final de d se explica por qué).

**c. Añadir y configurar los bloques** (sin conectar nada todavía)

Al terminar este paso tendrás estos bloques nuevos, sueltos en el lienzo:

| Bloque (Name) | Qué es | Cuántos |
|---|---|---|
| `axis_ramp_0` … `axis_ramp_7` | Add Module → `axis_ramp` | 8 |
| `axis_data_fifo_0` … `axis_data_fifo_7` | IP **AXI4-Stream Data FIFO** | 8 |
| `axis_switch_0` | IP **AXI4-Stream Switch** | 1 |
| `axi_mcdma_0` | IP **AXI MCDMA** | 1 |
| `axi_mem_intercon` | IP **AXI Interconnect** (uno nuevo) | 1 |
| `ramp_gpio` | IP **AXI GPIO** | 1 |
| `ovf_gpio` | IP **AXI GPIO** | 1 |
| `concat_ovf_lo`, `concat_ovf_hi` | IP **Concat** | 2 |
| `concat_mcdma_irq` | IP **Concat** | 1 |

y dos bloques del diseño base cambiados: `zynq_ultra_ps_e_0` y `ps8_0_axi_periph`.

---

**c.1 — `zynq_ultra_ps_e_0`** (ya existe; doble clic → *PS-PL Configuration*)

| Opción | Valor |
|---|---|
| **PS-PL Interfaces → Slave Interface → AXI HP → AXI HP0 FPD** | activado (ancho 128 por defecto) |
| **General → Interrupts → PL to PS → IRQ1[0-7]** | 1 |
| General → Interrupts → PL to PS → IRQ0[0-7] | **no lo toques** (ya está en 1: es del `axi_intc_0` del diseño base) |

Aparecen tres pines nuevos: `S_AXI_HP0_FPD`, `saxihp0_fpd_aclk` y `pl_ps_irq1[7:0]`.

---

**c.2 — `ps8_0_axi_periph`** (ya existe; es un AXI Interconnect; doble clic)

| Opción | Valor |
|---|---|
| **Number of Master Interfaces** | 2 → **5** |

Aparecen `M02_AXI`, `M03_AXI`, `M04_AXI` con sus `ACLK`/`ARESETN`. `M00` (al `axi_intc_0`) y `M01`
(a los LEDs) ya están conectados: no los toques.

---

**c.3 — `axi_mcdma_0`** (IP **AXI MCDMA**)

| Opción en la GUI | Valor | (parámetro) |
|---|---|---|
| Habilitar el canal de lectura (MM2S, *Read Channel*) | **desactivado** | `c_include_mm2s` = 0 |
| Canal de escritura (S2MM, *Write Channel*), número de canales | **8** | `c_num_s2mm_channels` = 8 |
| *Width of Buffer Length Register* | **23** | `c_sg_length_width` = 23 |
| *Address Width* | **64** | `c_addr_width` = 64 |
| lo demás | por defecto | |

---

**c.4 — `axi_mem_intercon`** (IP **AXI Interconnect**, uno **nuevo**: lleva las escrituras del
MCDMA a la DDR)

| Opción | Valor |
|---|---|
| **Number of Slave Interfaces** | **2** |
| **Number of Master Interfaces** | **1** |

---

**c.5 — `ramp_gpio`** (IP **AXI GPIO**): el control de las rampas y los contadores de pérdidas de
las rampas 1..4.

Pestaña *Board*: deja **Custom** en los dos canales (no uses una interfaz de la placa).
Pestaña *IP Configuration*:

| Opción | Valor |
|---|---|
| GPIO: **All Outputs** | activado |
| GPIO: **GPIO Width** | 32 |
| GPIO: **Default Output Value** | `0x00000000` (rampas paradas al arrancar) |
| **Enable Dual Channel** | activado |
| GPIO 2: **All Inputs** | activado |
| GPIO 2: **GPIO Width** | 32 |

---

**c.6 — `ovf_gpio`** (IP **AXI GPIO**): los contadores de pérdidas de las rampas 5..8.

Pestaña *Board*: **Custom**. Pestaña *IP Configuration*:

| Opción | Valor |
|---|---|
| GPIO: **All Inputs** | activado |
| GPIO: **GPIO Width** | 32 |
| **Enable Dual Channel** | desactivado |

---

**c.7 — `concat_ovf_lo`, `concat_ovf_hi` y `concat_mcdma_irq`** (tres IP **Concat**)

| Bloque | **Number of Ports** | **In0 Width** … **In(N−1) Width** | `dout` |
|---|---|---|---|
| `concat_ovf_lo` | **4** | **8** cada una (In0, In1, In2, In3) | 32 bits |
| `concat_ovf_hi` | **4** | **8** cada una (In0, In1, In2, In3) | 32 bits |
| `concat_mcdma_irq` | **8** | 1 cada una (por defecto) | 8 bits |

---

**c.8 — `axis_ramp_0` … `axis_ramp_7`** (8 × **Add Module** → `axis_ramp`)

Añade una, pon su `CHANNEL` (doble clic), cópiala 7 veces y cambia nombre y `CHANNEL` en cada copia.
**PKT_WORDS** se queda en 512.

| Bloque | **CHANNEL** |
|---|---|
| `axis_ramp_0` | **1** |
| `axis_ramp_1` | **2** |
| `axis_ramp_2` | **3** |
| `axis_ramp_3` | **4** |
| `axis_ramp_4` | **5** |
| `axis_ramp_5` | **6** |
| `axis_ramp_6` | **7** |
| `axis_ramp_7` | **8** |

`CHANNEL` es lo que pone el número de canal en los datos, `TDEST` = `CHANNEL − 1` (el canal del
MCDMA) y el bit de *enable* de `ctrl`. Si dos rampas tienen el mismo `CHANNEL`, sus paquetes acaban
en el mismo canal y el otro no recibe nada.

---

**c.9 — `axis_data_fifo_0` … `axis_data_fifo_7`** (8 × IP **AXI4-Stream Data FIFO**)

Configura una y cópiala 7 veces (renombra las copias):

| Opción | Valor |
|---|---|
| **FIFO depth** | **2048** |
| **Enable packet mode** | **Yes** (`FIFO_MODE` = 2) |
| lo demás | por defecto (los anchos de `TDATA`, `TID`, `TDEST`, `TUSER` y `TLAST` se heredan de la rampa al conectarla) |

El **modo paquete** es imprescindible: la FIFO solo entrega un paquete cuando lo tiene completo.
Sin él, una rampa lenta ocuparía el switch durante todo su paquete y las demás se desbordarían.

---

**c.10 — `axis_switch_0`** (IP **AXI4-Stream Switch**)

| Opción | Valor |
|---|---|
| **Number of slave interfaces** | **8** |
| **Number of master interfaces** | **1** |

El resto (arbitraje y `TDEST`) se configura en **f**, cuando ya está conectado: hasta entonces la
GUI no ofrece "arbitrar en `TLAST`" porque no sabe que hay `TLAST`.

---

**d. Conectar** (todos los bloques ya existen)

Todo lo nuevo va al reloj **`clk_wiz_0/clk_out1`** (100 MHz) y a su reset
**`proc_sys_reset_1/peripheral_aresetn`**; **nunca** a `clk_out2` (200 MHz) ni a
`proc_sys_reset_2`. Los dos ya existen en el diseño base.

**d.1 — Relojes.** Todos estos pines a **`clk_wiz_0/clk_out1`**:

| Bloque | Pines de reloj |
|---|---|
| `zynq_ultra_ps_e_0` | `saxihp0_fpd_aclk` |
| `ps8_0_axi_periph` | `M02_ACLK`, `M03_ACLK`, `M04_ACLK` |
| `axi_mcdma_0` | `s_axi_lite_aclk`, `s_axi_aclk` |
| `axi_mem_intercon` | `ACLK`, `S00_ACLK`, `S01_ACLK`, `M00_ACLK` |
| `ramp_gpio` | `s_axi_aclk` |
| `ovf_gpio` | `s_axi_aclk` |
| `axis_ramp_0` … `axis_ramp_7` | `aclk` (las 8) |
| `axis_data_fifo_0` … `axis_data_fifo_7` | `s_axis_aclk` (las 8) |
| `axis_switch_0` | `aclk` |

En `ps8_0_axi_periph`, `ACLK`, `S00_ACLK`, `M00_ACLK` y `M01_ACLK` **se quedan como están**
(`clk_wiz_0/clk_out2`).

> **Nota: un interconnect con dos relojes.** Es normal que el `ps8_0_axi_periph` quede con pines
> en `clk_out2` (200 MHz) y otros en `clk_out1` (100 MHz). Un AXI Interconnect tiene **un reloj por
> puerto**: cada `Mxx_ACLK` debe ser el reloj del bloque conectado a ese `Mxx_AXI`, y `S00_ACLK` el
> de quien le habla (el PS). `M00` (`axi_intc_0`) y `M01` (LEDs) son del diseño base y siguen a
> 200 MHz; `M02`, `M03` y `M04` van al MCDMA y a los GPIO, que son nuevos y corren a 100 MHz, así que
> esos tres puertos van a `clk_out1`. Al ver relojes distintos, Vivado mete un conversor de reloj
> dentro del interconnect en esos puertos: no hay que añadir nada. Lo mismo con los resets en d.2:
> cada `Mxx_ARESETN` con el reset de su reloj.

**d.2 — Resets.** Todos estos pines a **`proc_sys_reset_1/peripheral_aresetn`**:

| Bloque | Pines de reset |
|---|---|
| `ps8_0_axi_periph` | `M02_ARESETN`, `M03_ARESETN`, `M04_ARESETN` |
| `axi_mcdma_0` | `axi_resetn` |
| `axi_mem_intercon` | `ARESETN`, `S00_ARESETN`, `S01_ARESETN`, `M00_ARESETN` |
| `ramp_gpio` | `s_axi_aresetn` |
| `ovf_gpio` | `s_axi_aresetn` |
| `axis_ramp_0` … `axis_ramp_7` | `aresetn` (las 8) |
| `axis_data_fifo_0` … `axis_data_fifo_7` | `s_axis_aresetn` (las 8) |
| `axis_switch_0` | `aresetn` |

En `ps8_0_axi_periph`, `ARESETN`, `S00_ARESETN`, `M00_ARESETN` y `M01_ARESETN` **se quedan** en
`proc_sys_reset_2`.

**d.3 — Registros (AXI-Lite, desde el PS).**

| Desde | → A |
|---|---|
| `ps8_0_axi_periph/M02_AXI` | `axi_mcdma_0/S_AXI_LITE` |
| `ps8_0_axi_periph/M03_AXI` | `ramp_gpio/S_AXI` |
| `ps8_0_axi_periph/M04_AXI` | `ovf_gpio/S_AXI` |

El interconnect cruza de `clk_out2` (200 MHz) a `clk_out1` (100 MHz) en cada uno de estos puertos.

**d.4 — Datos: rampa → FIFO → switch.**

| Rampa: `m_axis` → | FIFO: `S_AXIS` | FIFO: `M_AXIS` → | Switch |
|---|---|---|---|
| `axis_ramp_0/m_axis` | `axis_data_fifo_0/S_AXIS` | `axis_data_fifo_0/M_AXIS` | `axis_switch_0/S00_AXIS` |
| `axis_ramp_1/m_axis` | `axis_data_fifo_1/S_AXIS` | `axis_data_fifo_1/M_AXIS` | `axis_switch_0/S01_AXIS` |
| `axis_ramp_2/m_axis` | `axis_data_fifo_2/S_AXIS` | `axis_data_fifo_2/M_AXIS` | `axis_switch_0/S02_AXIS` |
| `axis_ramp_3/m_axis` | `axis_data_fifo_3/S_AXIS` | `axis_data_fifo_3/M_AXIS` | `axis_switch_0/S03_AXIS` |
| `axis_ramp_4/m_axis` | `axis_data_fifo_4/S_AXIS` | `axis_data_fifo_4/M_AXIS` | `axis_switch_0/S04_AXIS` |
| `axis_ramp_5/m_axis` | `axis_data_fifo_5/S_AXIS` | `axis_data_fifo_5/M_AXIS` | `axis_switch_0/S05_AXIS` |
| `axis_ramp_6/m_axis` | `axis_data_fifo_6/S_AXIS` | `axis_data_fifo_6/M_AXIS` | `axis_switch_0/S06_AXIS` |
| `axis_ramp_7/m_axis` | `axis_data_fifo_7/S_AXIS` | `axis_data_fifo_7/M_AXIS` | `axis_switch_0/S07_AXIS` |

**d.5 — Datos: switch → MCDMA → DDR.**

| Desde | → A |
|---|---|
| `axis_switch_0/M00_AXIS` | `axi_mcdma_0/S_AXIS_S2MM` |
| `axi_mcdma_0/M_AXI_S2MM` (los datos) | `axi_mem_intercon/S00_AXI` |
| `axi_mcdma_0/M_AXI_SG` (los descriptores) | `axi_mem_intercon/S01_AXI` |
| `axi_mem_intercon/M00_AXI` | `zynq_ultra_ps_e_0/S_AXI_HP0_FPD` |

**d.6 — Control de las rampas y contadores de pérdidas.**

`ramp_gpio/gpio_io_o[31:0]` (despliega `GPIO`) va al pin `ctrl[31:0]` de **las 8 rampas**: un solo
cable que llega a los 8 pines.

Los contadores `overflow[7:0]` van a los concats. En un Concat, **`In0` va a los bits más bajos**
de `dout`: `In0` → `[7:0]`, `In1` → `[15:8]`, `In2` → `[23:16]`, `In3` → `[31:24]`. El programa en
C lee el contador del canal *n* en el byte `(n − 1) mod 4`: del `ramp_gpio` (su canal 2) para los
canales 1..4, del `ovf_gpio` para 5..8. Por eso el orden importa:

| `overflow` de | Canal | → Entrada | Bits de `dout` |
|---|---|---|---|
| `axis_ramp_0/overflow` | 1 | `concat_ovf_lo/In0` | `[7:0]` |
| `axis_ramp_1/overflow` | 2 | `concat_ovf_lo/In1` | `[15:8]` |
| `axis_ramp_2/overflow` | 3 | `concat_ovf_lo/In2` | `[23:16]` |
| `axis_ramp_3/overflow` | 4 | `concat_ovf_lo/In3` | `[31:24]` |
| `axis_ramp_4/overflow` | 5 | `concat_ovf_hi/In0` | `[7:0]` |
| `axis_ramp_5/overflow` | 6 | `concat_ovf_hi/In1` | `[15:8]` |
| `axis_ramp_6/overflow` | 7 | `concat_ovf_hi/In2` | `[23:16]` |
| `axis_ramp_7/overflow` | 8 | `concat_ovf_hi/In3` | `[31:24]` |

| Desde | → A |
|---|---|
| `ramp_gpio/gpio_io_o[31:0]` (despliega `GPIO`) | `ctrl[31:0]` de `axis_ramp_0` … `axis_ramp_7` (las 8, el mismo cable) |
| `concat_ovf_lo/dout[31:0]` | `ramp_gpio/gpio2_io_i[31:0]` (despliega `GPIO2`) |
| `concat_ovf_hi/dout[31:0]` | `ovf_gpio/gpio_io_i[31:0]` (despliega `GPIO`) |

**d.7 — Interrupciones.**

| Desde | → A | Bit de `pl_ps_irq1` | Interrupción del GIC |
|---|---|---|---|
| `axi_mcdma_0/s2mm_ch1_introut` | `concat_mcdma_irq/In0` | 0 | 136 |
| `axi_mcdma_0/s2mm_ch2_introut` | `concat_mcdma_irq/In1` | 1 | 137 |
| `axi_mcdma_0/s2mm_ch3_introut` | `concat_mcdma_irq/In2` | 2 | 138 |
| `axi_mcdma_0/s2mm_ch4_introut` | `concat_mcdma_irq/In3` | 3 | 139 |
| `axi_mcdma_0/s2mm_ch5_introut` | `concat_mcdma_irq/In4` | 4 | 140 |
| `axi_mcdma_0/s2mm_ch6_introut` | `concat_mcdma_irq/In5` | 5 | 141 |
| `axi_mcdma_0/s2mm_ch7_introut` | `concat_mcdma_irq/In6` | 6 | 142 |
| `axi_mcdma_0/s2mm_ch8_introut` | `concat_mcdma_irq/In7` | 7 | 143 |
| `concat_mcdma_irq/dout[7:0]` | `zynq_ultra_ps_e_0/pl_ps_irq1[7:0]` | | |

El orden importa: el overlay de Linux asigna la interrupción 136 al canal 1, la 137 al 2, etc.

**Por qué no *Connection Automation*.** Al conectar un `S_AXI_LITE`/`S_AXI` nuevo al
`ps8_0_axi_periph`, la automatización propone el reloj de **ese interconnect, `clk_out2`**
(200 MHz), y a veces crea un reset nuevo (`rst_clk_wiz_0_100M` o parecido) o un SmartConnect. Si la
usaste: borra lo que haya creado de más, usa `proc_sys_reset_1`, y corrige los relojes con d.1 y
d.2. La comprobación de g lo detecta.

**Dos relojes, a propósito.** Lo del diseño base (el `ps8_0_axi_periph`, el `axi_intc_0`, los
LEDs) va a **200 MHz** (`clk_out2`, con `proc_sys_reset_2`). **Todo lo nuevo va a `clk_out1`**
(100 MHz): el periodo de las rampas se cuenta en ciclos de 100 MHz (P = 100 → 1 µs) y los programas
en C calculan los tiempos con ese reloj. No hay que sincronizar nada a mano: el `ps8_0_axi_periph`
cruza de reloj en cada puerto y el puerto HP0 acepta el reloj que le des en `saxihp0_fpd_aclk`. La
regla: **cada reloj con su reset**; un bloque en `clk_out1` con `proc_sys_reset_2` (el reset de
`clk_out2`) es un error típico que *Validate* no siempre detecta.

---

**e. Direcciones** (pestaña **Address Editor**, junto a *Diagram*)

En *Network 0* (o bajo `zynq_ultra_ps_e_0 → Data`), pon a mano (**Master Base Address** y
**Range**):

| Bloque / interfaz | Dirección | Rango |
|---|---|---|
| `axi_intc_0/S_AXI` (base) | `0x8000_0000` (no la toques) | 64K |
| `axi_mcdma_0/S_AXI_LITE` | **`0x8001_0000`** (el editor puede mostrarla como `0x00_8001_0000`) | 64K |
| `ovf_gpio/S_AXI` | **`0x8002_0000`** | 64K |
| `ramp_gpio/S_AXI` | **`0x8003_0000`** | 64K |
| `uf_leds/S_AXI` (base) | **`0x8004_0000`** (el diseño base la deja en `0x800A_0000`: cámbiala) | 64K |

Es el mapa del `kria_bd.bd` del repo, el mismo que sale si haces *Unassign All* y luego *Assign
All*. Luego botón **Assign All** (o clic derecho → *Assign All*): asigna lo que falta, que son los
espacios del MCDMA (`axi_mcdma_0/Data_SG` y `Data_S2MM`) hacia la DDR por HP0 (`HP0_DDR_LOW` y
`HP0_DDR_HIGH`). **Nada** debe quedar en *Unassigned*.

Las direcciones del MCDMA y de los dos GPIO están escritas en el overlay de Linux (paso 6): si
cambias alguna, cámbiala también allí. La comprobación de g las imprime.

---

**f. El switch, al final** (ahora que todo está conectado)

1. *Validate Design* (F6) una vez, para que el switch sepa que su entrada lleva `TLAST`.
2. Doble clic en `axis_switch_0`:
   - **Arbitrate on TLAST** = **Yes**. Aplica (OK) y vuelve a abrirlo: solo entonces aparece bien
     la siguiente opción.
   - **Arbitrate on maximum number of transfers** = **0** (desactivado).
   - En la parte de *routing/decode*: **M00 High TDEST** = **`0x7`** (*Base TDEST* se queda en
     `0x0`).

Por qué:

- Por defecto el switch **re-arbitra en cada palabra**: entre palabra y palabra pierde un ciclo, y
  el caudal cae a la mitad. Con *Arbitrate on TLAST* entrega paquetes enteros.
- Por defecto `M00` solo acepta **`TDEST` = 0**. Los paquetes de los canales 2..8 llevan
  `TDEST` 1..7, así que el switch los **descarta en silencio**. Con *High TDEST* = 7 los acepta
  todos.

Ninguno de los dos da error en Vivado: solo se nota en la placa.

---

**g. Comprobación de todo** (consola Tcl)

Pega esto en la consola Tcl. Imprime la configuración de cada bloque nuevo y a qué está conectado
cada reloj, reset, `overflow`, `ctrl` e interrupción (para relojes y resets imprime el pin que los
**genera**, no el nombre de la red, que depende de cómo tiraste los cables):

```tcl
foreach {c ps} {axi_mcdma_0 {c_include_mm2s c_num_s2mm_channels c_sg_length_width c_addr_width} axis_switch_0 {NUM_SI NUM_MI ARB_ON_TLAST ARB_ON_MAX_XFERS M00_AXIS_HIGHTDEST} axis_data_fifo_0 {FIFO_DEPTH FIFO_MODE} ramp_gpio {C_ALL_OUTPUTS C_GPIO_WIDTH C_IS_DUAL C_ALL_INPUTS_2 C_GPIO2_WIDTH} ovf_gpio {C_ALL_INPUTS C_GPIO_WIDTH} concat_ovf_lo {NUM_PORTS IN0_WIDTH} concat_ovf_hi {NUM_PORTS IN0_WIDTH} concat_mcdma_irq {NUM_PORTS} axi_mem_intercon {NUM_SI NUM_MI} ps8_0_axi_periph {NUM_MI}} { set l {}; foreach p $ps { lappend l "$p=[get_property CONFIG.$p [get_bd_cells $c]]" }; puts "$c: $l" }
for {set n 0} {$n < 8} {incr n} { puts "axis_ramp_$n: CHANNEL=[get_property CONFIG.CHANNEL [get_bd_cells axis_ramp_$n]] overflow -> [get_bd_pins -quiet -of_objects [get_bd_nets -quiet -of_objects [get_bd_pins axis_ramp_$n/overflow]] -filter {DIR == I}]" }
for {set n 1} {$n <= 8} {incr n} { puts "s2mm_ch${n}_introut -> [get_bd_pins -quiet -of_objects [get_bd_nets -quiet -of_objects [get_bd_pins axi_mcdma_0/s2mm_ch${n}_introut]] -filter {DIR == I}]" }
foreach d {concat_ovf_lo/dout concat_ovf_hi/dout concat_mcdma_irq/dout ramp_gpio/gpio_io_o} { puts "$d -> [lsort [get_bd_pins -quiet -of_objects [get_bd_nets -quiet -of_objects [get_bd_pins $d]] -filter {DIR == I}]]" }
foreach c [get_bd_cells {axi_mcdma_0 ramp_gpio ovf_gpio axis_switch_0 axi_mem_intercon axis_ramp_* axis_data_fifo_*}] { foreach p [get_bd_pins -of_objects $c -filter {(TYPE == clk || TYPE == rst) && DIR == I}] { puts "[get_property NAME $c]/[get_property NAME $p] <- [get_bd_pins -quiet -of_objects [get_bd_nets -quiet -of_objects $p] -filter {DIR == O}]" } }
foreach p {zynq_ultra_ps_e_0/saxihp0_fpd_aclk ps8_0_axi_periph/M02_ACLK ps8_0_axi_periph/M03_ACLK ps8_0_axi_periph/M04_ACLK ps8_0_axi_periph/M02_ARESETN ps8_0_axi_periph/M03_ARESETN ps8_0_axi_periph/M04_ARESETN} { puts "$p <- [get_bd_pins -quiet -of_objects [get_bd_nets -quiet -of_objects [get_bd_pins $p]] -filter {DIR == O}]" }
foreach s [lsort [get_bd_addr_segs -of_objects [get_bd_addr_spaces zynq_ultra_ps_e_0/Data]]] { puts "[get_property NAME $s] [get_property OFFSET $s] [get_property RANGE $s]" }
```

Lo que debe salir:

```
axi_mcdma_0: c_include_mm2s=0 c_num_s2mm_channels=8 c_sg_length_width=23 c_addr_width=64
axis_switch_0: NUM_SI=8 NUM_MI=1 ARB_ON_TLAST=1 ARB_ON_MAX_XFERS=0 M00_AXIS_HIGHTDEST=0x00000007
axis_data_fifo_0: FIFO_DEPTH=2048 FIFO_MODE=2
ramp_gpio: C_ALL_OUTPUTS=1 C_GPIO_WIDTH=32 C_IS_DUAL=1 C_ALL_INPUTS_2=1 C_GPIO2_WIDTH=32
ovf_gpio: C_ALL_INPUTS=1 C_GPIO_WIDTH=32
concat_ovf_lo: NUM_PORTS=4 IN0_WIDTH=8
concat_ovf_hi: NUM_PORTS=4 IN0_WIDTH=8
concat_mcdma_irq: NUM_PORTS=8
axi_mem_intercon: NUM_SI=2 NUM_MI=1
ps8_0_axi_periph: NUM_MI=5
axis_ramp_0: CHANNEL=1 overflow -> /concat_ovf_lo/In0
...
axis_ramp_7: CHANNEL=8 overflow -> /concat_ovf_hi/In3
s2mm_ch1_introut -> /concat_mcdma_irq/In0
...
s2mm_ch8_introut -> /concat_mcdma_irq/In7
concat_ovf_lo/dout -> /ramp_gpio/gpio2_io_i
concat_ovf_hi/dout -> /ovf_gpio/gpio_io_i
concat_mcdma_irq/dout -> /zynq_ultra_ps_e_0/pl_ps_irq1
ramp_gpio/gpio_io_o -> /axis_ramp_0/ctrl /axis_ramp_1/ctrl ... /axis_ramp_7/ctrl
axi_mcdma_0/axi_resetn <- /proc_sys_reset_1/peripheral_aresetn
axi_mcdma_0/s_axi_aclk <- /clk_wiz_0/clk_out1
...
zynq_ultra_ps_e_0/saxihp0_fpd_aclk <- /clk_wiz_0/clk_out1
...
ps8_0_axi_periph/M04_ARESETN <- /proc_sys_reset_1/peripheral_aresetn
SEG_axi_intc_0_Reg 0x0080000000 0x0000010000
SEG_axi_mcdma_0_Reg 0x0080010000 0x0000010000
SEG_ovf_gpio_Reg 0x0080020000 0x0000010000
SEG_ramp_gpio_Reg 0x0080030000 0x0000010000
SEG_uf_leds_Reg 0x0080040000 0x0000010000
```

Todos los relojes `<- /clk_wiz_0/clk_out1` y todos los resets `<- /proc_sys_reset_1/peripheral_aresetn`
(ni `clk_out2` ni `proc_sys_reset_2`). Ninguna línea vacía después de `->` o `<-`.

**Si editas el BD más adelante, repite la comprobación.** Si re-customizas el switch, Vivado lo
devuelve a sus valores de fábrica sin avisar.

**Atajo: c, d, e y f con un script.** Si prefieres no hacerlo a mano (o para comparar), en la
consola Tcl, con el BD recién creado en b:

```tcl
source Kria/kr260_mcdma8/kr260_mcdma8_add.tcl
```

Hace exactamente c, d, e y f, y al final imprime `SWITCH: ...` con los tres valores del switch.

**h. Validar.** *Validate Design* (F6, o el botón del check): **sin errores**. Los *critical
warnings* de direcciones no asignadas se arreglan con *Address Editor → Assign All*.

**Síntesis global.** En *Sources*, clic derecho en `kria_bd` → **Generate Output Products...** →
*Synthesis Options*: **Global** → **Generate**. Así el bitstream sintetiza todo el diseño en un solo
run (`synth_1`) en lugar de un run por cada IP (unos 34): en un build desde cero, como el de
`-recreate`, es más rápido. Queda guardado **en el `.bd`** (`"synth_flow_mode": "None"`; con
*Out of context per IP* sería `"Hierarchical"`), así que viaja con git. A cambio, tras un cambio
pequeño en el BD se resintetiza todo.

**i. El wrapper.** En *Sources*, clic derecho en `kria_bd` → *Create HDL Wrapper* → **Let Vivado
manage wrapper and auto-update**. Se crea `BD/kria_bd/hdl/kria_bd_wrapper.vhd` y queda como *top*
(en negrita). *File → Save Block Design* (Ctrl+S).

### Paso 3 — Registrar el BD en Hog, commit y bitstream

**a. Las listas de Hog.** El BD y el wrapper ya existen en el proyecto de Vivado; ahora Hog tiene
que saberlo: sus listas (`Top/kr260_mcdma8/list/`) son las que usa para recrear el proyecto. Dos
formas, el resultado es el mismo.

*Con los botones de Hog* (barra de herramientas de Vivado, iconos con el logo de Hog; pasa el ratón
para ver el nombre):

1. **Recreate Hog list files** (`Hog_listFiles`): reescribe `ips.src` y `xil_defaultlib.src` a
   partir del proyecto. En la consola Tcl debe salir `Writing .../list/xil_defaultlib.src...` y
   `Writing .../list/ips.src...`. Los comentarios de esos dos archivos se pierden y aparece una
   línea `#Generated by Hog on ...`: es normal. `constraints.con` no cambia.
2. Opcional, **Check Hog list files and hog.conf** (`Hog_check`): debe decir `Design List Files
   matches project`. También saca **3 critical warnings de `hog.conf`** (`BOARD_CONNECTIONS`,
   `BOARD_PART`, `BOARD_PART_REPO_PATHS`): son **esperados**. La conexión con la placa portadora la
   pone `post-creation.tcl` al crear el proyecto (si se pusiera en `hog.conf`, Hog la borraría), y
   Vivado combina las dos placas en un nombre de `BOARD_PART` largo.
3. **No pulses *Recreate hog.conf*** (`Hog_conf`): escribiría esos tres valores en `hog.conf` y
   rompería la creación del proyecto. Si lo pulsaste, en Git Bash:
   `git checkout Top/kr260_mcdma8/hog.conf`.

Las listas quedan así (el orden de las líneas puede variar):

`Top/kr260_mcdma8/list/ips.src`:

```
#Generated by Hog on ...
BD/kria_bd/kria_bd.bd
```

`Top/kr260_mcdma8/list/xil_defaultlib.src`:

```
#Generated by Hog on ...
src/axis_ramp.vhd 93
BD/kria_bd/hdl/kria_bd_wrapper.vhd top=kria_bd_wrapper 93
```

*A mano*: edita los dos archivos (con cualquier editor; guárdalos con finales de línea **LF**) y
quita el `# ` del principio de las líneas del BD:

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
| Direcciones | MCDMA `0x8001_0000`, `ovf_gpio` `0x8002_0000`, `ramp_gpio` `0x8003_0000`, `uf_leds` `0x8004_0000` (64K); SG y S2MM ven `HP0_DDR_LOW` (2 GB en 0) y `HP0_DDR_HIGH` (32 GB en `0x8_0000_0000`) |
| Timing | **WNS +1.074 ns**, WHS +0.010 ns, 0 caminos fallando (con Hog y síntesis global: WNS +1.017, WHS +0.009, 8999 LUT, 12 641 FF) |
| Recursos | 8831 LUT (7,5 %), 12 655 FF (5,4 %), 2,5 BRAM, **8 URAM** (las 8 FIFO de 2048 van en UltraRAM), 0 DSP |
| PS en el XSA | HP0 (`SAXIGP2`) 128 bits, HPM0/1_FPD 128 (no usados), HPM0_LPD 32, `IRQ1` activado, `pl_clk0` 99,999 MHz |
| `bootgen -arch zynqmp` | `.bit` 3 693 069 B → `.bit.bin` 3 692 936 B |

## 10.3 Comprobar la imagen de la placa (mientras se construye)

Este paso no necesita el bitstream: solo lee la imagen de la SD y no cambia nada. Hazlo mientras
corre el build del paso 3; si a la imagen le falta algo, lo sabrás antes de preparar los archivos.
Arranca la KR260 con la SD y entra por la UART o por `ssh petalinux@<IP>`.

Usuario `petalinux`; `sudo` pide su contraseña. **Dónde quedan los archivos:** en la imagen
`Kria_Petalinux_OS` la línea de arranque dice `root=/dev/ram0`, pero eso es solo el initrd de
arranque: luego pasa a la SD, y `/` es **`/dev/sda2` (ext4)** y `/boot` es `/dev/sda1` (FAT). La
SD va por el lector USB de la KR260, por eso se llama `sda` y no `mmcblk`. Lo que copies a `/home`
queda al reiniciar. Si en tu imagen `/` no es una partición de la SD (`mount` no muestra `on /`
con un `/dev/...`), los archivos se pierden al reiniciar: guárdalos en `/boot`.

### Paso 4 — Reconocimiento (solo lectura)

```bash
uname -r
zcat /proc/config.gz | grep -E "CONFIG_UIO=|UIO_PDRV_GENIRQ|STRICT_DEVMEM|XILINX_DMA=|OF_OVERLAY|FPGA_MGR_ZYNQMP"
lsmod | grep -E "uio|zocl"
ls /proc/device-tree/__symbols__/ | grep -E "^(fpga_full|amba|zynqmp_clk|zynqmp_reset|gic)$"
which gcc make dtc fpgautil xmutil
ls /usr/include/xrt/xrt/xrt_bo.h /usr/include/uuid/uuid.h /usr/lib/libxrt_coreutil.so*
find /lib/modules/$(uname -r) -name "zocl*"
sudo xmutil listapps
cat /sys/class/fpga_manager/fpga0/state
ls /dev/dri /dev/uio* 2>&1
grep -i cma /proc/meminfo
cat /proc/cmdline
mount | grep " on / "; lsblk
```

Qué buscar:

- Las **5 etiquetas** (`fpga_full`, `amba`, `zynqmp_clk`, `zynqmp_reset`, `gic`): si falta
  alguna, el overlay no se aplica; búscala en `ls /proc/device-tree/__symbols__/` y cambia el
  nombre en el `.dtsi`.
- `UIO_PDRV_GENIRQ`: `=m` (módulo) o `=y` (dentro del kernel). Cualquiera sirve con
  `uio_bind.sh` (paso 10).
- `gcc`, `make`, los headers de XRT (`/usr/include/xrt/xrt/xrt_bo.h`: el programa los incluye como
  `<xrt/xrt_bo.h>` con `-I/usr/include/xrt`), `uuid.h` y `libxrt_coreutil.so`: para compilar en la
  placa.
- `zocl.ko`: el driver de XRT, como módulo. Es normal que **no** salga en `lsmod` ni haya
  `/dev/dri/renderD128` todavía: se carga solo cuando el overlay (paso 9) trae el nodo `zocl`. Un
  `/dev/dri/card0` que ya exista es el de la salida DisplayPort, no el de XRT.
- `/dev/uio0..3` que ya existan suelen ser monitores de rendimiento del árbol base (`cat
  /sys/class/uio/uio*/name` → `axi-pmon`). No molestan: el programa busca sus UIO por nombre.
- `xmutil listapps`: qué app está cargada en el PL (en la columna *Active*). Hay que descargarla
  antes de cargar la nuestra.
- `CmaTotal` grande (con `cma=900M`): la memoria DMA sale de ahí.
- `mount` y `lsblk`: qué partición es `/` (ver arriba: si es de la SD, lo de `/home` queda).
- `xmutil listapps` puede mostrar otras apps de pruebas anteriores en `/lib/firmware/xilinx/`; si
  no están activas, no estorban.

## 10.4 Los archivos para la placa (en el PC)

### Paso 5 — El bitstream para el FPGA Manager: `.bit.bin`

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
BOOTGEN=$(ls /c/Xilinx/Vitis/2022.2/bin/bootgen.bat /d/Xilinx/Vitis/2022.2/bin/bootgen.bat 2>/dev/null | head -1)
echo "$BOOTGEN"                   # debe mostrar la ruta de bootgen.bat
"$BOOTGEN" -image kr260_mcdma8.bif -arch zynqmp -process_bitstream bin -w on
ls -l kr260_mcdma8.bit kr260_mcdma8.bit.bin
```

(`BOOTGEN` busca Vitis en `C:\Xilinx` y en `D:\Xilinx`; si lo tienes en otro sitio, pon la ruta a mano. En Linux, `bootgen` sin `.bat`.) El `.bit.bin`
debe salir unos cientos de bytes más corto que el `.bit` (la cabecera). Se tiene que llamar
**`kr260_mcdma8.bit.bin`**: es el `firmware-name` del overlay.

### Paso 6 — El overlay: `kr260_mcdma8.dtsi`

Un *device tree overlay* le cuenta al kernel qué hay en el PL cuando se carga. El nuestro
([`kr260_mcdma8.dtsi`](../Kria/kr260_mcdma8/kr260_mcdma8.dtsi)) tiene, pegado a nodos del árbol
de la placa por sus **etiquetas**:

| Fragmento | Para qué |
|---|---|
| `&fpga_full`: `firmware-name`, `resets` | programar el PL con `/lib/firmware/kr260_mcdma8.bit.bin`; las 4 líneas de reset del PL (`zynqmp_reset` 116..119) |
| `&amba` → `afi0` (`xlnx,afi-fpga`) | ancho de los puertos AXI PS-PL: HP0 128 bits (`0`), HPM FPD 128 (`0xa00`), **HPM0_LPD 32** (`0x000`), como en el diseño |
| `&amba` → `clocking0` (`xlnx,fclk`) | `pl_clk0` = reloj **71** del `zynqmp_clk` a **100 MHz** (entrada del `clk_wiz_0`) |
| `&amba` → `zyxclmm_drm` (`xlnx,zocl`) | el driver de XRT: crea `/dev/dri/renderD128`, de donde el programa pide memoria DMA (CMA) |
| `&amba` → `mcdma@80010000`, `ovf_gpio@80020000`, `ramp_gpio@80030000` (`generic-uio`, con `reg`) | los registros, que el programa mapea con `mmap()` de `/dev/uioN` |
| `&amba` → `s2mm_ch1..8` (`generic-uio`, `interrupts = <0 104..111 4>`) | una interrupción por canal: `0` = SPI, `104` = 136 − 32, `4` = nivel alto |

- **No hay nodo con el `compatible` del MCDMA** (`xlnx,axi-mcdma-1.00.a`): el `xilinx_dma` del
  kernel lo tomaría y nos pelearíamos por los registros. Tampoco del GPIO. Todo va por UIO.
- Bajo `amba` en ZynqMP las direcciones tienen **2 celdas** (`#address-cells = <2>`), por eso
  `reg = <0x0 0x80010000 0x0 0x10000>`.
- **No redefinas `#address-cells`/`#size-cells` en `&fpga_full`**: un overlay no puede cambiar
  esas propiedades de un nodo existente y el kernel rechaza el overlay entero (`OF: overlay:
  ERROR: changing value of #address-cells is not allowed`).
- `afi0`: los valores son los que genera PetaLinux para un diseño con todo a 128 bits salvo
  HPM0_LPD a 32. Si importas este XSA en un proyecto PetaLinux, compáralo con el `afi0` del
  `pl.dtsi` que genera (`components/plnx_workspace/device-tree/device-tree/pl.dtsi`).

### Paso 7 — Copiar los archivos a la placa

Todo lo que necesita la placa, y de dónde sale:

| Archivo | Dónde está en el PC | Para qué |
|---|---|---|
| `kr260_mcdma8.bit.bin` | `Kria/kr260_mcdma8/out/` (lo hiciste en el paso 5) | el bitstream que carga el FPGA Manager |
| `kr260_mcdma8.dtsi` | `Kria/kr260_mcdma8/` (en el repo) | el overlay; se compila en la placa (paso 8) |
| `shell.json` | `Kria/kr260_mcdma8/` | solo para la opción A del paso 9 (`xmutil`) |
| `uio_bind.sh` | `Kria/kr260_mcdma8/` | engancha los nodos UIO (paso 10) |
| `sw/` (carpeta: `Makefile`, `mcdma8.c`, `mcdma8.h`, `ramp_test.c`, `stream8.c`) | `Kria/kr260_mcdma8/sw/` | los programas; se compilan en la placa (paso 11) |

Nada más: ni el `.bit`, ni el XSA, ni el `.bif`. Desde el PC, en **Git Bash**, en la raíz del
repo, con la IP de la placa (en la placa: `ip -4 addr`). **`-O`** porque algunas imágenes no traen
`sftp-server` y el `scp` moderno lo necesita. `scp` pide la contraseña de `petalinux`:

```bash
scp -O Kria/kr260_mcdma8/out/kr260_mcdma8.bit.bin Kria/kr260_mcdma8/kr260_mcdma8.dtsi Kria/kr260_mcdma8/shell.json Kria/kr260_mcdma8/uio_bind.sh petalinux@<IP>:~/
scp -O -r Kria/kr260_mcdma8/sw petalinux@<IP>:~/
```

Quedan en `/home/petalinux/` de la placa. Si `/` está en la SD, como en la imagen
`Kria_Petalinux_OS`, siguen ahí tras reiniciar (ver §10.3). Si cambias algo en el PC (por ejemplo
el `.dtsi`), vuelve a copiar solo ese archivo.

## 10.5 En la placa

Usuario `petalinux`, archivos que se borran al reiniciar: ver §10.3.

### Paso 8 — Compilar el overlay

En la placa (`dtc` viene en la imagen; el paso 4 lo comprobó). `dtc` no corre en Windows; si tu
imagen no lo trae, compílalo en cualquier PC con Linux (`sudo apt install device-tree-compiler`) y
copia el `.dtbo` resultante a la placa.

```bash
cd ~
dtc -@ -I dts -O dtb -o kr260_mcdma8.dtbo kr260_mcdma8.dtsi
ls -l kr260_mcdma8.bit.bin kr260_mcdma8.dtbo shell.json uio_bind.sh sw/
dtc -I dtb -O dts kr260_mcdma8.dtbo | grep -A2 "mcdma@\|gpio@"
```

`-@` genera `__fixups__` para resolver `&fpga_full`, `&amba`, `&zynqmp_clk`, `&zynqmp_reset` y
`&gic` contra el árbol de la placa al aplicarlo. La última línea descompila el `.dtbo` y debe
mostrar `mcdma@80010000`, `ovf_gpio@80020000` y `ramp_gpio@80030000` con sus `reg`.

`dtc` saca muchos *warnings*, todos esperados:

- `reg_format: ... invalid length (16 bytes) (#address-cells == 2, #size-cells == 1)` y
  `avoid_default_addr_size`: al compilar el overlay `dtc` no conoce el nodo `amba` de la placa y
  supone 2 celdas de dirección y **1** de tamaño. En ZynqMP `amba` usa **2 y 2**, que es lo que
  llevan nuestros `reg`; al aplicar el overlay el kernel usa las celdas reales. No se arregla
  poniendo `#size-cells` en el overlay: el kernel rechaza cambiar esas propiedades de un nodo
  existente. Compruébalo en la placa (deben salir `00 00 00 02` las dos veces):

  ```bash
  cat /proc/device-tree/__symbols__/amba; echo
  hexdump -C /proc/device-tree/axi/#address-cells /proc/device-tree/axi/#size-cells
  ```
- `Could not get phandle node`, `Invalid phandle`, `Missing interrupt-parent`: son las referencias a
  `zynqmp_clk`, `zynqmp_reset` y `gic`, que el kernel rellena al aplicar el overlay (`-@`).
- `Failed prerequisite ...`: consecuencia de los anteriores.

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

(los números pueden variar: el programa los busca por nombre). Si la imagen ya tenía UIO (por
ejemplo 4 `axi-pmon` en `Kria_Petalinux_OS`), salen también y los nuestros van detrás: 15 en
total. Y las interrupciones:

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

## 10.6 Etapa 1: una rampa (`ramp_test`)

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

## 10.7 Etapa 2: las 8 rampas en continuo (`stream8`)

```
sudo ./stream8 [periodo] [coalescing] [paquetes] [full]   por defecto: 16 8 2000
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
- De cada paquete lee **solo la primera y la última muestra** (leer la memoria sin caché es
  lento). Basta para ver cualquier muestra perdida (la última ≠ primera + 511), pero no una
  palabra corrupta en medio del paquete. Para eso está el modo **`full`** (prueba 4).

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

### Prueba 4 — revisar cada muestra (`full`)

```bash
sudo ./stream8 10 8 2000 full
sudo ./stream8 8 8 2000 full
```

Con `full` no hay anillo: cada canal tiene **un descriptor por paquete de la corrida** (2000 + 8
de margen para los paquetes que la rampa termina al pararla) y **no se re-arma nada**. Son
8 × 2008 × (2 KB + 64 B) ≈ 34 MB de la CMA. Durante la corrida se hace la misma revisión rápida de
siempre (mismo caudal, misma CPU); al terminar, se leen **las 1 024 000 muestras de cada canal**,
una por una:

- cada palabra debe llevar el canal en `[31:28]` y la muestra `[27:0]` debe subir de 1 en 1;
- un salto hacia arriba tras el cual la rampa sigue es un **agujero** (muestras perdidas): se
  cuentan las muestras, los agujeros, el mayor y dónde empieza el primero (palabra y paquete);
- una palabra con otro canal, que no sube, o tras la cual la rampa vuelve abajo es una palabra
  **`wrong`** (corrupta): no cuenta como agujero.

Salida por canal, al final:

```
full check: every sample of the 2000 packets of each channel
ch1: 1024000 words, wrong 0, missing samples 0 in 0 holes (largest 0)
...
full check took ... us
```

Predicción: con P = 10, **wrong 0 y missing 0** en los 8 canales (PASS). Con P = 8, **wrong 0** y
unos 48 000 `missing samples` por canal (los mismos ~4,7 % de la prueba 3), en ~1940 agujeros:
saber cuántos agujeros hay por paquete y de qué tamaño dice cómo pierde la rampa. La revisión
tarda del orden de un segundo (8 M lecturas sin caché).

---

## 10.8 Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `no UIO device named mcdma` | overlay sin aplicar o nodos sin driver | paso 9 (`dmesg`), paso 10 (`uio_bind.sh`) |
| `xrtDeviceOpen(0) failed` | no hay `/dev/dri`: `zocl` no se cargó | `sudo modprobe zocl`, `dmesg` |
| `xrtBOAlloc(...) failed` | sin memoria CMA o `zocl` raro | `grep -i cma /proc/meminfo`; cerrar otras apps de XRT |
| `MCDMA reset did not finish` / el programa se cuelga al leer | PL sin programar o sin reloj | `fpga0/state`, que `clocking0` esté en `/proc/device-tree/axi/` |
| `Failed to apply Overlay`, `dmesg`: `changing value of ...` | el overlay redefine una propiedad existente | quitarla del `.dtsi` |
| `dmesg`: `Reference to non-existent node or label` | una etiqueta no existe en esta imagen | paso 4: buscar el nombre real en `__symbols__` |
| `Region already has overlay applied` | quedó otra app o un intento fallido | `xmutil unloadapp` / `fpgautil -R`; si no, reiniciar |
| datos correctos pero `phys` raro y fallos de bus (`ERR` ≠ 0) | ancho de HP0 distinto | revisar `afi0` contra el `pl.dtsi` de PetaLinux |
| todo el tráfico al canal 1, o solo llega el canal 1 | switch con `TDEST` 0..0 o arbitraje por palabra | comprobación Tcl del paso 2 |

---

## 10.9 Qué está probado y qué no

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

**Probado en una KR260** (PetaLinux 2022.2, kernel 5.15.36, imagen `xilinx-kr260-starterkit`;
bitstream de Hog `kr260_mcdma8-v0.0.1-87BA9FE`, síntesis global):

- Pasos 4–11 tal como están en esta guía: reconocimiento, `bootgen`, overlay compilado en la placa
  (con los *warnings* esperados del paso 8), `xmutil loadapp` con este `shell.json`, `zocl`
  cargado solo (`renderD128`), `uio_bind.sh` (11 UIO más los 4 `axi-pmon` de la imagen), las 8
  interrupciones en GIC 136..143, y `make` sin warnings contra el XRT 2.14 de la imagen.
- Etapa 1 (`ramp_test`): **PASS**, igual a la predicción; 4102 µs, memoria de XRT en
  `phys 0x3FA00000` (`xrtBOAlloc` sin `xclbin` funciona).

- Etapa 2, prueba 1 (`stream8`, P = 16, coalescing 8): **PASS**, 8 × 2000/2000 sin errores,
  200 MB/s, fin entre 163 876 y 163 983 µs (rampas solas 163 840), **250 interrupciones por
  canal** (`/proc/interrupts` +250 exactas, todas en CPU0), hasta 8–9 paquetes por interrupción,
  **CPU 15,6 %** (500 despertares, 250 sueños), `CR 0x000801A1`, `SR 0x00060100`/`0x00070100`
  (`[23:16]` = cuenta atrás: 1 o 2 paquetes completados tras el último, en el anillo, sin
  interrupción porque no llegan a 8).

- Etapa 2, prueba 2 (P = 16), las tres **PASS** con 0 pérdidas:

  | coalescing | interrupciones por canal | CPU | despertares / sueños |
  |---|---|---|---|
  | 0 (polling) | 0 | **100 %** | 0 / 0 |
  | 1 | 1999–2000 | **64,7 %** | 7976 / 1997 (a diferencia de la Zynq-7000, sí duerme) |
  | 8 | 250 | **15,6 %** | 500 / 250 |
  | 40 | 50 | **8,7 %** | 100 / 50 |

  Ajuste: unos **7 µs por interrupción + 0,7 µs por paquete** (en la Zynq-7000 fueron ~15 + ~1).
  Con 40, los 8 canales llegan casi a la vez y se atienden en orden en un solo despertar: el fin
  queda escalonado ~36 µs por canal.

- Etapa 2, prueba 3: P = 12 (267 MB/s) PASS, CPU 18,9 %; P = 10 (320 MB/s) PASS, CPU 22,5 %;
  P = 8 (400 MB/s) **FAIL esperado**: 0 descartados, 0 `TUSER jumps`, `gaps` ~1940/2000, overflow
  255, ~4,7 % de muestras perdidas (última muestra ~1 072 400 en lugar de 1 023 999) → el S2MM
  sostiene **~381 MB/s** (0,953 palabras/ciclo; en una Zynq-7000, 354). Con 8 canales, **P ≥ 10**.

- Etapa 2, prueba 4 (`full`, coalescing 8): **P = 10 PASS con las 8 192 000 muestras revisadas**
  (wrong 0, missing 0 en los 8 canales), CPU 20,8 %; la revisión tarda 963 ms (~118 ns por lectura
  sin caché). **P = 8**: wrong 0 (ninguna palabra corrupta) y ~48 400 muestras perdidas por canal
  en ~1940 agujeros (= los `gaps` de la revisión rápida), todos de **25 muestras o menos** (media
  24,99): **un agujero de ~25 muestras al principio de casi cada paquete** (el primero en la
  palabra 3 del paquete). Los primeros 49–67 paquetes no pierden nada: la FIFO de 2048 absorbe el
  déficit hasta llenarse.

La revisión rápida de `stream8` (sin `full`) lee solo la primera y la última muestra de cada
paquete: detecta cualquier muestra perdida, pero no una palabra corrupta en medio. El modo `full`
revisa todas.

**Antes de la placa (lo que se probó en el PC):**

- El modo `full` de `stream8`: compilado para aarch64 sin warnings, y probado contra un modelo
  simulado del DMA en el PC: sin fallas PASS; con 60 muestras perdidas cada 10 paquetes cuenta
  12 000 en 200 agujeros y el primero en el paquete 9; con 1 perdida, 200 en 200; con un bit
  cambiado en una palabra en medio de un paquete, `wrong 1` y 0 agujeros (el modo normal da PASS
  con esa palabra corrupta).

- El overlay no se pudo compilar en el PC (no hay `dtc` en Windows); se compiló en la placa.


## Checklist

- [ ] Paso 1: `./hog.sh CREATE kr260_mcdma8`, proyecto abierto en la GUI.
- [ ] Paso 2: `kria_bd` en `BD/`, base + 8 rampas, switch comprobado, validado, wrapper.
- [ ] Paso 3: listas de Hog, commit, bitstream sin `-dirty`, WNS positivo, `out/` con `.bit` y XSA.
- [ ] Paso 4: reconocimiento (etiquetas, UIO, XRT, `xmutil listapps`).
- [ ] Pasos 5–8: `kr260_mcdma8.bit.bin`, archivos copiados a la placa y `kr260_mcdma8.dtbo` compilado en ella.
- [ ] Paso 9–10: overlay aplicado, 11 dispositivos UIO, 8 interrupciones en `/proc/interrupts`.
- [ ] Etapa 1: `ramp_test` PASS (en mi KR260: 4102 µs).
- [ ] Etapa 2: `stream8` PASS con P = 16; CPU con coalescing 0 / 1 / 8 / 40 (en mi KR260: 100 / 64,7 / 15,6 / 8,7 %).
- [ ] Prueba 3: periodo mínimo sin pérdidas en la KR260 (en la mía: P = 10 pasa, P = 8 pierde ~4,7 %, S2MM ~381 MB/s).
- [ ] Prueba 4: `stream8 10 8 2000 full` con wrong 0 y missing 0 en los 8 canales.
