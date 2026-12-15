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

## 9.1 Etapa 1 en PetaLinux: la rampa, sin reconstruir la imagen

Mismo programa que la etapa 1 de [08_linux_c.md](08_linux_c.md) (`ramp_test`) y misma librería,
**sin cambiar una línea**. Lo único nuevo es cómo se carga el diseño:

| | PYNQ | PetaLinux (esta SD) |
|---|---|---|
| Bitstream | `Overlay("mcdma_ramp.bit")` (Python) | `fpgautil` con un **`.bit.bin`** (sin cabecera, bytes invertidos) |
| Device tree del PL | lo genera PYNQ desde el `.hwh` | un **overlay** nuestro, `mcdma_ramp.dtsi`, compilado en la placa con `dtc` |
| Memoria DMA | XRT (`zocl`, ya cargado por PYNQ) | XRT 2.14: `zocl` se activa con el nodo `xlnx,zocl` del overlay |

### Los archivos (ya están en el repo)

- **`Products/petalinux/mcdma_ramp.bit.bin`**: el bitstream del XSA `962B830`, convertido con
  `bootgen -process_bitstream bin`. Mide 4 045 568 bytes, igual que el `hardware_wrapper.bit.bin`
  que trae la imagen. Si cambia el XSA, se regenera con `./Linux/petalinux/make_bitbin.sh` (Git
  Bash, en el PC).
- **`Linux/petalinux/mcdma_ramp.dtsi`**: el overlay, con la misma estructura que el `base.dtbo` de
  la imagen:
  - `&fpga_full`: el nombre del bitstream que carga el FPGA Manager;
  - `&amba`: **FCLK0 a 100 MHz** (`xlnx,fclk`) y el nodo **`zocl`** (crea `/dev/dri/renderD128`,
    que es lo que abre `xrtDeviceOpen(0)`).

  **No lleva nodos para el MCDMA ni el GPIO**: el programa los usa por `/dev/mem`, y así ningún
  driver del kernel los toma (el kernel trae `xilinx_dma`). Compila sin warnings con el `dtc` 1.6.1
  de la placa (probado por la UART).
- **`Linux/petalinux/hp_ports.py`**: lee el ancho de los puertos HP del PS (ver abajo).

**Por qué mirar los puertos HP.** El ancho de HP0 (32 o 64 bits) no está en el bitstream: lo
programa el FSBL de `BOOT.BIN` con los valores del diseño **con el que se hizo la imagen**, no los
nuestros. Nuestro S2MM escribe en HP0 a **64 bits**; si el FSBL dejó HP0 en 32 bits, los datos
saldrían mal. Es el bit 0 de `AFI_RDCHAN_CTRL` / `AFI_WRCHAN_CTRL` (`0xF8008000` / `0xF8008014`):
1 = 32 bits.

### Paso 1 — Copiar a la placa (PC, Git Bash, raíz del repo)

```bash
scp Products/petalinux/mcdma_ramp.bit.bin Linux/petalinux/mcdma_ramp.dtsi Linux/petalinux/hp_ports.py petalinux@192.168.1.16:~/
```

```bash
scp -r Linux/mcdma_user petalinux@192.168.1.16:~/
```

La contraseña la escribes tú. Si cambia la IP de la placa, mírala por la UART con `ip -4 addr`.

### Paso 2 — Cargar el diseño (placa, por `ssh petalinux@192.168.1.16` o por la UART)

```bash
cd ~
dtc -@ -I dts -O dtb -o mcdma_ramp.dtbo mcdma_ramp.dtsi
sudo python3 hp_ports.py
sudo fpgautil -b mcdma_ramp.bit.bin -o mcdma_ramp.dtbo
cat /sys/class/fpga_manager/fpga0/state
ls /dev/dri || sudo modprobe zocl
ls /dev/dri
dmesg | tail -15
```

Qué espero:

- **`hp_ports.py`**: `HP0 ... 64-bit` en las dos columnas. Si sale **32-bit**, corre
  `sudo python3 hp_ports.py --fix` (con las rampas paradas, que es como quedan al cargar) antes
  del paso 3. Es una predicción: no sé cómo usaba HP0 el diseño viejo.
- **`fpgautil`**: `BIN FILE loaded through FPGA manager successfully` y que se aplicó el overlay.
  Copia el `.bit.bin` a `/lib/firmware`, que es donde lo busca `firmware-name`.
- **`state`**: `operating` (antes era `unknown`).
- **`/dev/dri`**: `card0` y `renderD128`. Si `ls` falla la primera vez, el `modprobe zocl` lo
  resuelve (`zocl.ko` está en `/lib/modules/.../extra`).
- En `dmesg`, las líneas del FPGA Manager y de `zocl` (`[drm] Initialized zocl ...`).

### Paso 3 — Compilar y correr (placa)

```bash
cd ~/mcdma_user
touch *
make
sudo ./ramp_test
```

El `touch` es por la fecha: la placa cree que es 2018, los archivos copiados son de 2026 y `make`
avisaría de *clock skew*.

Salida esperada: la misma que en PYNQ ([08_linux_c.md](08_linux_c.md), etapa 1), con estas
diferencias previstas:

- **`DMA memory (CMA through XRT): phys 0x1F......`**: la CMA de esta imagen son 16 MB en
  `0x1F000000`. Los 4 MB del programa caben.
- **~4100 µs**, `8/8`, `STATUS 0x8C000800`, `TID 1 TDEST 0 TUSER 0..7`, `gaps 0`, 1 descartado,
  `CSR Idle`, `SR 0x00010131`: es el mismo hardware y el mismo código.
- En `dmesg` puede salir el aviso de `zocl` `Allocating BO from CMA for invalid or unused memory
  index[0]`, como en PYNQ: normal.

Si eso pasa, `sudo ./stream_test` (etapa 2, 4 rampas en continuo, ~1 MB de CMA) debería dar lo
mismo que en PYNQ: 4 × 2000 paquetes, 0 descartados, ~81 930 µs.

### Si algo falla

| Síntoma | Causa probable | Qué hacer |
|---|---|---|
| `fpgautil`: firmware no encontrado | `firmware-name` distinto del nombre del archivo | Los dos deben ser `mcdma_ramp.bit.bin` |
| `xrtDeviceOpen(0) failed` | `zocl` no se cargó: no hay `/dev/dri` | `sudo modprobe zocl` y mirar `dmesg` |
| `xrtBOAlloc(...) failed` | El `zocl` 2.14 no reparte memoria sin un `xclbin` cargado (en PYNQ, `Overlay` carga uno) | Plan B sin rebuild: reservar los últimos MB de la DDR con `mem=` en un `uEnv.txt` de la SD y usar esa zona por `/dev/mem` (una capa `petalinux_mem.c`) |
| Datos mal (`bad`, `wrong channel`) con status bien | HP0 en 32 bits | `sudo python3 hp_ports.py --fix` |
| Se cuelga al leer registros | El PL no está programado o FCLK0 parado | Mirar `state` y el `dmesg` del FPGA Manager |

Para quitar el diseño: `sudo fpgautil -R`. Al reiniciar la placa también se pierde: hay que
repetir el paso 2.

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
- [ ] Etapa 1 en PetaLinux: `fpgautil` + overlay propio, `ramp_test` sin cambios.
