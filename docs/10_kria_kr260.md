# 10. KR260: 8 rampas → AXI MCDMA → PetaLinux (C, UIO, XRT)

Es la misma idea que las iteraciones 2 y 3 (rampas en el PL, MCDMA solo S2MM, C en espacio de
usuario), llevada a la **Kria KR260** (Zynq UltraScale+, `xck26-sfvc784-2LV-c`) con **8 canales**
y montada **encima del diseño base de Kria** (`kria_bd.tcl`, copiado de `KRIA_Starter_Guide` a
`Kria/kr260_mcdma8/base_design/`: `clk_wiz` 100/200 MHz, `axi_intc`, LEDs `uf_leds` y ventilador
por HPM0_LPD).

Todo lo necesario está en [`Kria/kr260_mcdma8/`](../Kria/kr260_mcdma8):

| Archivo | Qué es | Dónde se usa |
|---|---|---|
| `src/axis_ramp.vhd` (raíz del repo) | La rampa: genera un "ADC" por canal | Vivado (module reference) |
| `base_design/kria_bd.tcl` | El block design base de Kria (copia de `KRIA_Starter_Guide`) | Vivado (consola Tcl) |
| `base_design/constraints/fan_pinout.xdc`, `uf_leds.xdc` | Pines del ventilador y de los LEDs del base | Vivado (constraints) |
| `kr260_mcdma8_add.tcl` | Añade las 8 rampas, el MCDMA y lo demás al `kria_bd` | Vivado (consola Tcl) |
| `build.tcl` | Todo de una vez en batch: proyecto, base, añadido, bitstream, XSA (en `out/`) | Vivado batch |
| `kr260_mcdma8.dtsi` | Device tree overlay: bitstream, reloj, AFI, `zocl`, UIO | `dtc` → `.dtbo` |
| `shell.json` | Descripción del "app" para `xmutil`/`dfx-mgr` | placa |
| `uio_bind.sh` | Engancha los nodos `generic-uio` al driver UIO | placa |
| `sw/` (`mcdma8.h/.c`, `ramp_test.c`, `stream8.c`, `Makefile`) | Librería y programas en C | placa (`make`) |

**No hace falta reconstruir PetaLinux** si la imagen es la de `Kria_Petalinux_OS` (la revisé:
`CONFIG_SUBSYSTEM_FPGA_MANAGER=y`, y en el rootfs `gcc`/`make`
(`packagegroup-core-buildessential`), `xrt`, `xrt-dev`, `zocl`, `fpga-manager-script`
(`fpgautil`), `packagegroup-petalinux-som` (`xmutil`, `dfx-mgr`) y `cma=900M`).

---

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

- **Rampa** (`axis_ramp.vhd`, la misma de [05_rampas_pl.md](05_rampas_pl.md)): cada `periodo`
  ciclos sale una muestra; `TDATA` = canal `[31:28]` & muestra `[27:0]` (continua entre paquetes),
  paquetes de 512 palabras, `TUSER` = nº de paquete, `TDEST` = canal − 1, `TID` = canal. Si la
  salida está llena la muestra se pierde y cuenta `overflow` (8 bits, satura). Ya admite 8 canales:
  su `enable` es el bit `CHANNEL − 1` de `ctrl`.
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
100 MHz) admite **400 MB/s** como máximo, y en la Zynq-7000 medimos ~354 MB/s sostenidos con 4
canales. Por eso el periodo por defecto es **P = 16** (200 MB/s en total). Con P = 8 (400 MB/s)
habrá pérdidas seguro.

---

## 10.2 Hardware en Vivado 2022.2

### Paso 1 — Proyecto con el diseño base

Como siempre con la Kria:

1. Vivado 2022.2 → *Create Project*, board **Kria KR260 Robotics Starter Kit SOM** (`kr260_som`
   1.1) con la *connection* del carrier `kr260_carrier` (los dos conectores SOM240).
2. *Add Sources* → **`src/axis_ramp.vhd`** de este repo (VHDL). Tiene que estar antes de crear el
   BD: el BD la usa como *module reference*.
3. *Add Constraints* → **`Kria/kr260_mcdma8/base_design/constraints/fan_pinout.xdc`** y
   **`uf_leds.xdc`** (son las que tocan puertos del diseño base: ventilador y LEDs; las otras
   `.xdc` del `KRIA_Starter_Guide` nombran puertos que el base no tiene y no hacen falta).
4. En la consola Tcl: `source <ruta-de-este-repo>/Kria/kr260_mcdma8/base_design/kria_bd.tcl`.
   Crea `kria_bd` y lo valida.

### Paso 2 — Añadir las 8 rampas y el MCDMA

Con `kria_bd` abierto, en la consola Tcl:

```tcl
source <ruta-de-este-repo>/Kria/kr260_mcdma8/kr260_mcdma8_add.tcl
```

Hace, en este orden (por si prefieres hacerlo a mano en la GUI, cada línea es un paso):

| # | Bloque | Configuración |
|---|---|---|
| 1 | `zynq_ultra_ps_e_0` | *PS-PL Configuration*: **AXI HP0 FPD** activado (128 bits, por defecto) y **IRQ1** (`pl_ps_irq1`) activado. `saxihp0_fpd_aclk` ← `clk_wiz_0/clk_out1` |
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

Al final imprime la comprobación del switch, que debe ser:

```
SWITCH: CONFIG.ARB_ON_TLAST = 1
SWITCH: CONFIG.ARB_ON_MAX_XFERS = 0
SWITCH: CONFIG.M00_AXIS_HIGHTDEST = 0x00000007
```

**Si editas el BD después, vuelve a comprobarlo** (en la consola Tcl):

```tcl
foreach p {CONFIG.ARB_ON_TLAST CONFIG.ARB_ON_MAX_XFERS CONFIG.M00_AXIS_HIGHTDEST} { puts "$p = [get_property $p [get_bd_cells axis_switch_0]]" }
```

Al re-customizar el switch, Vivado lo devuelve a sus valores de fábrica (arbitrar por palabra,
`TDEST` solo 0): nos pasó en la Zynq-7000 y costó un experimento entero.

### Paso 3 — Wrapper, bitstream y XSA

1. *Validate Design* (F6): sin errores.
2. *Create HDL Wrapper → Let Vivado manage*, como top.
3. *Generate Bitstream*.
4. *File → Export → Export Hardware* → **Include bitstream** → `kria_bd_wrapper.xsa`.

**Atajo: todo en batch.** Los pasos 1–3 completos, sin la GUI (unos 15–20 min), en Git Bash con
Vivado 2022.2 en el PATH (o desde la consola Tcl de Vivado con `cd` a esa carpeta):

```bash
cd Kria/kr260_mcdma8
vivado -mode batch -source build.tcl
```

Deja el proyecto en `proj/` y en `out/` el `kr260_mcdma8.bit`, el XSA y los reportes de timing y
utilización (`proj/` y `out/` no se suben al repo).

Resultado del build hecho por mí con `build.tcl` (Vivado 2022.2 en batch, en el PC, sin GUI):

| | |
|---|---|
| Comprobación del switch | `ARB_ON_TLAST 1`, `ARB_ON_MAX_XFERS 0`, `M00_AXIS_HIGHTDEST 0x7` |
| Direcciones | MCDMA `0x8010_0000`, `ramp_gpio` `0x8011_0000`, `ovf_gpio` `0x8012_0000` (64K); las del base sin cambios; SG y S2MM ven `HP0_DDR_LOW` (2 GB en 0) y `HP0_DDR_HIGH` (32 GB en `0x8_0000_0000`) |
| Timing | **WNS +1.074 ns**, WHS +0.010 ns, 0 caminos fallando |
| Recursos | 8831 LUT (7,5 %), 12 655 FF (5,4 %), 2,5 BRAM, **8 URAM** (las 8 FIFO de 2048 van en UltraRAM), 0 DSP |
| PS en el XSA | HP0 (`SAXIGP2`) 128 bits, HPM0/1_FPD 128 (no usados), HPM0_LPD 32, `IRQ1` activado, `pl_clk0` 99,999 MHz |
| `bootgen -arch zynqmp` | `.bit` 3 693 069 B → `.bit.bin` 3 692 936 B |


---

## 10.3 Los archivos para la placa (en el PC)

### Paso 4 — El bitstream para el FPGA Manager: `.bit.bin`

El `.bit` de Vivado lleva una cabecera de texto; el FPGA Manager de Linux quiere solo los datos.
Lo convierte `bootgen` (de Vitis), con `-arch zynqmp`. En **Git Bash**, en una carpeta de trabajo
(por ejemplo `Kria/kr260_mcdma8/out/`), con el `.bit` de `<proyecto>.runs/impl_1/` (con
`build.tcl` ya está en `out/kr260_mcdma8.bit` y la primera línea sobra):

```bash
cp <proyecto>.runs/impl_1/kria_bd_wrapper.bit kr260_mcdma8.bit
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
  esas propiedades de un nodo existente y el kernel rechaza el overlay entero (lo aprendimos en la
  Z1, [09_petalinux.md](09_petalinux.md)).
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

**Opción B — `fpgautil`** (como en la Z1), si no usas `dfx-mgr`:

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

Salida esperada (predicción; en la Z1 y la Z2 salió así):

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
interrupción. 200 MB/s. CPU: en la Z1 (Cortex-A9 a 650 MHz) con 4 canales y el mismo coalescing
fue 27,5 %; aquí hay el doble de canales pero a la mitad de ritmo cada uno, en un Cortex-A53 a
1,3 GHz: espero **menos del 20 %**, sin mucha confianza. Al final, `CR 0x000801A1` en los 8
canales y `SR` con `IOC` (bit 5) en 0.

### Prueba 2 — polling y otros coalescing

```bash
sudo ./stream8 16 0
sudo ./stream8 16 1
sudo ./stream8 16 40
```

- `0`: CPU ~100 %, mismo resultado.
- `1`: una interrupción por paquete (8000 en 164 ms = una cada ~20 µs). En la Z1 el proceso no
  llegó a dormirse y fue peor que el polling; aquí, con un procesador más rápido, puede que sí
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
- `bootgen -arch zynqmp -process_bitstream bin` sobre ese bitstream.
- El código C compila y enlaza **sin warnings** para ARM64 (`aarch64-linux-gnu-gcc` de Vitis
  2022.2, `-O0` y `-O2`, `-Wall -Wextra`) contra cabeceras de XRT mínimas con las mismas
  firmas; no contra el XRT real de la imagen.
- La lógica de los programas es la de la iteración 3, que pasó en la Z1 con PetaLinux 2022.2
  (etapas 1–3 y exp. G): mismo re-armado, mismo manejo de UIO. Lo nuevo es: 8 canales, punteros de
  64 bits (`CURDESC`/`TAILDESC` y los campos MSB del descriptor), registros por UIO (`map0`) en
  lugar de `/dev/mem`, y memoria de XRT en ZynqMP.

**No probado (nada ha corrido en una KR260):**

- El overlay: no está compilado con `dtc` (no hay `dtc` en este PC). Puntos dudosos: los nombres de
  las etiquetas en el árbol de esta imagen (paso 7), los valores de `afi0` y las líneas de reset.
- `xmutil loadapp` con este `shell.json`, y `uio_bind.sh`.
- Que `xrtBOAlloc` sin `xclbin` funcione en el XRT de esta imagen (en la Z1, XRT 2.14, sí).
- Los programas en la placa: las salidas de las etapas 1 y 2 son **predicciones**.


## Checklist

- [ ] Paso 1–3: `kria_bd` + `kr260_mcdma8_add.tcl`, bitstream y XSA sin errores de timing.
- [ ] Paso 4–6: `kr260_mcdma8.bit.bin` y `kr260_mcdma8.dtbo`.
- [ ] Paso 7: reconocimiento (etiquetas, UIO, XRT, `xmutil listapps`).
- [ ] Paso 9–10: overlay aplicado, 11 dispositivos UIO, 8 interrupciones en `/proc/interrupts`.
- [ ] Etapa 1: `ramp_test` PASS.
- [ ] Etapa 2: `stream8` PASS con P = 16; CPU con coalescing 0 / 1 / 8 / 40.
- [ ] Prueba 3: periodo mínimo sin pérdidas en la KR260.
