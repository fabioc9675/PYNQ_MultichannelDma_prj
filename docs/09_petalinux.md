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

(**`-O`**: desde OpenSSH 9.0, `scp` copia por SFTP y necesita `/usr/libexec/sftp-server` en la
placa, que esta imagen no trae: sin `-O` falla con `sftp-server: No such file or directory` y
`Connection closed`. `-O` usa el protocolo antiguo de `scp`, que solo necesita una shell.)

```bash
scp -O Products/petalinux/mcdma_ramp.bit.bin Linux/petalinux/mcdma_ramp.dtsi petalinux@192.168.1.16:~/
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
scp -O Linux/petalinux/hp_ports.py petalinux@192.168.1.16:~/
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
scp -O -r Linux/mcdma_user petalinux@192.168.1.16:~/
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

## 9.2 Etapa 3 en PetaLinux: interrupciones por UIO

`stream_test` funciona, pero **un núcleo pasa los 82 ms mirando descriptores** (polling). En
Vitis la etapa 3 resolvía eso con interrupciones; aquí haremos lo mismo **sin escribir un driver
del kernel**, con **UIO** (*Userspace I/O*): un driver genérico que le pasa una interrupción a un
programa normal a través de un archivo `/dev/uioN`. El programa **duerme** en `poll()` hasta que el
MCDMA interrumpe.

Lo nuevo de esta etapa es Linux, no el MCDMA: los registros de interrupción (coalescing, `IOC`,
`SR`) son los mismos de la etapa 3 de Vitis.

### 9.2.1 Cómo llega una interrupción a un programa

En Vitis registrabas un *handler* en el GIC y el procesador saltaba a él. En Linux un programa no
puede tener *handlers* de interrupción: eso es del kernel. UIO lo resuelve así:

1. El driver `uio_pdrv_genirq` se engancha a un nodo del device tree que tenga
   `compatible = "generic-uio"`, pide su interrupción al kernel y crea **`/dev/uioN`**.
2. Cuando llega la interrupción, su *handler* (en el kernel) hace solo dos cosas: **la deshabilita**
   y despierta a quien esté esperando en `/dev/uioN`.
3. El programa, que dormía en `poll()` o `read()` sobre `/dev/uioN`, despierta. `read()` devuelve
   un contador de interrupciones (4 bytes).
4. El programa **apaga la causa** en el periférico (para el MCDMA: escribir 1 en los bits de `SR`)
   y hace su trabajo.
5. El programa **escribe 1** (4 bytes) en `/dev/uioN`: el kernel vuelve a habilitar la interrupción.

¿Por qué el kernel la deshabilita en el paso 2? Porque la interrupción del MCDMA es **por nivel**:
la línea queda en alto mientras el bit de `SR` siga en 1. El kernel no sabe borrar ese bit (no
conoce el MCDMA), así que si no la deshabilitara volvería a entrar sin parar. El orden de los
pasos 4 y 5 importa por lo mismo: si habilitas antes de borrar `SR`, la interrupción vuelve a
saltar al instante.

**El orden dentro del paso 4 también importa:** borra `SR` **antes** de recorrer el anillo. Si lo
borraras después, un paquete que termina mientras recorres el anillo pondría `IOC` en 1 y tú lo
borrarías sin haberlo visto: ese paquete se quedaría esperando a la siguiente interrupción, y al
final de la corrida (cuando ya no hay más) no llegaría nunca.

### 9.2.2 Las interrupciones en el device tree

En el block design, las interrupciones `s2mm_ch1..4` del MCDMA van a `IRQ_F2P[3:0]`, que en el GIC
son las **61..64** (en Vitis las usabas con esos números). En el device tree se escriben así:

```dts
interrupts = <0 29 4>;
```

- **`0`**: tipo SPI (*shared peripheral interrupt*: las de periféricos; `1` sería PPI, las privadas
  de cada núcleo).
- **`29`**: el número **del SPI**, no el del GIC: los SPI empiezan en el GIC 32, así que
  61 − 32 = **29**. Los cuatro canales: 29, 30, 31, 32.
- **`4`**: disparo por **nivel alto** (`IRQ_TYPE_LEVEL_HIGH`), como configurabas el GIC en Vitis.

Las tres celdas son porque el controlador lo pide: en el árbol de la placa,
`interrupt-controller@f8f01000` (etiqueta **`intc`**) tiene `#interrupt-cells = <3>`. Y el nodo
`/axi` (`amba`) ya trae `interrupt-parent = <&intc>`, así que sus hijos lo heredan; lo escribimos
igual en cada nodo para que se lea solo.

Mira cómo lo hacen los periféricos del PS en el árbol cargado (en la placa):

```bash
ls /proc/device-tree/axi/
hexdump -C /proc/device-tree/axi/serial@e0000000/interrupts
```

La UART0 da `00 00 00 00  00 00 00 1b  00 00 00 04` = `<0 27 4>`: SPI 27 = GIC 59, nivel alto.

**Paso 12 — Añadir los nodos UIO al overlay.** Al final de `Linux/petalinux/mcdma_ramp.dtsi`,
añade un cuarto fragmento:

```dts
/* Fragment 3: one UIO device per S2MM channel interrupt.
   IRQ_F2P[3:0] = GIC 61..64 = SPI 29..32, level high (4) */
&amba {
	s2mm_ch1 {
		compatible = "generic-uio";
		interrupt-parent = <&intc>;
		interrupts = <0 29 4>;
	};
	s2mm_ch2 {
		compatible = "generic-uio";
		interrupt-parent = <&intc>;
		interrupts = <0 30 4>;
	};
	s2mm_ch3 {
		compatible = "generic-uio";
		interrupt-parent = <&intc>;
		interrupts = <0 31 4>;
	};
	s2mm_ch4 {
		compatible = "generic-uio";
		interrupt-parent = <&intc>;
		interrupts = <0 32 4>;
	};
};
```

- Un nodo **por canal** porque cada `/dev/uioN` lleva **una** interrupción.
- Sin `reg`: los registros los seguimos leyendo por `/dev/mem`. UIO también podría mapearlos
  (`/dev/uioN` con `mmap`), pero no lo necesitamos.
- El **nombre del nodo** (`s2mm_ch1`) es el nombre del dispositivo UIO: así lo encontrará el
  programa, sin depender de si le toca `uio0` o `uio3`.
- `&intc` añade una entrada más a `__fixups__`, como `clkc`.

### 9.2.3 El driver `uio_pdrv_genirq`

`uio_pdrv_genirq` ya está cargado en esta imagen (lo vimos en el reconocimiento), pero **sin
`of_id`**: así no se engancha a ningún nodo del device tree. `generic-uio` no es un `compatible`
que el driver conozca de fábrica: se lo dices tú al cargarlo con `of_id=generic-uio`. (Este
parámetro no aparece en `/sys/module/uio_pdrv_genirq/parameters/`: el driver no lo publica.)

**Paso 13 — Recargar el driver con `of_id`.** En la placa:

```bash
lsmod | grep uio
sudo rmmod uio_pdrv_genirq
sudo modprobe uio_pdrv_genirq of_id=generic-uio
lsmod | grep uio
```

Esto **se pierde al reiniciar**. Si quieres que quede, el lugar es un archivo en
`/etc/modprobe.d/` con la línea `options uio_pdrv_genirq of_id=generic-uio` (opcional; es un
cambio en la configuración de la imagen).

**Paso 14 — Compilar y cargar el overlay nuevo.** Copia el `.dtsi` (Git Bash, raíz del repo):

```bash
scp -O Linux/petalinux/mcdma_ramp.dtsi petalinux@192.168.1.16:~/
```

En la placa, quita el diseño si sigue cargado, compila y carga:

```bash
cd ~
sudo fpgautil -R
dtc -@ -I dts -O dtb -o mcdma_ramp.dtbo mcdma_ramp.dtsi
sudo fpgautil -b mcdma_ramp.bit.bin -o mcdma_ramp.dtbo
for u in /sys/class/uio/uio*; do echo "$u: $(cat $u/name)"; done
ls -l /dev/uio*
grep s2mm /proc/interrupts
dmesg | tail -15
```

Si `fpgautil -R` o la carga fallan (`Region already has overlay applied`), reinicia la placa,
repite el paso 13 y carga otra vez.

Espero:

- Cuatro `/sys/class/uio/uioN` con nombres `s2mm_ch1..4` (el orden de los números puede variar) y
  cuatro `/dev/uioN`.
- En `/proc/interrupts`, cuatro líneas `GIC-0  61 Level  s2mm_ch1` ... `64 ... s2mm_ch4`, con
  contadores en **0**. Es la tabla de interrupciones del kernel: la columna del medio es el número
  del GIC (aquí sí 61..64), y verás los contadores subir cuando corras el programa.

Salida en la placa (`fpgautil -R` funcionó sin reiniciar: el overlay anterior se había aplicado
bien):

```
/sys/class/uio/uio0: s2mm_ch1
/sys/class/uio/uio1: s2mm_ch2
/sys/class/uio/uio2: s2mm_ch3
/sys/class/uio/uio3: s2mm_ch4
crw------- 1 root root 246, 0 ... /dev/uio0          (y uio1..3)
 53:          0          0     GIC-0  61 Level     s2mm_ch1
 54:          0          0     GIC-0  62 Level     s2mm_ch2
 55:          0          0     GIC-0  63 Level     s2mm_ch3
 56:          0          0     GIC-0  64 Level     s2mm_ch4
```

En `/proc/interrupts`: `53` es el número que Linux le da internamente, `0 0` las veces que llegó a
cada núcleo, `GIC-0 61` el número del GIC (el de Vitis), `Level` el `4` del device tree y
`s2mm_ch1` el nombre del nodo. En el `dmesg`, al quitar el overlay anterior, sale
`OF: ERROR: memory leak, expected refcount 1 instead of 2 ... /axi/zyxclmm_drm`: el nodo de `zocl`
seguía referenciado y el kernel no liberó su memoria (unos bytes; inofensivo, la otra cara del
aviso `memory leak will occur if overlay removed`).

### 9.2.4 El programa: `irq_test.c`

Mismo trabajo que `stream_test` (4 rampas, P = 8, 2000 paquetes por canal, anillo de 128 BDs), pero
esperando interrupciones:

| | `stream_test` | `irq_test` |
|---|---|---|
| Espera | lee `STATUS` de los 4 anillos sin parar | duerme en `poll()` sobre los 4 `/dev/uioN` |
| Interrupciones del MCDMA | apagadas | `IOC` cada **8 paquetes** (coalescing, como en Vitis) y `Err` |
| Al despertar | — | `read()`, borrar `SR`, recorrer el anillo hasta el primer BD sin `Cmplt`, escribir 1 |
| Al terminar un canal | — | su descriptor en `poll()` pasa a −1: `poll()` lo ignora |

Y mide lo que interesa: **cuánta CPU usa** el proceso (`CLOCK_PROCESS_CPUTIME_ID`: tiempo de CPU,
no de reloj) y cuántas veces se durmió (`getrusage`: *voluntary context switches*).

**Cambio 1 — Bits de interrupción en `mcdma_user.h`.** Pega esto justo encima de
`#define MCDMA_CSR_HALTED`:

```c
#define MCDMA_CR_IOC_IRQ (1u << 5) /* interrupt every COALESCE packets */
#define MCDMA_CR_DLY_IRQ (1u << 6) /* interrupt when the delay timer expires */
#define MCDMA_CR_ERR_IRQ (1u << 7) /* interrupt on error */
#define MCDMA_CR_COALESCE_SHIFT 16 /* [23:16] packets per interrupt, 1..255 */
#define MCDMA_CR_COALESCE_MASK (0xFFu << 16)
#define MCDMA_SR_IRQ_MASK 0xE0u /* IOC, DLY, ERR in SR: write 1 to clear */
#define MCDMA_SR_ERR_IRQ (1u << 7)
```

Son los de `xmcdma_hw.h` (`XMCDMA_IRQ_IOC_MASK` 0x20, `DELAY` 0x40, `ERROR` 0x80,
`XMCDMA_COALESCE_SHIFT` 16).

**Cambio 2 — `Makefile`.** Añade `irq_test` a `all` y a `clean`, y su regla (igual que la de
`stream_test`; la línea del comando empieza con un **tabulador**):

```make
all: ramp_test stream_test irq_test

irq_test: irq_test.c $(LIB) mcdma_user.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ irq_test.c $(LIB) $(LDLIBS)

clean:
	rm -f ramp_test stream_test irq_test
```

**El programa.** Parte de una copia de `stream_test.c`:

```bash
cd Linux/mcdma_user
cp stream_test.c irq_test.c
```

y cámbiala bloque por bloque (el archivo completo está al final, para comparar).

**Cambio 3 — Comentario de cabecera, `#include` y `COALESCE`.** Cambia el comentario del principio
por el del archivo completo. Añade a los `#include`:

```c
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/resource.h>
```

y debajo de `#define RAMP_PERIOD`:

```c
#define COALESCE 8    /* packets per interrupt */

/* The last interrupt comes with packet RUN_PKTS only if COALESCE divides it,
   and the ring must hold the packets of one interrupt with room to spare */
#if RUN_PKTS % COALESCE != 0 || COALESCE > RING_BDS / 2 || COALESCE > 255
#error "COALESCE must divide RUN_PKTS and be at most RING_BDS / 2 (and 255)"
#endif
```

El `#error` para la compilación si eliges un `COALESCE` que no sirve: si no divide 2000, los
últimos paquetes nunca completan una interrupción y el programa se quedaría esperando.

**Cambio 4 — Tres funciones nuevas**, debajo de `now_us()`:

```c
/* CPU time used by this process (user + kernel), in us */
static double cpu_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* Find the UIO device whose name (the node name in the overlay) is `name`
   and open it. The numbers uio0, uio1... depend on the probe order. */
static int uio_open(const char *name)
{
    char path[64], line[64];

    for (int n = 0; n < 16; n++)
    {
        FILE *f;

        snprintf(path, sizeof path, "/sys/class/uio/uio%d/name", n);
        f = fopen(path, "r");
        if (f == NULL)
            continue;
        if (fgets(line, sizeof line, f) == NULL)
            line[0] = '\0';
        fclose(f);
        line[strcspn(line, "\n")] = '\0';
        if (strcmp(line, name) == 0)
        {
            int fd;

            snprintf(path, sizeof path, "/dev/uio%d", n);
            fd = open(path, O_RDWR);
            if (fd < 0)
                perror(path);
            else
                printf("%s: %s\n", name, path);
            return fd;
        }
    }
    fprintf(stderr, "no UIO device named %s (overlay loaded? uio_pdrv_genirq with of_id=generic-uio?)\n", name);
    return -1;
}

/* Enable the interrupt of a UIO device again (the kernel disables it at each one) */
static void uio_enable(int fd)
{
    uint32_t one = 1;

    if (write(fd, &one, sizeof one) != sizeof one)
        perror("write uio");
}
```

`uio_open` hace en C lo mismo que el `for u in /sys/class/uio/uio*` del paso 14.

**Cambio 5 — Variables de `main` y el título.** Añade a las variables:

```c
    int uio[NUM_RAMPS + 1];       /* file descriptor of /dev/uioN, per channel */
    struct pollfd pfd[NUM_RAMPS]; /* what poll() waits on: pfd[ch - 1] is channel ch */
    int irqs[NUM_RAMPS + 1] = {0}, most[NUM_RAMPS + 1] = {0}, errors = 0;
    int wakeups = 0;
    double cpu0, cpu;
    struct rusage ru0, ru1;
    uint32_t cr;
```

(o júntalas con las líneas parecidas, como en el archivo completo), y cambia el `printf` del título
por:

```c
    printf("=== Iteration 3, PetaLinux stage 3: %d PL ramps -> S2MM ch1..%d, ring of %d BDs, "
           "interrupts through UIO (coalescing %d) ===\n",
           NUM_RAMPS, NUM_RAMPS, RING_BDS, COALESCE);
```

**Cambio 6 — Abrir los UIO y encender las interrupciones del MCDMA.** Son dos partes, las dos en
`main()`, entre el reset del MCDMA y el `printf` del periodo. Hoy, en la copia de `stream_test.c`,
esa zona es:

```c
    /* 1. Ramps stopped, MCDMA reset */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma))
    {
        printf("MCDMA reset did not finish\n");
        return 1;
    }

    /* 2. One ring per channel, all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (s2mm_chain_init(&rx[ch], &mem, RING_BDS, PKT_WORDS * 4))
            return 1;
        mcdma_s2mm_start(&mcdma, ch, &rx[ch]);
        printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", ch, RING_BDS, rx[ch].bd_phys, rx[ch].buf_phys);
    }
    printf("period %d ...
```

Y debe quedar así (lo nuevo, marcado con `// NEW`; esas marcas no las escribas):

```c
    /* 1. Ramps stopped, MCDMA reset (this also clears any interrupt left in SR) */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma))
    {
        printf("MCDMA reset did not finish\n");
        return 1;
    }

    /* 2. One UIO device per channel. Enable its interrupt: a previous run may     // NEW
          have left it disabled (an interrupt that nobody re-enabled). */         // NEW
    for (int ch = 1; ch <= NUM_RAMPS; ch++)                                       // NEW
    {                                                                             // NEW
        char name[16];                                                            // NEW
                                                                                  // NEW
        snprintf(name, sizeof name, "s2mm_ch%d", ch);                             // NEW
        uio[ch] = uio_open(name);                                                 // NEW
        if (uio[ch] < 0)                                                          // NEW
            return 1;                                                             // NEW
        uio_enable(uio[ch]);                                                      // NEW
        pfd[ch - 1].fd = uio[ch];                                                 // NEW
        pfd[ch - 1].events = POLLIN;                                              // NEW
    }                                                                             // NEW

    /* 3. One ring per channel, its interrupts on (every COALESCE packets, and
          errors), all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (s2mm_chain_init(&rx[ch], &mem, RING_BDS, PKT_WORDS * 4))
            return 1;
        cr = mmio_read(&mcdma, S2MM_CH_REG(ch, MCDMA_CR)) & ~MCDMA_CR_COALESCE_MASK;                   // NEW
        cr |= ((uint32_t)COALESCE << MCDMA_CR_COALESCE_SHIFT) | MCDMA_CR_IOC_IRQ | MCDMA_CR_ERR_IRQ; // NEW
        mmio_write(&mcdma, S2MM_CH_REG(ch, MCDMA_CR), cr);                                             // NEW
        mcdma_s2mm_start(&mcdma, ch, &rx[ch]);
        printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", ch, RING_BDS, rx[ch].bd_phys, rx[ch].buf_phys);
    }
    printf("period %d ...
```

- **Parte A** — el bucle que abre los UIO: un `for` **nuevo y aparte**, entre la `}` del `if` del
  reset y el bucle de los anillos.
- **Parte B** — las tres líneas del `CR`: **dentro** del bucle de los anillos que ya existía,
  después de `if (s2mm_chain_init(...)) return 1;` y antes de `mcdma_s2mm_start(...)`.
- Los comentarios `/* 1. */` y `/* 3. */` cambian solo para que la numeración siga en orden.
- Necesita el cambio 5 hecho (ahí se declaran `uio`, `pfd` y `cr`).

Antes de arrancar el canal, como hacía `XMcdma_SetChanCoalesceDelay` en Vitis. El *delay* queda en
0 (apagado): con un `COALESCE` que divide 2000 no hace falta. `mcdma_s2mm_start` lee el `CR` y le
añade el bit 0, así que estos bits se conservan.

**Cambio 7 — El bucle de espera.** Sustituye el bloque `/* 3. Start the four ramps ... */`, desde
`t0 = now_us();` hasta la llave que cierra el `while (running > 0 && now_us() - t0 < 2e6)`, por
esto (las dos primeras líneas toman la referencia de CPU; lo que viene después del bucle,
`mmio_write(... CTRL_WORD(0, ...))`, `if (running > 0)` y `usleep`, se queda igual):

```c
    getrusage(RUSAGE_SELF, &ru0);
    cpu0 = cpu_us();
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
    while (running > 0)
    {
        int ready = poll(pfd, NUM_RAMPS, 1000); /* 1 s without interrupts: something is wrong */

        if (ready <= 0)
        {
            printf("%s\n", ready == 0 ? "timeout: no interrupt in 1 s" : "poll failed");
            break;
        }
        wakeups++;
        for (int ch = 1; ch <= NUM_RAMPS; ch++)
        {
            s2mm_chain_t *c = &rx[ch];
            int fd = uio[ch], n = 0;
            uint32_t count, sr;

            if (!(pfd[ch - 1].revents & POLLIN))
                continue;
            if (read(fd, &count, sizeof count) != sizeof count) /* the interrupt counter */
                perror("read uio");
            irqs[ch]++;

            /* Clear the source BEFORE looking at the ring: a packet that completes
               from here on raises the interrupt again, so none is left waiting */
            sr = mmio_read(&mcdma, S2MM_CH_REG(ch, MCDMA_SR));
            mmio_write(&mcdma, S2MM_CH_REG(ch, MCDMA_SR), sr & MCDMA_SR_IRQ_MASK);
            if (sr & MCDMA_SR_ERR_IRQ)
                errors++;

            /* Every completed descriptor, from the next one on (as stream_test) */
            while (pkts[ch] < RUN_PKTS && (c->bd[next[ch]].status & BD_STS_CMPLT))
            {
                int i = next[ch];
                uint32_t sts = c->bd[i].status, sb = c->bd[i].sideband, first, last;
                volatile uint32_t *w = c->buf + i * PKT_WORDS;

                first = w[0];            /* only the first and the last word: */
                last = w[PKT_WORDS - 1]; /* uncached reads are slow */
                if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != (uint32_t)ch || ((sb >> 16) & 0xF) != (uint32_t)(ch - 1) || (first >> 28) != (uint32_t)ch || (last >> 28) != (uint32_t)ch)
                    bad[ch]++;
                if ((sb & 0xFFFF) != (next_tuser[ch] & 0xFFFF))
                    tuser_jumps[ch]++; /* whole packets missing (dropped) */
                next_tuser[ch] = (sb & 0xFFFF) + 1;
                first &= 0x0FFFFFFF;
                last &= 0x0FFFFFFF;
                if (first != next_sample[ch] || last != first + PKT_WORDS - 1)
                    gaps[ch]++; /* samples missing before or inside */
                next_sample[ch] = last + 1;

                s2mm_rearm(&mcdma, ch, c, i); /* the descriptor goes back at once */
                next[ch] = (i + 1) % RING_BDS;
                n++;
                if (++pkts[ch] == RUN_PKTS)
                { /* this ramp is done: stop it, and stop waiting for its interrupts */
                    t_done[ch] = now_us() - t0;
                    mask &= ~(1u << (ch - 1));
                    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
                    pfd[ch - 1].fd = -1; /* poll() skips negative descriptors */
                    running--;
                    if (t_done[ch] > t_end)
                        t_end = t_done[ch];
                }
            }
            if (n > most[ch])
                most[ch] = n;
            uio_enable(fd); /* interrupt on again */
        }
    }
    cpu = cpu_us() - cpu0;
    getrusage(RUSAGE_SELF, &ru1);
```

El cuerpo del `while` interior es el del bucle viejo (revisar el paquete, `s2mm_rearm`, avanzar
`next`), ya puesto arriba **completo**, con tres diferencias respecto al viejo:

- Empieza con `int i = next[ch];` y declara ahí `sts`, `sb`, `first`, `last` y `w` (el `continue`
  del bucle viejo sobra: la condición ya está en el `while`).
- Después de `next[ch] = (i + 1) % RING_BDS;` añade `n++;` (paquetes en esta interrupción).
- En el bloque `this ramp is done`, añade `pfd[ch - 1].fd = -1;` antes de `running--;`: ese canal
  ya no se espera.

Cuidado: si ese `while` queda vacío, `next[ch]` nunca avanza y el programa se cuelga en la primera
interrupción con un núcleo al 100 %.

**Cambio 8 — Resultados.** Sustituye todo desde `/* 4. Results */` hasta el final del archivo
por esto (la línea `ch%d` gana interrupciones; `total` y `CPU` van **después** del bucle de los
canales, una sola vez; se cierran los UIO y los errores cuentan para el `FAIL`):

```c
    /* 5. Results */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        ovf = (mmio_read(&gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFF;
        printf("ch%d: %d/%d packets, done at %.0f us, %d interrupts (up to %d packets each), bad %d, "
               "TUSER jumps %d, gaps %d, last sample %u, ramp overflow %u\n",
               ch, pkts[ch], RUN_PKTS, t_done[ch], irqs[ch], most[ch], bad[ch], tuser_jumps[ch],
               gaps[ch], next_sample[ch] - 1, ovf);
        if (pkts[ch] != RUN_PKTS || bad[ch] || tuser_jumps[ch] || gaps[ch] || next_sample[ch] != (uint32_t)RUN_PKTS * PKT_WORDS)
            failed++;
    }
    dropped_total = mmio_read(&mcdma, S2MM_REG(MCDMA_CPKTDROP));
    printf("total: %d packets, %u bytes in %.0f us = %.0f MB/s, dropped by S2MM %u, error interrupts %d\n",
           NUM_RAMPS * RUN_PKTS, (unsigned)(NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4), t_end,
           NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4 / t_end, dropped_total, errors);
    printf("CPU: %.0f us of %.0f us (%.1f %%), %d wake-ups from poll(), %ld voluntary context switches\n",
           cpu, t_end, 100.0 * cpu / t_end, wakeups, ru1.ru_nvcsw - ru0.ru_nvcsw);
    mcdma_s2mm_print_regs(&mcdma, NUM_RAMPS);

    for (int ch = 1; ch <= NUM_RAMPS; ch++)
        close(uio[ch]);
    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (failed || dropped_total || errors)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
```

<details>
<summary><code>irq_test.c</code> completo (referencia)</summary>

```c
/*
 * irq_test.c - Iteration 3, PetaLinux stage 3: the four PL ramps -> S2MM ch1..4,
 * continuous, like stream_test, but the program SLEEPS until the MCDMA
 * interrupts instead of polling the descriptors.
 *
 * Each channel interrupt (IRQ_F2P[3:0] = GIC 61..64) reaches user space as a
 * UIO device (/dev/uioN, driver uio_pdrv_genirq) named after its node in the
 * overlay (s2mm_ch1..4). The protocol of a UIO interrupt:
 *   - poll()/read() on /dev/uioN block until the interrupt arrives; the kernel
 *     then DISABLES it (the line is level: it stays up until we clear the source).
 *   - We clear the source (SR of the channel), handle the packets, and write 1
 *     to /dev/uioN to enable the interrupt again.
 *
 * Needs the overlay with the s2mm_ch1..4 nodes and uio_pdrv_genirq loaded with
 * of_id=generic-uio (docs/09 section 9.2).
 * Build: make        Run: sudo ./irq_test
 */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "mcdma_user.h"

#define MCDMA_PHYS 0x43C00000u
#define GPIO_PHYS 0x41200000u
#define WINDOW 0x10000u
#define DMA_BYTES (4u << 20)

#define NUM_RAMPS 4
#define RING_BDS 128  /* descriptors (and 2 KB buffers) per channel: 5 ms of margin */
#define RUN_PKTS 2000 /* packets checked per channel */
#define PKT_WORDS 512
#define RAMP_PERIOD 8 /* 80 ns per sample: 50 MB/s per ramp, 200 MB/s in all */
#define COALESCE 8    /* packets per interrupt */

/* The last interrupt comes with packet RUN_PKTS only if COALESCE divides it,
   and the ring must hold the packets of one interrupt with room to spare */
#if RUN_PKTS % COALESCE != 0 || COALESCE > RING_BDS / 2 || COALESCE > 255
#error "COALESCE must divide RUN_PKTS and be at most RING_BDS / 2 (and 255)"
#endif

#define GPIO_DATA 0x00
#define GPIO2_DATA 0x08
#define CTRL_WORD(en, per) ((((uint32_t)(per) & 0xFFFFu) << 16) | ((uint32_t)(en) & 0xFu))

static double now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* CPU time used by this process (user + kernel), in us */
static double cpu_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* Find the UIO device whose name (the node name in the overlay) is `name`
   and open it. The numbers uio0, uio1... depend on the probe order. */
static int uio_open(const char *name)
{
    char path[64], line[64];

    for (int n = 0; n < 16; n++)
    {
        FILE *f;

        snprintf(path, sizeof path, "/sys/class/uio/uio%d/name", n);
        f = fopen(path, "r");
        if (f == NULL)
            continue;
        if (fgets(line, sizeof line, f) == NULL)
            line[0] = '\0';
        fclose(f);
        line[strcspn(line, "\n")] = '\0';
        if (strcmp(line, name) == 0)
        {
            int fd;

            snprintf(path, sizeof path, "/dev/uio%d", n);
            fd = open(path, O_RDWR);
            if (fd < 0)
                perror(path);
            else
                printf("%s: %s\n", name, path);
            return fd;
        }
    }
    fprintf(stderr, "no UIO device named %s (overlay loaded? uio_pdrv_genirq with of_id=generic-uio?)\n", name);
    return -1;
}

/* Enable the interrupt of a UIO device again (the kernel disables it at each one) */
static void uio_enable(int fd)
{
    uint32_t one = 1;

    if (write(fd, &one, sizeof one) != sizeof one)
        perror("write uio");
}

int main(void)
{
    mmio_t mcdma, gpio;
    dmamem_t mem;
    s2mm_chain_t rx[NUM_RAMPS + 1];
    int uio[NUM_RAMPS + 1];       /* file descriptor of /dev/uioN, per channel */
    struct pollfd pfd[NUM_RAMPS]; /* what poll() waits on: pfd[ch - 1] is channel ch */
    int next[NUM_RAMPS + 1] = {0}; /* next descriptor to complete, per channel */
    int pkts[NUM_RAMPS + 1] = {0}, bad[NUM_RAMPS + 1] = {0};
    int tuser_jumps[NUM_RAMPS + 1] = {0}, gaps[NUM_RAMPS + 1] = {0};
    int irqs[NUM_RAMPS + 1] = {0}, most[NUM_RAMPS + 1] = {0}, errors = 0;
    uint32_t next_tuser[NUM_RAMPS + 1] = {0}, next_sample[NUM_RAMPS + 1] = {0};
    double t_done[NUM_RAMPS + 1] = {0};
    uint32_t mask = (1u << NUM_RAMPS) - 1, dropped_total, ovf, cr;
    int running = NUM_RAMPS, failed = 0, wakeups = 0;
    double t0, t_end = 0, cpu0, cpu;
    struct rusage ru0, ru1;

    printf("=== Iteration 3, PetaLinux stage 3: %d PL ramps -> S2MM ch1..%d, ring of %d BDs, "
           "interrupts through UIO (coalescing %d) ===\n",
           NUM_RAMPS, NUM_RAMPS, RING_BDS, COALESCE);
    if (mmio_open(&mcdma, MCDMA_PHYS, WINDOW) || mmio_open(&gpio, GPIO_PHYS, WINDOW) || dmamem_open(&mem, DMA_BYTES))
        return 1;

    /* 1. Ramps stopped, MCDMA reset (this also clears any interrupt left in SR) */
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (mcdma_s2mm_reset(&mcdma))
    {
        printf("MCDMA reset did not finish\n");
        return 1;
    }

    /* 2. One UIO device per channel. Enable its interrupt: a previous run may
          have left it disabled (an interrupt that nobody re-enabled). */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        char name[16];

        snprintf(name, sizeof name, "s2mm_ch%d", ch);
        uio[ch] = uio_open(name);
        if (uio[ch] < 0)
            return 1;
        uio_enable(uio[ch]);
        pfd[ch - 1].fd = uio[ch];
        pfd[ch - 1].events = POLLIN;
    }

    /* 3. One ring per channel, its interrupts on (every COALESCE packets, and
          errors), all its descriptors given to the DMA */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        if (s2mm_chain_init(&rx[ch], &mem, RING_BDS, PKT_WORDS * 4))
            return 1;
        cr = mmio_read(&mcdma, S2MM_CH_REG(ch, MCDMA_CR)) & ~MCDMA_CR_COALESCE_MASK;
        cr |= ((uint32_t)COALESCE << MCDMA_CR_COALESCE_SHIFT) | MCDMA_CR_IOC_IRQ | MCDMA_CR_ERR_IRQ;
        mmio_write(&mcdma, S2MM_CH_REG(ch, MCDMA_CR), cr);
        mcdma_s2mm_start(&mcdma, ch, &rx[ch]);
        printf("ch%d: %d BDs at 0x%08X, buffers at 0x%08X\n", ch, RING_BDS, rx[ch].bd_phys, rx[ch].buf_phys);
    }
    printf("period %d (%d ns per sample), %d packets of %d bytes per channel: ramps alone %d us\n",
           RAMP_PERIOD, RAMP_PERIOD * 10, RUN_PKTS, PKT_WORDS * 4, RUN_PKTS * PKT_WORDS * RAMP_PERIOD / 100);

    /* 4. Start the four ramps together, then sleep in poll() until a channel interrupts */
    getrusage(RUSAGE_SELF, &ru0);
    cpu0 = cpu_us();
    t0 = now_us();
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
    while (running > 0)
    {
        int ready = poll(pfd, NUM_RAMPS, 1000); /* 1 s without interrupts: something is wrong */

        if (ready <= 0)
        {
            printf("%s\n", ready == 0 ? "timeout: no interrupt in 1 s" : "poll failed");
            break;
        }
        wakeups++;
        for (int ch = 1; ch <= NUM_RAMPS; ch++)
        {
            s2mm_chain_t *c = &rx[ch];
            int fd = uio[ch], n = 0;
            uint32_t count, sr;

            if (!(pfd[ch - 1].revents & POLLIN))
                continue;
            if (read(fd, &count, sizeof count) != sizeof count) /* the interrupt counter */
                perror("read uio");
            irqs[ch]++;

            /* Clear the source BEFORE looking at the ring: a packet that completes
               from here on raises the interrupt again, so none is left waiting */
            sr = mmio_read(&mcdma, S2MM_CH_REG(ch, MCDMA_SR));
            mmio_write(&mcdma, S2MM_CH_REG(ch, MCDMA_SR), sr & MCDMA_SR_IRQ_MASK);
            if (sr & MCDMA_SR_ERR_IRQ)
                errors++;

            /* Every completed descriptor, from the next one on (as stream_test) */
            while (pkts[ch] < RUN_PKTS && (c->bd[next[ch]].status & BD_STS_CMPLT))
            {
                int i = next[ch];
                uint32_t sts = c->bd[i].status, sb = c->bd[i].sideband, first, last;
                volatile uint32_t *w = c->buf + i * PKT_WORDS;

                first = w[0];            /* only the first and the last word: */
                last = w[PKT_WORDS - 1]; /* uncached reads are slow */
                if ((sts & BD_STS_ERR) || (sts & (BD_STS_SOF | BD_STS_EOF)) != (BD_STS_SOF | BD_STS_EOF) || (sts & BD_STS_LEN) != PKT_WORDS * 4 || (sb >> 24) != (uint32_t)ch || ((sb >> 16) & 0xF) != (uint32_t)(ch - 1) || (first >> 28) != (uint32_t)ch || (last >> 28) != (uint32_t)ch)
                    bad[ch]++;
                if ((sb & 0xFFFF) != (next_tuser[ch] & 0xFFFF))
                    tuser_jumps[ch]++; /* whole packets missing (dropped) */
                next_tuser[ch] = (sb & 0xFFFF) + 1;
                first &= 0x0FFFFFFF;
                last &= 0x0FFFFFFF;
                if (first != next_sample[ch] || last != first + PKT_WORDS - 1)
                    gaps[ch]++; /* samples missing before or inside */
                next_sample[ch] = last + 1;

                s2mm_rearm(&mcdma, ch, c, i); /* the descriptor goes back at once */
                next[ch] = (i + 1) % RING_BDS;
                n++;
                if (++pkts[ch] == RUN_PKTS)
                { /* this ramp is done: stop it, and stop waiting for its interrupts */
                    t_done[ch] = now_us() - t0;
                    mask &= ~(1u << (ch - 1));
                    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(mask, RAMP_PERIOD));
                    pfd[ch - 1].fd = -1; /* poll() skips negative descriptors */
                    running--;
                    if (t_done[ch] > t_end)
                        t_end = t_done[ch];
                }
            }
            if (n > most[ch])
                most[ch] = n;
            uio_enable(fd); /* interrupt on again */
        }
    }
    cpu = cpu_us() - cpu0;
    getrusage(RUSAGE_SELF, &ru1);
    mmio_write(&gpio, GPIO_DATA, CTRL_WORD(0, RAMP_PERIOD));
    if (running > 0)
        t_end = now_us() - t0; /* timeout: some channel did not finish */
    usleep(2000);              /* each ramp ends its packet: it lands in a free descriptor */

    /* 5. Results */
    for (int ch = 1; ch <= NUM_RAMPS; ch++)
    {
        ovf = (mmio_read(&gpio, GPIO2_DATA) >> (8 * (ch - 1))) & 0xFF;
        printf("ch%d: %d/%d packets, done at %.0f us, %d interrupts (up to %d packets each), bad %d, "
               "TUSER jumps %d, gaps %d, last sample %u, ramp overflow %u\n",
               ch, pkts[ch], RUN_PKTS, t_done[ch], irqs[ch], most[ch], bad[ch], tuser_jumps[ch],
               gaps[ch], next_sample[ch] - 1, ovf);
        if (pkts[ch] != RUN_PKTS || bad[ch] || tuser_jumps[ch] || gaps[ch] || next_sample[ch] != (uint32_t)RUN_PKTS * PKT_WORDS)
            failed++;
    }
    dropped_total = mmio_read(&mcdma, S2MM_REG(MCDMA_CPKTDROP));
    printf("total: %d packets, %u bytes in %.0f us = %.0f MB/s, dropped by S2MM %u, error interrupts %d\n",
           NUM_RAMPS * RUN_PKTS, (unsigned)(NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4), t_end,
           NUM_RAMPS * RUN_PKTS * PKT_WORDS * 4 / t_end, dropped_total, errors);
    printf("CPU: %.0f us of %.0f us (%.1f %%), %d wake-ups from poll(), %ld voluntary context switches\n",
           cpu, t_end, 100.0 * cpu / t_end, wakeups, ru1.ru_nvcsw - ru0.ru_nvcsw);
    mcdma_s2mm_print_regs(&mcdma, NUM_RAMPS);

    for (int ch = 1; ch <= NUM_RAMPS; ch++)
        close(uio[ch]);
    dmamem_close(&mem);
    mmio_close(&gpio);
    mmio_close(&mcdma);
    if (failed || dropped_total || errors)
    {
        printf("FAIL\n");
        return 1;
    }
    printf("PASS\n");
    return 0;
}
```

</details>

**Paso 15 — Compilar y correr.** Copia la carpeta (Git Bash, raíz del repo):

```bash
scp -O -r Linux/mcdma_user petalinux@192.168.1.16:~/
```

En la placa:

```bash
cd ~/mcdma_user
touch *
make
grep s2mm /proc/interrupts
sudo ./irq_test
grep s2mm /proc/interrupts
```

### Salida esperada (predicción)

- `s2mm_ch1: /dev/uioN` ... para los 4, y los anillos en las mismas direcciones que `stream_test`.
- **4 × 2000/2000**, bad 0, TUSER jumps 0, gaps 0, last sample 1023999, overflow 0, **dropped 0**,
  error interrupts 0, PASS.
- **Done** ≈ 81 950 µs como `stream_test`, quizá unas decenas de µs más (el último paquete se ve
  cuando el programa despierta, no al instante).
- **250 interrupciones por canal** (2000 / 8), cada una con **hasta 8 paquetes**; alguna puede
  traer más si llega mientras el programa todavía atiende la anterior.
- **CPU: lejos del 100 %** de `stream_test`. Mi estimación es **20–40 %**, pero con poca
  confianza: cada interrupción cuesta la entrada al kernel, despertar al proceso, tres llamadas al
  sistema (`poll`, `read`, `write`) y revisar 8 paquetes en memoria sin caché (~2 µs cada uno en
  Vitis). En Vitis, con el mismo coalescing, eran 20,6 %.
- **Wake-ups menos que interrupciones**: las 4 rampas arrancan juntas y van al mismo ritmo, así que
  sus interrupciones llegan casi a la vez y un `poll()` puede devolver varios canales listos.
- `CR 0x000801A1` en los 4 canales (coalescing 8, bit 8 de fábrica, `Err` 0x80, `IOC` 0x20,
  `Fetch` 1); en el `SR`, el bit 5 (`IOC`) en 0: la última interrupción la borró el programa.
- En `/proc/interrupts`, los cuatro contadores **+250**.

### Resultado en la placa (PYNQ-Z1, PetaLinux 2022.2)

`make` sin warnings (gcc de la imagen). PASS a la primera:

```
s2mm_ch1: /dev/uio0   ...   s2mm_ch4: /dev/uio3
ch1: 2000/2000 packets, done at 81966 us, 250 interrupts (up to 9 packets each), bad 0, TUSER jumps 0, gaps 0, last sample 1023999, ramp overflow 0
ch2: 2000/2000 packets, done at 81981 us, 250 interrupts (up to 9 packets each), ...
ch3: 2000/2000 packets, done at 81996 us, 250 interrupts (up to 9 packets each), ...
ch4: 2000/2000 packets, done at 82016 us, 250 interrupts (up to 10 packets each), ...
total: 8000 packets, 16384000 bytes in 82016 us = 200 MB/s, dropped by S2MM 0, error interrupts 0
CPU: 22592 us of 82016 us (27.5 %), 499 wake-ups from poll(), 250 voluntary context switches
S2MM: CCR 0x00010101  CSR 0x00000000  CHEN 0x0000000F  ERR 0x00000000  dropped (total) 0
ch1: CR 0x000801A1  SR 0x00060100      (ch2, ch3 igual; ch4 SR 0x00050100)
PASS
```

`/proc/interrupts`: de 0 a **250** en los cuatro, todas en la columna del CPU0.

| | Vitis (IRQ) | PetaLinux, polling (`stream_test`) | **PetaLinux, UIO (`irq_test`)** |
|---|---|---|---|
| Fin del último canal | 82 000 µs | 81 949 µs | **82 016 µs** |
| Interrupciones por canal | 250 | — | **250** |
| CPU durante la corrida | 20,6 % | ~100 % (un núcleo) | **27,5 %** |
| Descartados / perdidas | 0 / 0 | 0 / 0 | **0 / 0** |

- **La CPU baja de ~100 % a 27,5 %** (22,6 ms de 82 ms), dentro de la predicción (20–40 %) y cerca
  del 20,6 % de Vitis sin sistema operativo: cada interrupción cuesta ~90 µs de CPU repartidos entre
  4 canales (~23 µs por interrupción y canal; Vitis ~17 µs).
- **250 interrupciones exactas** (2000 / 8): las cuenta el hardware, no el programa; lo confirma
  `/proc/interrupts`. El GIC las manda todas al CPU0 (la afinidad por defecto).
- **`up to 9/10 packets`**: mientras el programa atendía una interrupción llegó uno más y lo recogió
  en el mismo recorrido; la siguiente interrupción trae entonces 7. Ninguno se pierde.
- **499 wake-ups pero solo 250 veces dormido**: las 4 rampas van sincronizadas, sus interrupciones
  llegan en ráfaga cada ~328 µs (8 paquetes × 41 µs). El proceso **duerme una vez por ráfaga**; los
  otros `poll()` vuelven al instante porque otro canal ya está listo (~2 canales por `poll()`).
- **Fin ~50 µs más tarde** que el polling: el último paquete se ve al despertar, y los canales se
  atienden uno tras otro (81 966 → 82 016 µs, ~15 µs cada uno).
- **`CR 0x000801A1`** como se predijo. **`SR 0x00060100`**: `IOC` (bit 5) en 0, la última la borró
  el programa; `[23:16]` = 6 (5 en ch4) son, probablemente, los paquetes que faltan para la
  siguiente interrupción: las rampas hicieron 2 paquetes más (3 la ch4, que se paró la última)
  antes de pararse, y cayeron en BDs libres (0 descartados). Vitis dejaba el mismo 6.

### Experimento G: cuánto coalescing

Cambia `COALESCE` y vuelve a compilar (`make`):

| `COALESCE` | Interrupciones por canal | CPU |
|---|---|---|
| 1 | hasta 2000 (menos si se juntan: mientras el programa atiende una, los paquetes que llegan quedan para el siguiente recorrido) | la más alta |
| 8 | 250 | la de arriba |
| 40 | 50 | la más baja |

Con `COALESCE` 1 es una interrupción cada ~10 µs entre los 4 canales; si Linux no llega a
tiempo, no se pierde nada: el siguiente recorrido del anillo recoge todos los paquetes
completos (lo dirá `up to N packets each`). Con 128 BDs hay 5 ms de margen por canal.

#### Resultado en la placa

Los tres, PASS (0 descartados, 0 perdidas, `last sample 1023999`):

| `COALESCE` | IRQs por canal (programa; `/proc/interrupts` +1) | Paquetes por IRQ (máx.) | CPU | Veces dormido | Wake-ups | Fin del último | `SR` al final |
|---|---|---|---|---|---|---|---|
| 1 | 1989 / 1720 / 1590 / 1430 | 3 | **100 %** | **1** | 2058 | 81 985 µs | `0x00010120` |
| 8 | 250 / 250 / 250 / 250 (+0) | 9–10 | 27,5 % | 250 | 499 | 82 016 µs | `0x00060100` (ch4 `0x00050100`) |
| 40 | 50 / 50 / 50 / 50 (+0) | 42–45 | **13,2 %** | 50 | 99 | 82 137 µs | `0x00260100` .. `0x00220100` |

- **Coste de una interrupción en Linux.** Con 8 y 40: 1000 × (8*p* + *f*) = 22,6 ms y
  200 × (40*p* + *f*) = 10,9 ms → **~15 µs fijos por interrupción** (despertar al proceso, `poll`,
  `read`, `write`) y **~1 µs por paquete** (revisarlo y re-armarlo). En Vitis eran ~1,7 µs fijos: la
  diferencia es el precio del sistema operativo. Los ~8 ms de los 8000 paquetes no se quitan con
  ningún coalescing: el suelo es ~10 % de CPU. (La CPU medida es la del proceso; el *handler* del
  kernel no entra.)
- **`COALESCE` 1: Linux no da abasto, y no pierde nada.** Una interrupción cada ~10 µs con ~15 µs
  fijos cada una: el proceso **no se durmió nunca** (1 vez en 2058 vueltas) y usó el 100 %, como el
  polling pero pagando las llamadas al sistema. Aun así, 0 pérdidas: cada recorrido recoge todos los
  BDs completos (hasta 3) y el anillo da 5 ms de margen. **Interrumpir por paquete sale peor que el
  polling.**
- **Menos de 2000 interrupciones, y menos cuanto más alto el canal.** `IOC` es un bit, no un
  contador: varios paquetes que terminan antes de que el programa lo borre son **una** interrupción.
  El programa atiende 1 → 4 en cada vuelta: el ch4 se borra el último y junta más (1430). El kernel
  cuenta **una más por canal**: la del paquete que la rampa termina tras pararse, cuando el programa
  ya no espera; queda marcada en el `SR` final (`IOC`, bit 5).
- **`COALESCE` 40: más latencia.** Revisar 40+ paquetes lleva ~45 µs por canal, uno tras otro: los
  cuatro terminan escalonados ~47 µs (81 999 → 82 137 µs), y en ese tiempo llegan más (42–45 por
  interrupción).
- **El campo `SR[23:16]` es una cuenta atrás** hasta la siguiente interrupción: 0x26/0x24/0x23/0x22
  = 40 − 2/4/5/6, los paquetes que cada rampa hizo después del 2000 (más cuanto más tarde se paró
  el canal). Con `COALESCE` 8 era 8 − 2 = 6; con 1, 1 (recargado tras la última).
- **Conclusión:** en Linux el coalescing es lo que hace que las interrupciones valgan la pena; un
  valor de 8–40 deja la mayor parte de un núcleo libre a cambio de 50–200 µs de latencia.

## Checklist

- [x] Librería probada en PYNQ (`docs/08`: etapa 1, etapa 2 y exp. F).
- [x] Reconocimiento A (SD desde el PC): PetaLinux 2022.2, FPGA Manager, `pl.dtbo` de otro diseño con `zocl`.
- [ ] Reconocimiento B (proyecto y herramientas de PetaLinux): en el PC de casa no hay WSL ni VM.
- [x] Reconocimiento C (placa arrancada con PetaLinux): `gcc`, `/dev/mem` libre, CMA 16 MB,
      XRT 2.14 + `zocl.ko`, FPGA Manager con overlays, UIO como módulo. Sin rebuild.
- [x] Etapa 1 en PetaLinux: `fpgautil` + overlay propio, `ramp_test` sin cambios: PASS, 4105 µs,
      memoria en `0x1F100000`.
- [x] Etapa 2 en PetaLinux: `stream_test` sin cambios: PASS, 16 MB, 0 descartados, 81 949 µs.
- [x] Etapa 3 en PetaLinux: UIO para las IRQ (GIC 61..64), `irq_test` con `poll()`: PASS, 250 IRQs
      por canal, CPU 27,5 % (polling ~100 %), 82 016 µs.
- [x] Experimento G: `COALESCE` 1 / 8 / 40 → CPU 100 / 27,5 / 13,2 %; ~15 µs fijos por IRQ + ~1 µs
      por paquete; con 1 el proceso no duerme nunca (peor que polling), sin pérdidas.
