# 9. Iteración 3 en PetaLinux: reconocimiento

La librería de `Linux/mcdma_user/` ya funciona en el Linux de PYNQ (etapas 1 y 2 de `docs/08`).
Ahora la llevamos a **PetaLinux**. La idea es cambiar solo dos piezas:

| Pieza | En PYNQ | En PetaLinux (a decidir con lo que encontremos) |
|---|---|---|
| Memoria DMA | XRT (`pynq_mem.c`) | **u-dma-buf** (`Linux/udmabuf`, como receta de Yocto) o `reserved-memory` en el device tree |
| Cargar el bitstream | `load_overlay.sh` (Python de PYNQ) | `fpgautil` con un `.bin`, o el bitstream dentro de `BOOT.BIN` |
| Registros | `/dev/mem` | `/dev/mem` (si el kernel lo permite) o UIO |
| Interrupciones | ninguna (polling) | 4 nodos UIO (`s2mm_ch1..4`, GIC 61..64), si queremos dejar el polling |

`mcdma_user.c`, `ramp_test.c` y `stream_test.c` no deberían cambiar.

Antes de escribir nada necesito saber **qué hay en tu SD y en tu PC de casa**. Esta sección son
solo comandos de lectura: no cambian nada. Pégame la salida de cada bloque.

## 9.0 Reconocimiento

### A. La SD, desde el PC (Git Bash)

Mete la SD en el PC. La partición de arranque (FAT) aparece como una unidad, por ejemplo `E:`.
Cambia la letra si es otra:

```bash
SD=/e
ls -la $SD
strings $SD/image.ub 2>/dev/null | grep -m3 -iE "Linux version|petalinux"
strings $SD/BOOT.BIN 2>/dev/null | grep -m5 -iE "xilinx|petalinux|20[12][0-9]\.[1-4]"
```

Qué busco: si hay `BOOT.BIN`, `image.ub` y `boot.scr` (PetaLinux típico); la versión del
kernel y de PetaLinux; y si `BOOT.BIN` ya trae un bitstream (lo dirá el tamaño: con bitstream de la
Z2 pasa de ~2 MB).

#### Resultado A (SD de la PYNQ-Z1, leída en el PC de casa)

| Dato | Valor | Qué significa |
|---|---|---|
| Archivos | `BOOT.BIN` 1,06 MB, `image.ub` 4,5 MB, `boot.scr` | PetaLinux típico. `BOOT.BIN` **sin bitstream** (uno de la Z1 ocupa ~4 MB) |
| Particiones | p1 FAT32 2 GB (`F:`), p2 ext4 4 GB | `bootargs`: `root=/dev/mmcblk0p2 rw rootwait`, consola `ttyPS0,115200` |
| Kernel | `PetaLinux/5.15.36` (`zynq-generic`) | **PetaLinux 2022.2**, la misma versión que Vivado/Vitis |
| Device tree | región `fpga-full`, sin `reserved-memory`, sin `cma=` | Hecha con **FPGA Manager**; la CMA es la de defecto del kernel |
| `pl.dtbo` en `image.ub` | `hardware_wrapper.bit.bin`; 2 AXI DMA (`0x40400000`, `0x40410000`), `RegisterControl_leds` en `0x43C00000`, **`zocl`** | Es de **otro diseño**. Trae el driver de XRT: puede que `pynq_mem.c` sirva casi tal cual |

En el PC de casa no hay WSL ni máquina virtual, así que no hay herramientas de PetaLinux (bloque B
sin hacer). El camino probable es **la SD tal cual**: cargar nuestro bitstream con `fpgautil`
junto a un `.dtbo` propio (MCDMA, GPIO, `zocl` y, más adelante, UIO para las interrupciones). Lo
confirma el bloque C.

Para leer el device tree de `image.ub` en el PC sin herramientas de Linux sirve un script corto de
Python que busca los blobs FDT (`d00dfeed`) dentro del FIT y recorre sus nodos.

### B. El proyecto y las herramientas, en el PC de casa

PetaLinux solo corre en Linux (una máquina virtual o WSL con Ubuntu). En esa terminal:

```bash
echo $PETALINUX
ls /opt /tools 2>/dev/null
find ~ -maxdepth 4 -name project-spec -type d 2>/dev/null
```

Si aparece un proyecto (una carpeta con `project-spec/`), entra en ella y:

```bash
cat .petalinux/metadata 2>/dev/null
ls project-spec/hw-description/ 2>/dev/null
cat project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi 2>/dev/null
ls project-spec/meta-user/recipes-modules project-spec/meta-user/recipes-apps 2>/dev/null
```

Qué busco: la versión de PetaLinux (lo ideal es **2022.2**, la misma que Vivado/Vitis; con otra
versión el XSA de 2022.2 puede no servir), con qué XSA se hizo y qué personalizaciones tiene.
Si no tienes el proyecto, no pasa nada: se crea uno nuevo desde nuestro XSA
(`Products/mcdma_ramp_bd_wrapper.xsa`).

### C. La placa arrancada con la SD de PetaLinux

Arranca la PYNQ con la SD. Entra por la UART (115200) o por `ssh` (el usuario suele ser `root`
o `petalinux`; la contraseña la sabes tú). En la placa:

```bash
cat /etc/os-release
uname -a
cat /proc/version
cat /proc/cmdline
grep -iE "memtotal|cma" /proc/meminfo
ls /dev/mem /dev/uio* /dev/dma_heap /dev/udmabuf* 2>&1
for u in /sys/class/uio/uio*; do echo "$u: $(cat $u/name)"; done 2>/dev/null
which gcc make fpgautil python3 2>&1
ls /lib/modules/$(uname -r)/ 2>&1
ls /sys/class/fpga_manager/ && cat /sys/class/fpga_manager/fpga0/name /sys/class/fpga_manager/fpga0/state
ls /proc/device-tree/ | grep -iE "amba|pl|fpga"
ls /proc/device-tree/amba_pl* 2>/dev/null
lsmod
zcat /proc/config.gz 2>/dev/null | grep -E "STRICT_DEVMEM|CONFIG_DEVMEM|UIO|CMA=|CMA_SIZE|DMABUF_HEAPS|XILINX_DMA|FPGA_MGR|OF_OVERLAY"
dmesg | grep -iE "cma|uio|fpga|dma" | head -30
ls /lib/firmware /lib/firmware/xilinx 2>&1
which xbutil dfx-mgr-client 2>&1
ls /usr/lib/libxrt* /usr/include/xrt 2>&1 | head
ls /dev/dri 2>&1
```

Qué busco, línea por línea:

- **Versión** de PetaLinux y del kernel, y con qué `gcc` se compiló el kernel.
- **CMA**: cuánta hay (para u-dma-buf o `reserved-memory`).
- **`/dev/mem`** y si `CONFIG_STRICT_DEVMEM` está puesto (si lo está, `/dev/mem` no deja tocar
  los registros del PL y habrá que ir por UIO).
- **UIO**, `dma_heap` o u-dma-buf: si ya hay alguno.
- **`gcc` en la placa**: si no hay (lo normal en PetaLinux), compilaremos en el PC con el
  `arm-linux-gnueabihf-gcc` de Vitis, como ya hice para verificar la etapa 1 y 2.
- **`fpgautil` y `fpga_manager`**: para cargar nuestro bitstream sin reconstruir la imagen.
- **`amba_pl`** en el device tree: qué diseño conoce el kernel (si es otro, el MCDMA no aparece; con
  `/dev/mem` da igual, pero no habrá UIO ni interrupciones hasta que lo actualicemos).
- **`XILINX_DMA`** y `lsmod`: si el driver del kernel podría agarrar el MCDMA (habría que apagar su
  nodo en `system-user.dtsi`).

#### Resultado C (PYNQ-Z1 arrancada con la SD; comandos mandados por la UART, COM8)

| Tema | Lo que hay | Consecuencia |
|---|---|---|
| Sistema | `5.15.36-xilinx-v2022.2`, kernel con GCC 11.2; usuario `petalinux` (`sudo` con contraseña); IP `192.168.1.16`; fecha 2018 (sin NTP) | Se trabaja por `ssh`/`scp` como en PYNQ |
| Herramientas en la placa | **`gcc`, `make`, `dtc`, `fpgautil`, `python3`**, `xbutil` | Se compila **en la placa**, igual que en PYNQ |
| Registros | `/dev/mem`, `CONFIG_DEVMEM=y`, **sin `STRICT_DEVMEM`** | `mmio_t` de `pynq_mem.c` sirve igual |
| Memoria DMA | CMA **16 MB** en `0x1F000000` (16 108 KB libres); sin `dma_heap` ni u-dma-buf | Suficiente: la etapa 2 usa ~1 MB |
| XRT | XRT **2.14** (`libxrt_coreutil`, `/usr/include/xrt`), `uuid.h`, **`zocl.ko`** como módulo; sin `/dev/dri` (zocl sin cargar) | `pynq_mem.c` (XRT) probablemente sirve **tal cual**, si nuestro `.dtbo` trae el nodo `zocl` |
| PL | FPGA Manager Zynq, estado `unknown` (sin programar), `OF_OVERLAY` + `OF_CONFIGFS` | `fpgautil -b x.bit.bin -o x.dtbo` carga bitstream + overlay sin rebuild |
| Firmware | `/lib/firmware/xilinx/base/`: `base.dtbo` + `hardware_wrapper.bit.bin` (otro diseño); sin `dfx-mgr` | No se carga solo al arrancar |
| Interrupciones | `CONFIG_UIO=y`, **`uio_pdrv_genirq` cargado como módulo** (sin `of_id`) | UIO sin rebuild: `modprobe uio_pdrv_genirq of_id=generic-uio` + nodos `generic-uio` en el `.dtbo` |
| Driver DMA del kernel | `CONFIG_XILINX_DMA=y` | No poner al MCDMA un `compatible` de `xilinx_dma` en el `.dtbo` |

**Conclusión: no hace falta regenerar la imagen.** Plan para la etapa 1 en PetaLinux:

1. En el PC: `.bit` → `.bit.bin` con `bootgen` (Vitis), y un `.dtbo` propio (GPIO, MCDMA sin driver,
   `zocl`).
2. `scp` a la placa, `sudo fpgautil -b mcdma_ramp.bit.bin -o mcdma_ramp.dtbo`, `sudo modprobe zocl`.
3. `make` en la placa con el código de `Linux/mcdma_user/` y `sudo ./ramp_test`, igual que en PYNQ.
4. Después: UIO para las 4 interrupciones (GIC 61..64) en lugar del polling.

## 9.1 Etapa 1 en PetaLinux: cargar nuestro diseño sin reconstruir la imagen

El programa (`ramp_test`) y la librería de [08_linux_c.md](08_linux_c.md) no cambian. Lo nuevo es
**cómo llega nuestro diseño al PL** en un Linux que no es PYNQ. En PYNQ lo hacía
`Overlay("mcdma_ramp.bit")`; aquí lo vas a hacer tú, a mano, con las herramientas de Xilinx. Son
tres piezas:

| Pieza | Qué es | Con qué se hace | Dónde |
|---|---|---|---|
| `mcdma_ramp.bit.bin` | El bitstream en el formato que pide el FPGA Manager de Linux | `bootgen` (Vitis) | PC |
| `mcdma_ramp.dtsi` → `.dtbo` | Un *device tree overlay*: le cuenta al kernel qué hay en el PL | un editor + `dtc` | PC + placa |
| `hp_ports.py` | Comprueba el ancho del puerto HP0 | Python | placa |

Las crearás en `Linux/petalinux/` (los fuentes) y `Products/petalinux/` (el `.bit.bin`).

### 9.1.1 El bitstream: de `.bit` a `.bit.bin`

**Por qué no sirve el `.bit` tal cual.** El `.bit` que sale de Vivado empieza con una
**cabecera** de texto (nombre del diseño, chip, fecha y la longitud de los datos) y después vienen
los datos de configuración. El FPGA Manager de Linux quiere **solo los datos**, y en Zynq-7000
además con el **orden de bytes de cada palabra invertido**, que es como los lee el puerto PCAP del
PS. `bootgen` (la herramienta de Vitis que también arma `BOOT.BIN`) hace esa conversión con la
opción `-process_bitstream bin`.

**Paso 1 — Sacar el `.bit` del XSA.** El XSA es un `.zip`. En **Git Bash**, en la raíz del repo:

```bash
mkdir -p Products/petalinux
cd Products/petalinux
unzip -o -j ../mcdma_ramp_bd_wrapper.xsa '*.bit'
mv mcdma_ramp-*.bit mcdma_ramp.bit
ls -l
```

(`-j` descarta las carpetas del zip; el `.bit` se llama como el build, `mcdma_ramp-v0.0.0-962B830-dirty.bit`,
y lo renombramos.)

**Paso 2 — Mirar la cabecera**, para ver qué es lo que `bootgen` va a quitar:

```bash
head -c 120 mcdma_ramp.bit | strings -n 3
```

Verás `mcdma_ramp_bd_wrapper;UserID=...;Version=2022.2`, `7z020clg400` y la fecha del build.

**Paso 3 — El archivo `.bif`.** `bootgen` no recibe los archivos por línea de comandos: lee una
**lista de entrada** (*Boot Image Format*). Para `BOOT.BIN` la lista lleva el FSBL, el bitstream y
U-Boot; aquí solo el bitstream. Crea con tu editor `Products/petalinux/mcdma_ramp.bif`:

```
all:
{
  mcdma_ramp.bit
}
```

`all` es solo un nombre; lo que importa es la lista entre llaves.

**Paso 4 — Correr `bootgen`** (sigues en `Products/petalinux`, en Git Bash):

```bash
/d/Xilinx/Vitis/2022.2/bin/bootgen.bat -image mcdma_ramp.bif -arch zynq -process_bitstream bin -w on
ls -l
```

- `-image`: la lista de entrada.
- `-arch zynq`: Zynq-7000 (en ZynqMP sería `zynqmp`, con otro orden de bytes).
- `-process_bitstream bin`: no armes un `BOOT.BIN`; convierte el bitstream de la lista a `.bin`.
- `-w on`: sobrescribe si ya existe.

Sale `mcdma_ramp.bit.bin` junto al `.bit`. Si tu Vitis está en `C:\Xilinx`, cambia `/d/` por `/c/`.

**Paso 5 — Comprobar qué cambió.** Compara los tamaños y busca la palabra de sincronización
(`AA995566`, la marca con la que la FPGA reconoce el inicio de la configuración):

```bash
python -c "
b=open('mcdma_ramp.bit','rb').read(); n=open('mcdma_ramp.bit.bin','rb').read()
print(len(b), len(n), len(b)-len(n))
i=b.find(bytes.fromhex('aa995566')); j=n.find(bytes.fromhex('665599aa'))
print('bit:', i, b[i:i+8].hex(' ')); print('bin:', j, n[j:j+8].hex(' '))
"
```

Debe dar:

```
4045679 4045568 111
bit: 163 aa 99 55 66 20 00 00 00
bin: 48 66 55 99 aa 00 00 00 20
```

- **111 bytes menos**: la cabecera (115 bytes; el `.bin` queda 4 bytes más largo que los datos por
  alineación).
- **La misma marca, invertida**: `aa 99 55 66` → `66 55 99 aa`. En el `.bit` está en el byte 163
  (115 de cabecera + 48), en el `.bin` en el 48: es la misma posición dentro de los datos.
- **4 045 568 bytes**, lo mismo que el `hardware_wrapper.bit.bin` que trae la imagen en
  `/lib/firmware/xilinx/base/`: la misma FPGA, el mismo formato.

### 9.1.2 El device tree overlay

**Qué es el device tree.** En un PC, Linux descubre el hardware preguntando (PCI, USB). En un ARM
como el Zynq no puede: alguien le **describe** el hardware en un archivo, el *device tree*. Cada
nodo dice qué es (`compatible`), dónde está (`reg`), qué reloj e interrupciones usa; el kernel
busca el driver cuyo `compatible` coincida y lo carga. El de tu imagen viene en `image.ub` (lo
leímos en el reconocimiento).

**Qué es un overlay.** El PL cambia en caliente, así que su parte del device tree también: un
*overlay* (`.dtbo`) es un trozo que se **añade** al árbol que ya está cargado. Está hecho de
**fragmentos**; cada uno dice a qué nodo existente se pega (`target`) y qué le añade
(`__overlay__`). Al aplicarlo, el kernel crea los nodos nuevos y carga sus drivers.

**Paso 6 — Aprender del overlay que ya trae la imagen.** En la placa (por `ssh` o por la UART),
convierte el `base.dtbo` de tu diseño viejo a texto (`-I dtb -O dts`: de binario a fuente):

```bash
cd ~
dtc -I dtb -O dts -o base.dts /lib/firmware/xilinx/base/base.dtbo
cat base.dts
```

Vas a ver tres fragmentos y dos secciones especiales:

- **`fragment@0`**, con `firmware-name = "hardware_wrapper.bit.bin"`: pegado a la región
  **`fpga_full`**. Cuando el kernel ve `firmware-name` en una región FPGA, busca ese archivo en
  `/lib/firmware` y **programa el PL** con él.
- **`fragment@1`**, nodo **`clocking0`** con `compatible = "xlnx,fclk"`: pegado a **`amba`**.
  Enciende el reloj **FCLK0** y lo pone a `assigned-clock-rates` = `0x5f5e100` = 100 000 000 Hz.
  Hace falta porque nadie más lo configura: el FSBL de `BOOT.BIN` es del diseño viejo.
  `clocks = <&clkc 15>`: el reloj número 15 del controlador de relojes del PS, que es FCLK0
  (16, 17 y 18 son FCLK1..3).
- **`fragment@2`**, pegado a `amba`: los IP del diseño viejo (dos `axi-dma`, `RegisterControl_leds`) y un nodo
  **`zyxclmm_drm`** con `compatible = "xlnx,zocl"`, el driver de XRT.
- **`__fixups__`**: el `.dtbo` no sabe dónde están `fpga_full`, `amba` o `clkc` en el árbol de la
  placa (por eso `target = <0xffffffff>`). Guarda sus **nombres**, y el kernel los resuelve al
  aplicarlo con la tabla `__symbols__` del árbol base. Puedes ver esa tabla con
  `ls /proc/device-tree/__symbols__/`.

**Qué cambia en el nuestro.** Nos quedamos con la misma estructura y cambiamos tres cosas:

1. `firmware-name` = **`mcdma_ramp.bit.bin`**.
2. **Quitamos los nodos de los IP**. Nuestro programa usa el MCDMA y el GPIO por `/dev/mem`, sin
   driver. Si pusiéramos el MCDMA con su `compatible` (`xlnx,axi-mcdma-1.00.a`), el driver
   `xilinx_dma` que trae este kernel (`CONFIG_XILINX_DMA=y`) lo tomaría y nos pelearíamos por los
   registros.
3. Dejamos `clocking0` (FCLK0 a 100 MHz, el reloj de todo nuestro PL) y **`zocl`**: es lo que crea
   `/dev/dri/renderD128`, que nuestra `pynq_mem.c` abre con `xrtDeviceOpen(0)` para pedir memoria
   de la CMA.

**Paso 7 — Escribir el overlay.** En el PC, crea `Linux/petalinux/mcdma_ramp.dtsi`:

```dts
/dts-v1/;
/plugin/;

/* Fragment 0: program the PL with this file from /lib/firmware */
&fpga_full {
	firmware-name = "mcdma_ramp.bit.bin";
};

/* Fragment 1: FCLK0 (clock 15 of the PS clock controller) at 100 MHz */
&amba {
	clocking0: clocking0 {
		compatible = "xlnx,fclk";
		#clock-cells = <0>;
		clocks = <&clkc 15>;
		clock-output-names = "fabric_clk";
		assigned-clocks = <&clkc 15>;
		assigned-clock-rates = <100000000>;
	};
};

/* Fragment 2: XRT's zocl, for DMA memory. No MCDMA or GPIO nodes: we use /dev/mem */
&amba {
	zyxclmm_drm {
		compatible = "xlnx,zocl";
	};
};
```

- `/dts-v1/;` es la versión del formato; `/plugin/;` dice que es un overlay, no un árbol completo.
- **`&fpga_full { ... }`** es la forma corta de escribir un fragmento: "pega esto en el nodo
  cuya etiqueta es `fpga_full`". `dtc` lo convierte en `fragment@0` con su `target` y su fixup.
- **No pongas `#address-cells`/`#size-cells` en `&fpga_full`**, aunque el `base.dtbo` las traiga
  (con 2). En el árbol de la placa ese nodo ya las tiene (con 1), y **un overlay no puede cambiarlas
  en un nodo que ya existe**: el kernel rechaza el overlay entero con
  `OF: overlay: ERROR: changing value of #address-cells is not allowed in /fpga-full`, y `fpgautil`
  dice `Failed to apply Overlay` pero carga el bitstream igual (sin FCLK0 ni `zocl`). Nos pasó en
  la primera carga. Cada propiedad del árbol cargado se puede leer como archivo:
  `hexdump -C "/proc/device-tree/fpga-full/#address-cells"`.
- `clocking0:` (antes de las llaves) es una **etiqueta**, para que otros nodos puedan referirse a
  este reloj; `#clock-cells = <0>` dice que da un solo reloj.

**Paso 8 — Compilar el overlay en la placa.** El `dtc` que trae Vitis es un programa de Linux y no
corre en Windows; la placa sí tiene `dtc` (1.6.1). Desde el PC, en Git Bash y en la raíz del repo,
copia los fuentes y el bitstream:

```bash
scp Products/petalinux/mcdma_ramp.bit.bin Linux/petalinux/mcdma_ramp.dtsi petalinux@192.168.1.16:~/
```

Y en la placa:

```bash
cd ~
dtc -@ -I dts -O dtb -o mcdma_ramp.dtbo mcdma_ramp.dtsi
dtc -I dtb -O dts mcdma_ramp.dtbo
```

- `-I dts -O dtb`: de texto a binario (al revés que en el paso 6).
- **`-@`**: genera `__symbols__` y `__fixups__`. Sin esta opción `&fpga_full` no se puede resolver
  al aplicarlo.
- La segunda línea lo vuelve a texto para que lo compares con el `base.dts`: debes ver
  `fragment@0..2` y en `__fixups__` las entradas `fpga_full`, `amba` y `clkc`. Es la misma forma
  que el overlay de la imagen.
- Al pasarlo a texto sale `Warning (clocks_property): ... Could not get phandle node for (cell 1)`.
  **Es normal**: en `clocks = <0xffffffff 0x0f>` el `0xffffffff` es un hueco que el kernel rellena al
  aplicar el overlay, según la entrada `clkc` de `__fixups__` (`clocking0:clocks:0` = "en `clocks`,
  posición 0, va el phandle de `clkc`"). El `base.dtbo` da el mismo aviso. Lo mismo pasa con los
  `target = <0xffffffff>`, que resuelven `fpga_full` y `amba`.

  Salida en la placa (la del usuario): `fragment@0` con `firmware-name = "mcdma_ramp.bit.bin"`,
  `fragment@1` con `clocks = <0xffffffff 0x0f>` y `assigned-clock-rates = <0x5f5e100>`,
  `fragment@2` con `zocl`, y los fixups `fpga_full`, `amba` (2) y `clkc` (2).

### 9.1.3 El puerto HP0

El ancho de los puertos HP del PS (32 o 64 bits) **no está en el bitstream**: lo programa el FSBL de
`BOOT.BIN` con los valores del diseño **con el que se hizo la imagen**. Nuestro MCDMA escribe en HP0
a **64 bits**. Si el FSBL dejó HP0 en 32 bits, los datos llegarían mal. Lo dice el bit 0 de los
registros `AFI_RDCHAN_CTRL` (`0xF8008000`) y `AFI_WRCHAN_CTRL` (`0xF8008014`): 1 = 32 bits.

**Paso 9 — Crear `Linux/petalinux/hp_ports.py`** en el PC. Lee esos registros por `/dev/mem`, como
hace la librería en C con los del MCDMA:

```python
#!/usr/bin/env python3
"""Show (and optionally fix) the width of the PS high-performance ports HP0..HP3.

The FSBL of the image programs these registers for ITS design. Our design drives
HP0 with a 64-bit master; if the FSBL left HP0 in 32-bit mode, the S2MM writes
would be wrong. Bit 0 of AFI_RDCHAN_CTRL / AFI_WRCHAN_CTRL: 1 = 32-bit, 0 = 64-bit.

  sudo python3 hp_ports.py          read only
  sudo python3 hp_ports.py --fix    set HP0 to 64-bit (only with the PL idle)
"""
import mmap
import os
import struct
import sys

AFI_BASE = 0xF8008000          # AFI0 (HP0); AFI n at + n * 0x1000
RDCHAN_CTRL, WRCHAN_CTRL = 0x00, 0x14

fd = os.open("/dev/mem", os.O_RDWR | os.O_SYNC)
m = mmap.mmap(fd, 0x4000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=AFI_BASE)


def rd(off):
    return struct.unpack("<I", m[off:off + 4])[0]


def wr(off, val):
    m[off:off + 4] = struct.pack("<I", val)


for n in range(4):
    r, w = rd(n * 0x1000 + RDCHAN_CTRL), rd(n * 0x1000 + WRCHAN_CTRL)
    print(f"HP{n}: RDCHAN_CTRL 0x{r:08X} ({32 if r & 1 else 64}-bit)  "
          f"WRCHAN_CTRL 0x{w:08X} ({32 if w & 1 else 64}-bit)")

if "--fix" in sys.argv:
    for off in (RDCHAN_CTRL, WRCHAN_CTRL):
        wr(off, rd(off) & ~1)
    print("HP0 set to 64-bit:", hex(rd(RDCHAN_CTRL)), hex(rd(WRCHAN_CTRL)))
```

Cópialo a la placa (Git Bash, raíz del repo) y córrelo:

```bash
scp Linux/petalinux/hp_ports.py petalinux@192.168.1.16:~/
```

```bash
sudo python3 ~/hp_ports.py
```

Espero `64-bit` en HP0 (es una predicción: no sé cómo lo usaba tu diseño viejo). Si sale `32-bit`,
córrelo con `--fix` antes de usar el DMA.

Salida en la placa: los cuatro puertos con `RDCHAN_CTRL 0x00000000` y `WRCHAN_CTRL 0x00000F00`, los
**valores de reset**, con el bit 0 en 0: **64 bits**, no hace falta `--fix`. El FSBL del diseño viejo
no tocó estos registros.

### 9.1.4 Cargar el diseño y correr

**Paso 10 — Cargar.** En la placa:

```bash
cd ~
sudo fpgautil -b mcdma_ramp.bit.bin -o mcdma_ramp.dtbo
cat /sys/class/fpga_manager/fpga0/state
ls /sys/kernel/config/device-tree/overlays/
ls /proc/device-tree/fpga-full/
ls /proc/device-tree/axi/ | grep -E "clocking0|zyxclmm"
ls /dev/dri || sudo modprobe zocl
dmesg | tail -10
```

(En este árbol la etiqueta `amba` apunta al nodo **`/axi`**: por eso los nodos nuevos aparecen en
`/proc/device-tree/axi/`, no en `.../amba/`.)

Lo que hace `fpgautil`, por dentro:

1. Copia el `.bit.bin` a `/lib/firmware`, donde lo buscará `firmware-name`.
2. Crea una carpeta en `/sys/kernel/config/device-tree/overlays/` (*configfs*) y escribe ahí el
   `.dtbo`. Esto le pide al kernel que aplique el overlay.
3. El kernel aplica los fragmentos en orden: `fragment@0` programa el PL a través del FPGA Manager
   (`state` pasa de `unknown` a **`operating`**); `fragment@1` crea `clocking0` y el driver `fclk`
   enciende FCLK0; `fragment@2` crea el nodo `zocl` y, si el módulo está cargado, aparece
   **`/dev/dri/renderD128`**. Si no aparece, `sudo modprobe zocl` lo carga (`zocl.ko` está en
   `/lib/modules/.../extra`).

Salida en la placa (tras reiniciar por el intento fallido):

```
mkdir: cannot create directory '/configfs': File exists
Time taken to load BIN is 89.000000 Milli Seconds
BIN FILE loaded through FPGA manager successfully
operating
#address-cells  compatible     fpga-mgr  phandle
#size-cells     firmware-name  name      ranges
by-path  card0  renderD128
[   50.394426] fpga_manager fpga0: writing mcdma_ramp.bit.bin to Xilinx Zynq FPGA Manager
[   50.457396] OF: overlay: WARNING: memory leak will occur if overlay removed, property: /fpga-full/firmware-name
[   50.466373] OF: overlay: WARNING: memory leak will occur if overlay removed, property: /__symbols__/clocking0
[   50.506688] zocl: loading out-of-tree module taints kernel.
[   50.528444] [drm] Probing for xlnx,zocl
[   50.528497] zocl-drm axi:zyxclmm_drm: IRQ index 0 not found
[   50.536021] [drm] Initialized zocl 0.0.0  for axi:zyxclmm_drm on minor 0
```

- **Sin `Failed to apply Overlay`**: los tres fragmentos se aplicaron. `firmware-name` está en
  `fpga-full`, `clocking0` en `__symbols__`, y `zocl` creó `/dev/dri/renderD128`.
- `mkdir ... /configfs: File exists`: `fpgautil` intenta crear su punto de montaje de configfs cada
  vez; ya existía. Inofensivo.
- `memory leak will occur if overlay removed`: aviso conocido de los overlays de FPGA (propiedades
  añadidas a nodos que ya existían). Inofensivo.
- `zocl` se cargó **solo** al aparecer su nodo (no hizo falta `modprobe`); `IRQ index 0 not found`
  es porque el nodo no declara interrupciones, que `zocl` no necesita para repartir memoria.

**Paso 11 — Compilar y correr el programa.** Copia la librería (Git Bash, raíz del repo):

```bash
scp -r Linux/mcdma_user petalinux@192.168.1.16:~/
```

Y en la placa:

```bash
cd ~/mcdma_user
touch *
make
sudo ./ramp_test
```

El `touch` es por la fecha: la placa cree que es 2018, los archivos copiados son de 2026 y `make`
avisaría de *clock skew*.

Salida esperada: la de la etapa 1 de [08_linux_c.md](08_linux_c.md) (8/8, `STATUS 0x8C000800`,
`TUSER 0..7`, `gaps 0`, ~4100 µs, 1 descartado, `CSR Idle`, `SR 0x00010131`, PASS), con la
memoria DMA en **`phys 0x1F......`**, que es donde está la CMA de esta imagen (16 MB en
`0x1F000000`).

Si un intento falla, quita lo que quedó con `sudo fpgautil -R` antes de repetir (borra la carpeta
`full` de `overlays/`). Si el fallo fue después de programar el PL, la región queda ocupada y hace
falta **reiniciar** (ver la tabla de abajo). #### Resultado en la placa (PYNQ-Z1, PetaLinux 2022.2)

`make` compiló sin warnings con el `gcc` y el XRT 2.14 de la imagen. `ramp_test`, sin cambiar una
línea:

```
DMA memory (CMA through XRT): phys 0x1F100000, 4194304 bytes, uncached
after reset:
S2MM: CCR 0x00010100  CSR 0x00000001 Halted  CHEN 0x00000001  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010100  SR 0x00010101
ch1: 8 BDs at 0x1F100000, buffers at 0x1F100200
  BD 0: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 0 | 0x10000000 .. 0x100001FF
  ...
  BD 7: STATUS 0x8C000800 2048 bytes | TID 1 TDEST 0 TUSER 7 | 0x10000E00 .. 0x10000FFF
ch1: 8/8 packets in 4105 us (ramp alone 4096 us), bad 0, TUSER wrong 0, wrong channel 0, first sample 0, gaps 0, samples lost 0, ramp overflow 0, dropped after the last BD 1
S2MM: CCR 0x00010101  CSR 0x00000002 Idle  CHEN 0x00000001  ERR 0x00000000  dropped (total) 1
ch1: CR 0x00010101  SR 0x00010131
PASS
```

| | Vitis bare-metal | PYNQ (C) | PetaLinux (C) |
|---|---|---|---|
| Tiempo hasta ver el último `Cmplt` | 4107 µs | 4106 µs | **4105 µs** |
| Descartados al parar | 1 | 1 | **1** |
| Memoria DMA | fija | CMA vía XRT (`0x15900000`) | CMA vía XRT (**`0x1F100000`**) |

- **`xrtBOAlloc` funciona sin `xclbin`**: el `zocl` 2.14 da memoria de la CMA igual que el 2.17 de
  PYNQ. `0x1F100000` está dentro de la CMA de esta imagen (16 MB en `0x1F000000`).
- Datos, sideband y registros **idénticos** a PYNQ y a Vitis: el hardware no sabe qué sistema
  operativo lo maneja.
- La librería pasó de PYNQ a PetaLinux **sin cambios**: lo único que cambió fue cómo se carga el
  diseño (`fpgautil` + overlay en lugar de `Overlay()` de PYNQ).

#### Y la etapa 2: `stream_test`

También sin cambios, con el diseño ya cargado (`sudo ./stream_test`; sin `sudo` falla con
`open /dev/mem: Permission denied`):

```
ch1: 128 BDs at 0x1F100000, buffers at 0x1F102000
...
ch4: 128 BDs at 0x1F1C6000, buffers at 0x1F1C8000
period 8 (80 ns per sample), 2000 packets of 2048 bytes per channel: ramps alone 81920 us
ch1: 2000/2000 packets, done at 81944 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch2: 2000/2000 packets, done at 81932 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch3: 2000/2000 packets, done at 81949 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch4: 2000/2000 packets, done at 81937 us, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
total: 8000 packets, 16384000 bytes in 81949 us = 200 MB/s, dropped by S2MM 0
S2MM: CCR 0x00010101  CSR 0x00000000  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 0
ch1: CR 0x00010101  SR 0x00010120
...
PASS
```

| | Vitis (IRQ) | PYNQ (C, polling) | PetaLinux (C, polling) |
|---|---|---|---|
| Fin del último canal | 82 000 µs | 81 948 µs | **81 949 µs** |
| Descartados / muestras perdidas | 0 / 0 | 0 / 0 | **0 / 0** |

16 MB en continuo sin perder nada, con los mismos 12–29 µs de cola tras las rampas que en PYNQ y el
mismo `SR 0x00010120` (canal no *idle*, `IOC` marcado). Los anillos de 1 MB caben de sobra en los
16 MB de CMA.

Para quitar el diseño: `sudo fpgautil -R`. Al reiniciar la placa también se pierde y hay que
repetir el paso 10.

### Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `Failed to apply Overlay`, en `dmesg` `changing value of #address-cells is not allowed` | El overlay redefine propiedades de un nodo existente | Quitarlas del `.dtsi`, `sudo fpgautil -R` y cargar otra vez |
| Después de un intento fallido: `Region already has overlay applied` y `pre-apply notifier error -22` | El intento fallido programó el PL (eso va antes de validar el overlay) y dejó la región `fpga-full` marcada como ocupada; `fpgautil -R` no lo limpia (`Could not find overlay #0`) | **Reiniciar la placa** (`sudo reboot`) y cargar otra vez |
| `fpgautil`: firmware no encontrado | `firmware-name` distinto del nombre del archivo | Los dos deben ser `mcdma_ramp.bit.bin` |
| `dtc`: `Reference to non-existent node or label "fpga_full"` | Faltó `-@` al compilar | Recompilar con `-@` |
| `xrtDeviceOpen(0) failed` | No hay `/dev/dri`: `zocl` no se cargó | `sudo modprobe zocl` y mirar `dmesg` |
| `xrtBOAlloc(...) failed` | El `zocl` 2.14 no reparte memoria sin un `xclbin` (en PYNQ, `Overlay` carga uno) | Plan B sin reconstruir la imagen: reservar los últimos MB de la DDR con `mem=` en un `uEnv.txt` y usarlos por `/dev/mem` |
| Datos mal con el status bien | HP0 en 32 bits | `sudo python3 hp_ports.py --fix` |
| Se cuelga al leer registros | PL sin programar o FCLK0 parado | `state` y `dmesg` del FPGA Manager |

**Qué probé yo antes de escribir esto:** el `bootgen` de los pasos 4–5 en el PC (las cifras de
arriba son las reales) y el `.dtsi` del paso 7, que compila con el `dtc` de la placa. No cargué
nada en el PL ni corrí `ramp_test`.

## Lo que viene después (según lo que salga)

1. **Si la SD sirve tal cual** (`/dev/mem` libre y CMA): compilar en el PC, cargar el bitstream
   con `fpgautil`, y correr `ramp_test` con una capa de memoria nueva (`petalinux_mem.c`,
   probablemente `reserved-memory` o u-dma-buf si ya está).
2. **Si no**: proyecto PetaLinux nuevo con nuestro XSA, u-dma-buf como receta
   (`Linux/udmabuf`), `system-user.dtsi` con los buffers, UIO para las 4 interrupciones y el nodo
   del `xilinx_dma` deshabilitado.

## Checklist

- [x] Librería probada en PYNQ (`docs/08`: etapa 1, etapa 2 y exp. F).
- [x] Reconocimiento A (SD desde el PC): PetaLinux 2022.2, FPGA Manager, `pl.dtbo` de otro diseño con `zocl`.
- [ ] Reconocimiento B (proyecto y herramientas de PetaLinux): en el PC de casa no hay WSL ni VM.
- [x] Reconocimiento C (placa arrancada con PetaLinux): `gcc`, `/dev/mem` libre, CMA 16 MB,
      XRT 2.14 + `zocl.ko`, FPGA Manager con overlays, UIO como módulo. Sin rebuild.
- [x] Etapa 1 en PetaLinux: `fpgautil` + overlay propio, `ramp_test` sin cambios: PASS, 4105 µs,
      memoria en `0x1F100000`.
- [x] Etapa 2 en PetaLinux: `stream_test` sin cambios: PASS, 16 MB, 0 descartados, 81 949 µs.
