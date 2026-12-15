# Instrucciones para Claude en este repo

Proyecto de aprendizaje: **AXI MCDMA** (DMA multicanal, 4 canales TX + 4 canales RX) en la
**PYNQ-Z2** (`xc7z020clg400-1`), con Vivado/Vitis **2022.2**, Hog (submódulo, v10.58.0),
primero en Vitis bare-metal y luego en PYNQ (Python).

Es la continuación de `C:\GitHub\PYNQ_DmaScatterGatter_prj`
(https://github.com/fabioc9675/PYNQ_DmaScatterGatter_prj), que ya está terminado: AXI DMA en modo SG,
3 etapas en Vitis y 3 en PYNQ, todas verificadas en la placa. **Úsalo como referencia** de
estructura, estilo de las guías y código (`docs/03_vitis_baremetal.md`, `docs/04_pynq.md`,
`Vitis/dma_sg_app/src/main.c`, `PYNQ/dma_sg.ipynb`).

## Cómo trabajamos (metodología)

- **Idioma:** conversación y documentos en **español**. **Mensajes de commit, tags y PRs en
  inglés.**
- **Rama:** se trabaja en **`devFabian`**, nunca en `main`. Haz commit cuando el usuario lo pida
  o al cerrar una etapa verificada en la placa; **push solo cuando el usuario lo pida**.
- **Hardware:** el usuario hace el block design **él mismo** en la GUI. Claude guía paso a paso
  (`docs/02_block_design.md`), revisa cada paso cuando el usuario lo reporta (capturas, `.bd`,
  logs, Address Editor) y no crea ni edita el `.bd`.
- **HDL en VHDL.** El top es el wrapper VHDL del BD, versionado en su lugar:
  `BD/mcdma_bd/hdl/mcdma_bd_wrapper.vhd` (desbloqueado en `.gitignore`), listado en Hog con
  `top=mcdma_bd_wrapper`.
- **Código por etapas en la guía:** el usuario no quiere pensar el código: Claude escribe en
  `docs/` el código C (o Python) **listo para copiar, por etapas y por cambios numerados**
  ("Cambio 1 — …, pega esto debajo de …"), con la salida esperada y el archivo completo de
  referencia en un `<details>`. **El usuario lo escribe** en `main.c` / el notebook. Claude no
  edita sus archivos fuente salvo que lo pida explícitamente.
- **Verificar antes de entregar:** compilar el código C de referencia con el toolchain de Vitis
  (`arm-none-eabi-gcc -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard -specs=Xilinx.spec`,
  `lscript.ld`, `-lxil`) y probar el Python contra un modelo simulado del DMA cuando no hay placa.
  Decir siempre qué se probó y qué no.
- **Las etapas se cierran con la salida real de la placa**: el usuario pega la salida de la UART
  o del notebook; Claude la interpreta, marca el checklist de la guía y hace commit.

## Entorno: no tocar nada fuera del repo

- **Nunca** modificar la instalación de Xilinx, el perfil de Vivado (`%APPDATA%`) ni variables de
  entorno de Windows. Todo lo necesario vive en el repo.
- El shell del usuario es **Git Bash**. Indica siempre en qué shell va cada comando.
- Vivado por línea de comandos con **`./hog.sh`** (pone Vivado 2022.2 en el PATH solo para su
  proceso y carga `tcl/vivado_init.tcl`, que registra `boards/`):
  - `./hog.sh CREATE mcdma`
  - `./hog.sh WORKFLOW -recreate mcdma` (bitstream + XSA; el hook `Top/mcdma/post-bitstream.tcl`
    copia el XSA a `Products/mcdma_bd_wrapper.xsa`).
- **Pregunta quién corre Vivado** antes de lanzar un build: si el usuario tiene la GUI o un
  WORKFLOW abiertos sobre `Projects/mcdma`, dos procesos chocan (`Failed to remove directory
  mcdma.runs`). Normalmente el usuario corre los builds y pega el log.
- Hog: commit antes del WORKFLOW (si no, versión 0); cierra la GUI antes de `-recreate`;
  **nunca** `source Hog/Tcl/launch.tcl` desde la GUI (llama a `exit`). Las listas `.src` y
  `hog.conf` se regeneran con los botones de Hog en la GUI.
- Vitis classic 2022.2 por XSCT con el wrapper **`Vitis/xsct.sh`** (busca Vitis en `/c/Xilinx` o
  `/d/Xilinx`, o `XILINX_ROOT`; lanza `xsct.bat`, nunca `xsct`, con PATH corto solo para ese
  proceso; no existe `-nodisp`). `./xsct.sh platform.tcl` → `./xsct.sh app.tcl` → compilar con
  `./xsct.sh -eval "setws .; app build -name mcdma_app"` → `./xsct.sh run.tcl` (JTAG, UART 115200).
  **Sin el wrapper `app build` se cuelga** si el PATH de Windows es largo: el servidor Eclipse corre
  `which sdscc`, no lee su stderr (`no sdscc in (<PATH>)`) y, si pasa de ~4 KB de pipe, se
  bloquean los dos (queda un `eclipse.exe` + `which.exe`). Vitis añade ~1,7 KB al PATH. Diagnóstico
  hecho en el PC de casa (Vitis en `D:\Xilinx`) con `jcmd Thread.print`; ver `Vitis/README.md`.
- PYNQ: `./PYNQ/get_overlay.sh` extrae `mcdma.bit` + `mcdma.hwh` del XSA a `Products/pynq/`;
  se copian a `~/jupyter_notebooks/mcdma/` en la placa (usuario `xilinx`). La placa tiene
  PYNQ 3.x.

## Lecciones del proyecto SG que aplican aquí

- El **coalescing cuenta paquetes** (descriptores con EOF), no descriptores. Si un paquete ocupa
  varios descriptores y el umbral es mayor que el número de paquetes, la interrupción nunca llega.
- `XAxiDma_BdGetSts` enmascara la longitud; para bytes usa `GetActualLength`. Revisa en el driver
  (`C:\Xilinx\Vitis\2022.2\data\embeddedsw\XilinxProcessorIPLib\drivers\mcdma_v1_7`) qué devuelve
  cada macro antes de escribir la salida esperada.
- Caché: *flush* de buffers TX y descriptores antes de arrancar; *invalidate* de RX y
  descriptores antes de leerlos.
- PYNQ: no usar `ol.<ip>` del DMA (carga el driver de PYNQ, solo modo simple); ir con `MMIO` y
  `ol.ip_dict[...]["phys_addr"]`. En `ip_dict` el PS no tiene `phys_addr`. `pynq.Interrupt`
  necesita un `axi_intc`; con interrupciones directas a `IRQ_F2P` en PYNQ se hace polling.
  `loaded.xclbin` lo genera PYNQ (ignorado en `PYNQ/.gitignore`).

## Diseño de este proyecto

- BD `mcdma_bd`: ZYNQ7 PS (HP0 64 bits, FCLK0 100 MHz, IRQ_F2P), **AXI MCDMA** (axi_mcdma v1.1;
  el usuario lo eligió en lugar del multicanal heredado del AXI DMA) con 4 MM2S + 4 S2MM,
  length width 23, datos 32 bits, scheduler WRR, interrupciones por canal.
- Loopback `M_AXIS_MM2S → AXIS Data FIFO (1024) → S_AXIS_S2MM`; la FIFO **debe propagar `TDEST`**
  (4 bits), además de TLAST, TID (8) y TUSER (16).
- Interrupciones: Concat de 8 → `IRQ_F2P[7:0]`: mm2s_ch1..4 = GIC 61..64, s2mm_ch1..4 = 65..68.
- Teoría y offsets (registros comunes/por canal, descriptor con SOF/EOF en bits 31/30, sideband
  con TDEST en RX) en `docs/00_teoria_mcdma.md`, verificados contra `xmcdma_hw.h`.

## Estado

- [x] Repo creado (main + `v0.0.0` + `devFabian`), `./hog.sh CREATE mcdma` probado.
- [x] `docs/00_teoria_mcdma.md`, `docs/01_entorno_hog.md`, `docs/02_block_design.md`.
- [x] Block design `mcdma_bd` (hecho por el usuario; revisado: MCDMA 4+4, FIFO TDEST 4/TID 8/TUSER 16, IRQ 61..68, MCDMA en `0x43C0_0000`).
- [x] Bitstream + XSA: build limpio `mcdma-v0.0.1-FDEF818` (WNS +1.01 ns, 12 % LUT), `Products/mcdma_bd_wrapper.xsa`.
- [x] Guía Vitis por etapas (`docs/03_vitis_baremetal.md`): 1 canal → 4 canales por polling →
      interrupciones por canal → scheduler/carga desigual.
  - [x] Etapa 1 (canal 1, polling) verificada en la placa: 8/8, `TDEST 0`, `TID 1`, `TUSER 0..7`.
        `TDEST` = canal − 1. `XMcDma_BdGetSts`/`TxBdGetSts` no enmascaran (estado + bytes); STATUS
        RX en 0x18, TX en 0x1C. `ChanSubmit` solo escribe la longitud: SOF/EOF y sideband después,
        y *flush* del BD. Para compilar fuera de Vitis, `Xilinx.spec` está en `mcdma_app/src/`.
  - [x] Etapa 2 (4 canales, polling) verificada en la placa: 4×8/8, cada RX con `TID` = canal y
        `TDEST` = canal − 1, `CHEN = 0xF`, 0 errores. La guía genera cada etapa como cambios
        numerados sobre la anterior; el `main.c` del usuario tiene llaves estilo Allman (su editor),
        así que los cambios se describen por bloque/función, no por texto exacto.
  - [x] Etapa 3 (IRQ por canal, coalescing 4) verificada: 2 IRQs por canal y dirección, CR
        `0xFF0400A1`/`0xFF0401A1`, SR con Delay=1 (vence aunque su IRQ esté apagada). GIC por nivel
        (`0x1`), `XMcdma_ChanIntrHandler` con el canal como argumento. El CCR no copia al CR.
        Experimento hecho: umbral 16 → TIMEOUT 0 IRQs; con DELAY_MASK → 1 IRQ por canal (CR 0xFF1000E1).
  - [x] Etapa 4 (WRR + carga desigual): experimento A verificado (`1 1 1 1` de arranque: el scheduler
        decide al leer descriptores, que van por delante de los datos; luego RR; ~53 µs/16 KB ≈ 306 MB/s).
        B (peso 4): ch1 saca sus 8 paquetes solo en el arranque (444 µs); la ventaja crece con el peso,
        no es cola fija. B2 (16 paquetes/canal): `2 3 4 1 1 1 1`, ch1 con 4/7 del stream. C y D opcionales. WRR según el HDL del IP:
        peso 1..15 en TX_WRR (0x18, 4 bits/canal, reset 0x11111111), cuenta **paquetes** (SOF),
        recarga por ronda; solo entran canales activos al empezar la ronda. Paquetes de 16 KB,
        coalescing 1 y log de llegadas en el handler RX; experimentos A–D con `Weight[]`/`NumPkts[]`.
- [x] Guía PYNQ (`docs/04_pynq.md`) verificada en la placa; notebook en `PYNQ/mcdma.ipynb`: guía escrita (3 etapas, 7 celdas; probada contra un
      modelo simulado del MCDMA en el PC, falta la placa). `run_loopback({canal: paquetes}, bytes,
      weights)` sirve para todas las etapas y libera la CMA al final.
  - [x] Etapa 1 PYNQ verificada: tras el reset CCR 0x00010000/0x00010100 (valor de reset, no copia del CR),
        **CHEN = 0x1** (canal 1 habilitado de reset), TX_WRR 0x11111111, SR bit 0 = 1 (probablemente Idle).
  - [x] Etapa 2 PYNQ verificada: canal 1, 8 RX `0x8C000400`, TID 1 TDEST 0 TUSER 0..7, mismos CR/SR que Vitis;
        2,6 ms de latencia de Python (MMIO + invalidate) para 8 KB.
  - [x] Etapa 3 PYNQ celda 6 (4 canales) verificada; cada `invalidate()`+lectura cuesta ~250 µs (resolución del polling).
  - [x] Celda 7 (WRR peso 4, 16×64 KB/canal): ch1 termina en 5,3 ms de 15,3; 273 MB/s con polling.
- [x] **Iteración 2 (cerrada):** rampas generadas en el PL → S2MM → PS. Guía `docs/05_rampas_pl.md`.
      Intento previo del usuario (`C:\GitHub\mcdma_linux_test`): `axis_ramp.vhd` nunca bajaba
      `tlast_reg` y tenía `TVALID` fijo a 1. Diseño acordado:
      - Proyecto Hog **nuevo** `Top/mcdma_ramp` (BD `mcdma_ramp_bd`, XSA
        `Products/mcdma_ramp_bd_wrapper.xsa`); `mcdma` queda intacto. Todo a FCLK0 100 MHz.
      - MCDMA **solo S2MM** (4 canales), IRQ `s2mm_ch1..4` → `IRQ_F2P[3:0]` = **GIC 61..64**.
      - `src/axis_ramp.vhd` (lo escribe el usuario desde la guía; module reference): generics
        `CHANNEL`, `PKT_WORDS` (512); `TDATA` = canal[31:28] & muestra[27:0] continua,
        `TUSER` = nº de paquete, `TDEST` = canal − 1, `TID` = canal; ADC: muestra cada `periodo`
        ciclos, si la salida está llena se pierde y cuenta `overflow` (8 bits, satura). Enable
        arranca de cero; al quitarlo termina el paquete. `ctrl` = 32 bits del GPIO:
        `[3:0]` enables, `[31:16]` periodo.
      - Testbench `sim/tb_axis_ramp.vhd` + `sim/run_tb_axis_ramp.sh` (xsim 2022.2): PASS; detecta
        los mutantes TLAST pegado y salida sin respetar TREADY.
      - Rampa → **AXIS Data FIFO 2048 en modo paquete** (si no, una rampa lenta retiene el switch
        hasta su TLAST y las otras se desbordan) → **AXI4-Stream Switch 4:1**. Trampas vistas en el
        HDL del switch: `M00` acepta por defecto solo `TDEST` 0..0 (el resto se descarta por decode
        error) → High TDEST 0x3; por defecto arbitra cada palabra → ARB_ON_TLAST Yes, MAX_XFERS 0.
      - AXI GPIO dual: ch1 salida → `ctrl` de las 4 rampas; ch2 entrada ← Concat de los 4 `overflow`.
      - Etapas Vitis (guía `docs/06_…`, cuando haya bitstream): 1 rampa → 4 rampas → streaming
        continuo con anillo de descriptores, bajando el periodo hasta ver overflow (stream ≤ 400 MB/s).
  - [x] HW: `axis_ramp.vhd` del usuario simulado (TEST PASSED); BD revisado en el `.bd`/`.xci`
        (la automatización dejó un solo AXI Interconnect 3×3 a 64 bits también para SG/S2MM → HP0:
        aceptado; el High TDEST quedó en 0 la primera vez, corregido). Build
        `mcdma_ramp-v0.0.0-23357BA-dirty` (dirty solo por la fecha del wrapper que la GUI regeneró
        tras el commit; el usuario decidió usarlo): WNS +0.268 ns, 12.4 % LUT, 18.5 BRAM.
  - [x] Vitis (`docs/06_vitis_rampas.md`, app `ramp_app`; `platform.tcl`/`app.tcl`/`run.tcl`
        con argumento `ramp`): etapa 1 escrita (1 rampa, polling, periodo 100, 8×2 KB), compilada
        con el BSP del XSA nuevo y el flujo de scripts probado en copia aislada.
    - [x] Etapa 1 verificada en la placa: 8/8, status impreso `0x8C000000` (`STS_ALL_MASK` =
          0xFC000000 quita los bytes), TID 1 TDEST 0 TUSER 0..7, 4096 palabras continuas,
          4107 µs (rampa sola 4096). **SR ch1 0x00010131: bit 4 = PKTDROP**: un paquete para un
          canal sin descriptores (idle), deshabilitado o con RS=0 **se descarta y se cuenta**
          (HDL `axi_mcdma_s2mm_tdest`; contadores S2MM 0x14 total y 0x58+(n−1)·0x40 por canal);
          no frena el stream, así que la rampa no ve overflow.
    - [x] Exp. B verificado: tras 50 344 µs, `PKTDROP` ch1 = `CPKTDROP` = **90** = 98 paquetes hechos
          − 8 con descriptor (cuenta exacta), overflow 0, los 8 recibidos intactos. En la etapa 3, si
          el PS no re-arma a tiempo se pierden paquetes enteros: verlos con el contador y con saltos
          de `TUSER`; el overflow de la rampa solo mide ancho de banda.
    - [x] Exp. A (periodo 1, 400 MB/s): 98 µs para 16 KB, pierde 188 muestras desde la palabra
          3953, patrón 16 pasan / ~19 se pierden → S2MM a ~180 MB/s (una ráfaga de 64 B cada
          ~350 ns). En la iteración 1 el S2MM hacía ~306 MB/s con HP0 por `axi_mem_intercon`
          propio; aquí va por el crossbar 3×3 compartido: sospecha principal, sin demostrar.
    - [x] Segundo PC (casa del usuario, Vivado/Vitis 2022.2 en `D:\Xilinx`, placa **PYNQ-Z1**): la
          etapa 1 da la misma salida que en la Z2 con el mismo bitstream (sin pines PL; PS igual:
          50 MHz, DDR3 16 bits 525 MHz, UART0 MIO 14..15). `Products/` ya se versiona. Allí el
          servidor de Vitis (`eclipse.exe`) se colgaba en `app build`: causa encontrada (eclipse corre
          `which sdscc` y no lee su stderr; con PATH largo se bloquean los dos) y resuelta con
          `Vitis/xsct.sh`. El flujo alternativo (`arm-none-eabi-gcc` contra el BSP, `Vitis/README.md`)
          sigue documentado; `run.tcl` lee de `<plataforma>/hw/`.
    - [x] Exp. B repetido en la Z1 (otra corrida): 50 343 µs, PKTDROP ch1 = CPKTDROP = **90**,
          overflow 0. Igual que la entrada de arriba.
    - [x] **Separar HP0 (opción A, acordada):** mismo proyecto `mcdma_ramp`, el usuario edita el BD
          con `docs/05` §5.7 (pasos 16–22): `ps7_0_axi_periph` 3×3 → 1×2 (GP0 → GPIO, MCDMA) y
          `axi_mem_intercon` nuevo 2×1 (S00 = S2MM, S01 = SG → HP0), relojes FCLK0 y resets
          `peripheral_aresetn` como en la iteración 1; direcciones iguales. Los `.bd` confirman que el
          MCDMA está igual en ambas iteraciones: es un solo cambio. Luego exp. A' (`docs/06`): mismo
          código, periodo 1; predicción r ≈ 0,77 → ~53 µs y 0 pérdidas si el culpable era el crossbar,
          ~98 µs si no (con r ≥ 0,5 ya no se pierde nada: la medida buena es el tiempo). XSA viejo en
          `28546f1`. `hog.sh` y `Vitis/xsct.sh` detectan Xilinx en `/c` o `/d`.
          BD hecho y revisado en el `.bd`: re-customizar el interconnect 3×3 → 1×2 dejó el `xbar`
          sin reloj (`BD 41-758`); se arregló borrándolo y recreándolo con Connection Automation
          (solo GPIO y S_AXI_LITE). Al abrir la GUI desde Git Bash, la carpeta `NA/` apareció en
          `Hog/Tcl/NA/` (borrarla). Build **`mcdma_ramp-v0.0.1-4E5897B`** limpio: WNS +1.204 ns,
          WHS +0.020 ns, 4970 LUT (antes 6612), 7189 FF, 18.5 BRAM; XSA en `Products/`.
          **Wrapper:** si Vivado lo regenera tras editar el BD (solo `--Date`/`--Host`), hacer commit
          de él, no descartarlo: si queda más viejo que el `.bd`, el build lo regenera y sale `-dirty`
          (causa del `-dirty` del primer build). Lanzar `hog.sh` desde Git Bash, no PowerShell (ventana
          aparte que se cierra); un `-recreate` paralelo borró `impl_1` y un run quedó colgado en el
          hook post-bitstream (describe fuera del build tarda 1,6 s; no reproducido).
    - [x] Exp. A' (HP0 separado, periodo 1): **88 µs** (A: 98), pérdidas **una sí / una no** desde la
          palabra 3586 (A: ráfagas 16/19 desde 3953), 510 perdidas, **4908 paquetes descartados** en
          50 343 µs = 50 343·100/512·0,5 − 8: incluso solo descartando (sin escribir en DDR) el stream
          va a **0,5 palabras/ciclo exactas**. **Causa: el switch.** Al editar el BD (`6aab0c7`) volvió
          a sus valores por defecto (`ARB_ON_TLAST 0`, `ARB_ON_MAX_XFERS 1`: re-arbitra tras cada
          palabra → 1 de cada 2 ciclos); no lo vi al revisar el `.bd`. `sim/run_tb_axis_chain.sh`
          (rampa → FIFO paquete → switch con los IP reales, proyecto desechable en `sim/work/`;
          Vivado solo genera los scripts con `-scripts_only` porque lanzarlos desde batch falla con
          `Spawn failed: Broken pipe`) da 0,998 con TLAST y 0,500 por palabra. A' quedó confundido:
          lo del crossbar sigue abierto. Siguiente: `docs/05` paso 23 (switch otra vez a 1/0),
          build y exp. A''. Tras editar el BD, revisar todos los parámetros no de fábrica.
    - [x] Exp. A'' (switch arreglado en `962b830`, HP0 separado, periodo 1; XSA
          `mcdma_ramp-v0.0.0-962B830-dirty`, dirty solo por la fecha del wrapper, ya en `748991c`):
          **52 µs, 0 muestras perdidas**, 9785 descartes en 50 343 µs = 0,996 palabras/ciclo.
          **El límite de A era el crossbar 3×3 compartido** (~180 MB/s); con interconnect propio
          ~315 MB/s, como la iteración 1. Overflow 255 = los 50 ms de descartes (stream 0,996 < 1).
          Siguiente: etapa 2 (4 rampas; S2MM ~315 MB/s → periodo ≥ 6 para que quepa todo).
    - [x] Guías 05/06 condensadas al camino directo (a pedido del usuario): el BD se describe ya con
          `axi_mem_intercon` propio y el switch comprobado por Tcl; los experimentos quedan como B
          (packet drop) y A (periodo 1, 52 µs). Los tropiezos (crossbar compartido, switch por
          palabra) quedan solo como tabla de síntomas → causa en `docs/06`; la historia, aquí y en git.
    - [x] Etapa 2 verificada en la placa (`docs/06` §6.2, 7 cambios sobre la etapa 1 + bloque del
          exp. B): 4 × 8/8 PASS, cada canal con su `TID`/`TDEST`/`TUSER`, `CHEN 0xF`, 4120 µs,
          1 descartado por canal al parar (el 9.º paquete que la rampa termina). Orden de llegada
          `1 3 4 2` estable (yo predije `1 2 3 4`): el `arb_rr` del switch gira contador y
          prioridades en cada ciclo libre, así que el orden depende del ciclo de las peticiones;
          es justo, por paquete.
    - [x] Exp. C (4 rampas, 8 paquetes): P 4/3/2/1 → 206/206/201/195 µs, 318/318/326/336 MB/s. Sin
          huecos con P ≥ 3, con huecos con P ≤ 2. **S2MM con 4 canales ~336 MB/s (r ≈ 0,84)**; en un
          turno, ráfagas de 16 a 16/18. P = 3: `overflow` 255 con 0 huecos (las pérdidas caen en
          los paquetes 9+, que se descartan): `overflow` no basta, hay que mirar datos/`TUSER`. Con
          P ≤ 2 las pérdidas van en bloques desde 512·k + 3 (el switch vacía las FIFO paquete a
          paquete; FIFO = 2048 + ~3). El canal que va primero en la ronda no pierde. Etapa 3:
          P ≥ 6 con margen (P = 5 justo).
    - [x] Etapa 3 verificada (`docs/06` §6.3, 6 cambios sobre la etapa 2; compilada sin warnings,
          `rx_done` 216 B de pila): anillo de 32 BDs por canal, coalescing 8 (delay 0xFF: el driver
          rechaza 0), 2000 paquetes por canal a P = 8. `rx_done` revisa sideband, saltos de `TUSER`
          y solo la primera y la última palabra (última − primera = 511), y re-arma con
          `ChanSubmit` + **`XMcdma_UpdateChanTDesc`**, no `ChanToHw`: `XMcdma_ChanIntrHandler` marca
          el canal idle en cada IRQ y `ChanToHw` reescribiría `CURDESC` con el canal en marcha.
          Esperado: 250 IRQs/canal, 0 descartados, ~199 MB/s, CR 0xFF0800A1. Exp. D: P = 6/5/4;
          exp. E: COALESCE 1 (CPU) y RING_BDS = COALESCE (descartes; `TUSER` = contador HW).
          **Placa (P = 8): PASS**, 16 MB, 0 descartados, 0 perdidas, 82 000 µs (rampas 81 920),
          199 MB/s, 250 IRQs/canal (ch3 recogió 2001), **CPU 20,6 %** (~17 µs/IRQ, ~2,1 µs/paquete;
          predije ~15 %). CR 0xFF0801A1 (`[15:8]` = 1, umbral de packet drop S2MM, olvidado en la
          predicción), SR 0x00060140 (coalescing pendiente 6), CSR 0 (no idle: anillo armado).
    - [x] Exp. D (continuo): P = 6 → 61 519 µs, P = 5 → 51 280 µs, ambos PASS. P = 4 → FAIL
          previsto: **S2MM sostenido 354 MB/s** (0,885 palabras/ciclo; el 336 del exp. C incluía el
          arranque), 11 % de muestras perdidas dentro de los paquetes (= 1 − 354/400), 0 descartados.
          Handlers ~17 ms en todas (~2,1 µs/paquete): 20,6 → 36,9 % al acortarse la corrida.
          Conclusión: 4 rampas caben sin pérdidas con P ≥ 5.
    - [x] Exp. E (P = 8): COALESCE 1 → 2001 IRQs/canal, CPU 34,7 % (dentro de `rx_done`: ~1,7 µs fijos
          por IRQ + ~1,9 µs por paquete; no mide la entrada a la excepción ni el GIC). RING_BDS 8 =
          COALESCE 8 → 1 paquete descartado en ch2 y ch4 de 2000: salto de TUSER = contador HW = 512
          muestras, overflow 0. **El contador PKTDROP por canal (0x58+(n−1)·0x40) se borra al leerlo**
          (HDL: `ch_pkt_rst(I) <= axi2ip_rdce(S2MM_CH1_LOW_INDEX+16*I+6)`); el total 0x14 no. El
          código de la etapa 3 lo leía dos veces: corregido en la guía (`drops[]`, una lectura).
          **Etapas Vitis de la iteración 2 cerradas.**
  - [x] PYNQ (`docs/07_pynq_rampas.md`, notebook `PYNQ/mcdma_ramp.ipynb`; `./PYNQ/get_overlay.sh ramp`
        → `Products/pynq/mcdma_ramp.bit/.hwh`): capturas, no streaming (sin IRQ y ~250 µs por
        `invalidate()`): `capture(chans, num_pkts, period)` arma N BDs por canal (TAILDESC = último),
        arranca las rampas con una escritura del GPIO, polling, para y revisa; `plot_ramps` dibuja
        valor y `valor − índice` (pérdidas acumuladas). Reset por el CCR S2MM (0x500: no hay MM2S).
        Etapas: registros → 1 rampa P=100 ×8 → 4 rampas P=8 ×64 → P=4 (pérdidas, escalera).
        Probado contra un modelo simulado (venv en el scratchpad). El notebook del usuario se
        guarda en **`PYNQ/mcdma_ramp.ipynb`** (el usuario lo movió ahí, junto a `mcdma.ipynb`).
    - [x] Placa (PYNQ 3.0.1): celda 2 idéntica a lo predicho (CCR 0x00010100, Halted, CHEN 0x1,
          CR 0x00010100, SR 0x00010101, overflow 0). Etapa 2 PASS: 8/8, `0x8C000800`, TUSER 0..7,
          muestras 0..4095 continuas, SR 0x00010131, CSR Idle, gráfica correcta. Pero **22 445 µs y
          36 descartados** (predije ~4400 y 1): 44 paquetes × 512 µs = 22,5 ms, así que la rampa
          corrió hasta que Python vio el último `Cmplt`. Falta saber si es solo la primera ejecución
          (repetir la celda 4). En su celda 5 falta la línea `MaxNLocator` (eje con decimales; cosmético).
    - [x] Notebook guardado (PYNQ 3.1.1 según la celda 1): celda 4 repetida → **5331 µs, 3 descartados**
          (los 22 ms eran de la primera ejecución). Celda 6 (4 rampas, P = 8 ×64): PASS, 0 perdidas,
          rectas superpuestas; tiempos de 257 en 257 µs = coste de un `invalidate()` + lectura (polling
          en orden), 25 descartados por canal (predije 1: las rampas corren hasta que Python ve el
          último). Celda 7 (P = 4): FAIL previsto, descriptores perfectos, overflow 255, pérdidas
          **2141/2285/2429/2573 (+144 exacto por canal** = 5,76 µs = un paquete de 2 KB a ~354 MB/s:
          el último paquete de cada canal llega un turno de switch después). Escalera desde la palabra
          ~11 500–14 000 (yo dije "~4 paquetes": mal; la FIFO de 2048 se llena con el déficit, ~16 % a
          ~336 MB/s de arranque → ~12 800 palabras), pendiente 10,2 % → ~359 MB/s. El zoom del
          paquete 20 salió plano por eso; la guía ahora hace zoom en el paquete 50.
    - [x] Zoom en el paquete 50: escalón de ~60 muestras en la palabra 25 602–25 603 (`512·50 + 2..3`)
          en los 4 canales, plano antes y después: las pérdidas van en bloque al principio de cada
          paquete. Repetición estable: 2142/2286/2430/2574 (+144). **Iteración 2 cerrada** (Vitis y PYNQ).

- [x] **Iteración 3 (cerrada):** guía `docs/08_linux_c.md`, código en `Linux/mcdma_user/` (lo escribe
      el usuario; compila en la placa con `make`, corre con `sudo`). Placa (PYNQ 3.1.1, kernel
      6.6.10-xilinx-v2024.1): sin `CONFIG_STRICT_DEVMEM`, headers del kernel en `/lib/modules/.../build`,
      XRT 2.17 (`/usr/include/xrt`), CMA 128 MB (solo 22 MB libres con kernels de Jupyter abiertos).
      PYNQ 3.1 en Zynq-7000 reserva memoria con **XRT/zocl**, no `xlnk`. Intentado **u-dma-buf**
      (submódulo `Linux/udmabuf` en `v5.9.0`, commit del usuario `029ae76`; se copia con `scp` porque
      `git clone` en la placa falla por la fecha sin NTP): **no compila en esta imagen** (kernel hecho
      con GCC 12.2, el gcc de Ubuntu es 11.2 y no entiende `-ftrivial-auto-var-init`; con `gcc-12`
      faltan headers generados `asm/bitsperlong.h`; `modules_prepare` se va en recursión infinita en
      `prepare0`: el `build` de la imagen no es un árbol completo). Sin `/dev/dma_heap`. **Elegido
      XRT** para PYNQ: `xrtDeviceOpen(0)`, `xrtBOAlloc(dev, size, 0, 0)`, `xrtBOMap`, `xrtBOAddress`
      (`-lxrt_coreutil`, `-I/usr/include/xrt`, necesita `uuid/uuid.h` = `uuid-dev`). Según el código
      de zocl 2.17: BO normal = CMA mapeada con `dma_mmap_wc` (sin caché); banco inexistente → CMA
      igual con `DRM_WARN`. u-dma-buf queda para PetaLinux (receta de Yocto). Librería en dos capas:
      `pynq_mem.c` (plataforma: `mmio_t`, `dmamem_t` con virt/phys) y `mcdma_user.c` (reset,
      `s2mm_chain_init` con direcciones físicas, `mcdma_s2mm_start`). Sin `memset` sobre memoria sin
      caché. El overlay lo carga PYNQ sin Jupyter con `Linux/mcdma_user/load_overlay.sh`
      (`source /etc/profile.d/pynq_venv.sh` + `Overlay(...)`, `sudo`; en la Z2 los archivos están en
      `~/jupyter_notebooks/mcdma_ramp/`, no en `.../mcdma/`). Verificado en el PC:
      compila sin warnings con `arm-linux-gnueabihf-gcc` 11.2 (Vitis) a -O0/-O2 contra los headers
      de XRT 2.17 bajados de GitHub (uuid con stub), sin enlazar; y PASS contra un modelo simulado
      (`sim_mem.c` en el scratchpad, reemplaza `pynq_mem.c`); mutantes detectados: direcciones
      virtuales en el BD, salto ±1 (por eso `gaps`, el `samples lost` neto lo escondía; el notebook
      tiene el mismo punto ciego).
  - [x] Etapa 1 verificada en la placa (Z2): `make` sin warnings (gcc 11.2, `-lxrt_coreutil`), PASS,
        8/8, `0x8C000800`, TID 1 TDEST 0 TUSER 0..7, gaps 0, **4106 µs** (Vitis 4107, PYNQ 5331),
        1 descartado; BO de XRT en `phys 0x15900000`. Registros idénticos a Vitis/PYNQ. Tropiezos: el
        usuario nombró `mcmda_user.c` y su editor guarda CRLF (el `make` de la placa lo toleró;
        el repo pide LF).
  - [x] Etapa 2 (`docs/08` §8.2, 4 cambios: `s2mm_rearm` en la librería, `stream_test.c`,
        Makefile con dos programas): 4 rampas P = 8, 2000 paquetes/canal, anillo de 128 BDs por canal
        (5,2 ms de margen frente a Linux), **polling** (un núcleo al 100 %). Re-armar = borrar
        `STATUS`/sideband y mover `TAILDESC` (física) a ese BD; `CURDESC` no se toca. Modelo simulado
        ampliado (BD con `Cmplt` → error; idle se reanuda al mover `TAILDESC`; `TAILDESC` decidido al
        leer el BD, antes de escribir `Cmplt`: si no, el modelo tenía una carrera que no existe en el
        HW). PASS 3/3; mutantes detectados: sin borrar STATUS, sin re-armar, `TAILDESC` virtual,
        `next` sin vuelta. **Placa: PASS** a la primera, 16 MB, 0 descartados, gaps 0, 81 932–81 948 µs
        (Vitis 82 000), 200 MB/s. SR por canal `0x00010120`: bit 0 = idle del canal (ahora 0, anillo
        armado), bit 5 = IOC (0x20) marcado aunque la IRQ esté apagada.
    - [x] Exp. F: P = 6 → 61 470 µs PASS; P = 5 → 51 228 µs PASS; P = 4 → FAIL previsto: **355 MB/s**
          (Vitis 354), 11,0 % de muestras perdidas dentro de los paquetes, `gaps` ~1975/2000, últimas
          muestras +144 por canal (como la celda 7 PYNQ), **0 descartados y 0 saltos de TUSER**: el
          polling en Linux sigue al DMA incluso con un paquete cada ~5,8 µs. **Parte PYNQ de la
          iteración 3 cerrada.** Código de las etapas 1–2 del usuario en el repo (idéntico a la guía).
  - [x] PetaLinux (`docs/09_petalinux.md`): escrito solo el reconocimiento (comandos de lectura: SD
        desde el PC, proyecto/herramientas en el PC de casa, placa arrancada). El usuario lo hará en
        casa (PYNQ-Z1, Vivado en `D:\Xilinx`); no recuerda la versión de PetaLinux de su SD. Con la
        salida se decide: SD tal cual (`/dev/mem` + `fpgautil` + capa `petalinux_mem.c`) o proyecto
        nuevo desde nuestro XSA (u-dma-buf como receta, `system-user.dtsi`, UIO para GIC 61..64).
    - [x] Reconocimiento A (SD de la Z1 en el PC de casa, unidad `F:`; Windows la marca "Full Repair
          Needed": no repararla): **PetaLinux 2022.2** (kernel 5.15.36 `zynq-generic`), p1 FAT 2 GB +
          p2 ext4 4 GB (`root=/dev/mmcblk0p2`), `BOOT.BIN` 1,06 MB sin bitstream, FPGA Manager
          (`fpga-full`), sin `reserved-memory` ni `cma=`. `pl.dtbo` de **otro diseño** (2 AXI DMA en
          0x40400000/0x40410000, `RegisterControl_leds` en 0x43C00000, `zocl`, firmware
          `hardware_wrapper.bit.bin`). Sin WSL ni VM en ese PC (bloque B no se puede). Camino probable:
          SD tal cual + `fpgautil` con nuestro bitstream y un `.dtbo` propio. Falta el bloque C (placa).
          **Dónde se construye PetaLinux:** en un servidor de la oficina (VM Linux); en el PC de casa
          hay una VM con PetaLinux pero sin espacio (una imagen ocupa ~64 GB). El usuario prefiere
          **no regenerar** la imagen: intentar primero todo sin rebuild (bitstream `.bit.bin` con
          `bootgen` y `.dtbo` con `dtc`, ambos en `D:\Xilinx\Vitis\2022.2\bin`).
    - [x] Reconocimiento C (Z1 arrancada; comandos por la UART COM8 con un script de pyserial que
          solo envía comandos a la sesión ya abierta por el usuario): usuario `petalinux` (`sudo` con
          contraseña), IP `192.168.1.16`, fecha 2018. En la placa: **`gcc`, `make`, `dtc`,
          `fpgautil`, `python3`**. `/dev/mem` sin `STRICT_DEVMEM`. CMA **16 MB** en 0x1F000000. XRT
          **2.14** (headers, `libxrt_coreutil`, `uuid.h`) y **`zocl.ko`** módulo (sin `/dev/dri` hasta
          que un `.dtbo` traiga el nodo zocl). FPGA sin programar, `OF_OVERLAY`+`OF_CONFIGFS`.
          `uio_pdrv_genirq` cargado como módulo (recargar con `of_id=generic-uio`). `XILINX_DMA=y`:
          no dar al MCDMA un `compatible` de `xilinx_dma`. **Sin rebuild.** Siguiente: etapa 1 en
          PetaLinux (`.bit.bin` con bootgen, `.dtbo` propio con GPIO/MCDMA/zocl, `fpgautil`,
          `make` en la placa, `ramp_test`), luego UIO para GIC 61..64.
    - [x] Etapa 1 PetaLinux escrita como **tutorial** (`docs/09` §9.1; el usuario pidió aprender a
          hacerlo, no recibirlo hecho: los archivos los crea él). Pasos: `.bit` del XSA (`unzip -j`),
          cabecera (115 B), `.bif`, `bootgen.bat -image x.bif -arch zynq -process_bitstream bin -w on`
          (se llama directo desde Git Bash) → `.bit.bin` 4 045 568 B (111 B menos; sync `AA995566` en
          el byte 163 del `.bit` = `665599AA` en el 48 del `.bin`); `dtc -I dtb -O dts` del `base.dtbo`
          de la imagen para aprender la estructura; `mcdma_ramp.dtsi` (`&fpga_full` firmware-name,
          `&amba` fclk0 = `<&clkc 15>` a 100 MHz + `xlnx,zocl`; sin nodos MCDMA/GPIO por
          `xilinx_dma`), compilado **en la placa** con `dtc -@` (el `dtc` de Vitis es ELF de Linux);
          `hp_ports.py` (ancho de HP0 lo fija el FSBL del diseño viejo; `--fix`); `fpgautil -b -o`.
          Probado por mí: bootgen en el PC y el `.dtsi` con el `dtc` de la placa. Riesgo: `xrtBOAlloc`
          sin `xclbin` en zocl 2.14 (plan B: `mem=` en `uEnv.txt` + `/dev/mem`).
          Placa: `.dtbo` compilado (el warning de phandle al descompilar es normal: hueco de fixup);
          HP0..3 a 64 bits (valores de reset). **1.ª carga falló**: `#address-cells = <2>` en
          `&fpga_full` (copiado del `base.dtbo`) choca con el 1 del árbol base → `OF: overlay: ERROR:
          changing value of #address-cells is not allowed in /fpga-full`; `fpgautil` cargó el bitstream
          igual (sin fclk ni zocl, sin `/dev/dri`). Corregido en la guía (quitar esas líneas,
          `fpgautil -R`, recargar). `zocl` ya cargado con `modprobe`. 2.º intento (dtsi bien): `Region
          already has overlay applied`: el 1.º programó el PL en el pre-apply y dejó `region->info`
          puesto al fallar; `-R` no lo limpia (`Could not find overlay #0`) → reiniciar la placa.
          **3.º (tras reiniciar): overlay aplicado**: `operating`, `firmware-name` en `fpga-full`,
          `zocl` autocargado (`Initialized zocl ... for axi:zyxclmm_drm`), `/dev/dri/renderD128`.
          La etiqueta `amba` es el nodo `/axi`. Avisos inofensivos: `/configfs: File exists`,
          `memory leak will occur if overlay removed`, `IRQ index 0 not found`.
          **Paso 11: PASS** (`make` sin warnings, gcc + XRT 2.14 de la imagen; `ramp_test` sin cambios):
          8/8, `0x8C000800`, TUSER 0..7, gaps 0, **4105 µs** (Vitis 4107, PYNQ-C 4106), 1 descartado,
          registros idénticos. `xrtBOAlloc` sin `xclbin` funciona en zocl 2.14: `phys 0x1F100000`
          (CMA 16 MB en 0x1F000000). Plan B (`mem=`) no hizo falta.
    - [x] Etapa 2 PetaLinux: `stream_test` sin cambios, PASS: 4 × 2000, 0 descartados, gaps 0,
          81 932–81 949 µs (PYNQ-C 81 948, Vitis 82 000), 200 MB/s, SR 0x00010120, anillos en
          0x1F100000–0x1F1C8000. Siguiente: UIO para las IRQ (GIC 61..64) en lugar del polling.
    - [x] Etapa 3 PetaLinux (`docs/09` §9.2, tutorial): fragmento 3 del overlay con
          `s2mm_ch1..4` `generic-uio`, `interrupts = <0 29..32 4>` (SPI = GIC − 32, nivel alto,
          `&intc`, 3 celdas), sin `reg`; `uio_pdrv_genirq` recargado con `of_id=generic-uio` (no
          persiste; su parámetro no sale en sysfs); `irq_test.c` (copia de `stream_test` + 8 cambios
          y bits CR/SR en `mcdma_user.h`): `poll()` en los 4 `/dev/uioN` (buscados por nombre),
          `read`, borrar `SR` **antes** de recorrer el anillo, `write` 1 para rehabilitar; `uio_enable`
          al empezar (una corrida anterior puede dejarla apagada); `COALESCE` 8 con `#error` si no
          divide 2000. Mide CPU (`CLOCK_PROCESS_CPUTIME_ID`) y wake-ups. Predicción: PASS, 250 IRQs
          por canal, CPU 20–40 % (poca confianza), `CR 0x000801A1`. Exp. G: COALESCE 1/8/40.
          Probado: compila y enlaza sin warnings con `arm-linux-gnueabihf-gcc` de Vitis; sin modelo
          simulado de UIO. Placa: `.dtsi` compilado y cargado (`fpgautil -R` sin reiniciar): uio0..3 =
          s2mm_ch1..4, `/proc/interrupts` GIC 61..64 Level a 0; al quitar el overlay viejo,
          `OF: ERROR: memory leak ... refcount ... zyxclmm_drm` (inofensivo). El `scp` del PC necesita
          **`-O`** (la imagen no tiene `sftp-server`). La guía tenía marcadores en los cambios 7/8 y el
          usuario los copió tal cual: **nunca dejar marcadores en el código de la guía**; revisé su
          archivo antes de la placa (diff + compilación ARM). **Placa: PASS** a la primera, 4 × 2000,
          0 descartados, **250 IRQs/canal** (`/proc/interrupts` +250, todas en CPU0), hasta 9–10
          paquetes por IRQ, fin 81 966–82 016 µs, **CPU 27,5 %** (polling ~100 %, Vitis 20,6 %),
          499 wake-ups pero 250 sueños (ráfagas de los 4 canales), CR 0x000801A1, SR 0x00060100
          (`[23:16]` = 6, 5 en ch4: 2–3 paquetes tras parar).
    - [x] Exp. G (COALESCE 1/8/40): PASS los tres; CPU **100 / 27,5 / 13,2 %**; IRQs 1989..1430 / 250 /
          50 (con 1 se juntan: `IOC` es un bit; menos en ch4, atendido el último; el kernel cuenta +1
          por canal, el paquete tras parar). Ajuste: **~15 µs fijos por IRQ en Linux** (Vitis ~1,7) +
          ~1 µs por paquete → suelo ~10 %. Con 1 el proceso **no duerme nunca** (1 sueño en 2058
          vueltas): peor que polling, pero 0 pérdidas (recorridos de hasta 3 BDs). Con 40, fin
          escalonado ~47 µs por canal. **`SR[23:16]` = cuenta atrás** hasta la siguiente IRQ
          (40 − 2/4/5/6 paquetes hechos tras el 2000). **Etapas PetaLinux 1–3 cerradas.**
          **Contraseñas** (ssh/sudo): las escribe el usuario, nunca Claude.
- [x] **KR260 (para un amigo del usuario; cerrada):** `docs/10_kria_kr260.md`, archivos en `Kria/kr260_mcdma8/`.
      8 rampas → FIFO paquete → switch 8:1 → MCDMA S2MM 8 canales, 64 bits → HP0, **encima del diseño
      base de Kria del usuario** (`base_design/kria_bd.tcl` + `fan_pinout.xdc`/`uf_leds.xdc`, copias de
      `C:\GitHub\KRIA_Starter_Guide`; las otras `.xdc` nombran puertos que el base no tiene).
      `kr260_mcdma8_add.tcl` añade todo a clk_out1 100 MHz/`proc_sys_reset_1`; registros por el
      `ps8_0_axi_periph` (HPM0_LPD) en 0x8001 (MCDMA)/0x8002 (ovf_gpio)/0x8003_0000 (ramp_gpio), uf_leds 0x8004_0000 (mapa del `.bd` del usuario, que hizo Assign All; antes 0x8010..12 y LEDs 0x800A); IRQ → `pl_ps_irq1` = GIC 136..143
      (SPI 104..111). Overlay a mano (`fpga_full`, `afi0`, `clocking0` = clk 71, `zocl`, nodos
      `generic-uio` con `reg` 2 celdas y 8 de IRQ), `uio_bind.sh` (`driver_override`), `shell.json`
      para `xmutil`. C: `mcdma8.c/.h` (UIO `map0` + XRT BO, punteros 64 bits), `ramp_test`,
      `stream8 [P] [coalesce] [pkts]` (P = 16 por defecto: stream ≤ 400 MB/s). Imagen del amigo
      (`Kria_Petalinux_OS`, xilinx-k26-kr, initrd, `cma=900M`, gcc/xrt/zocl/fpgautil): sin rebuild.
      Build en el PC: WNS +1.074, 8831 LUT, 8 URAM; C compilado para aarch64 sin warnings (stubs XRT).
      **Nada probado en la KR260 todavía.**
  - [x] Build con Hog del usuario: `kr260_mcdma8-v0.0.1-87BA9FE` (limpio), síntesis **global** (`synth_flow_mode`
        None **en el `.bd`**: es propiedad del `.bd`, no del proyecto), WNS +1.017, WHS +0.009, 8999 LUT, 12 641 FF,
        2,5 BRAM, 8 URAM. **Hog no exportó el XSA**: `IsZynq` solo reconoce `xc7z*`/`xczu*` y la parte es `xck26`
        → `EXPORT_XSA=true` en `[hog]` de `hog.conf`. Riesgo para un clon limpio: Hog genera los IP antes de que
        `post-creation.tcl` ponga `board_connections` → 7 IP *locked* ("IP board connections change") en la
        copia de prueba; sin probar un build desde clon limpio.
  - [x] Pasos 5–11 y **etapa 1 en la KR260: PASS** a la primera. `.bit.bin` 131 B menos (palabras de 32 bits
        volteadas, sync en el byte 80). El `.bd` del usuario tiene otras direcciones (hizo Assign All): MCDMA
        0x8001_0000, ovf 0x8002, ramp 0x8003, LEDs 0x8004 → `.dtsi`, script y guía adaptados (opción del
        usuario, sin rebuild); el paso g imprime ahora las direcciones. `dtc` en la placa: warnings
        `reg_format` (supone `#size-cells` 1; `amba` = `/axi` tiene 2 y 2, comprobado) y de phandles, todos
        esperados. `xmutil unloadapp` + `loadapp kr260_mcdma8` OK, `zocl` autocargado (`renderD128`),
        `uio_bind.sh` → uio4 mcdma, uio5 ovf, uio6 ramp, uio7..14 s2mm_ch1..8; GIC 136..143 Level. `make` sin
        warnings. `ramp_test`: 8/8, `0x8C000800`, TUSER 0..7, gaps 0, **4102 µs**, 1 descartado, CMA de XRT en
        `phys 0x3FA00000`.
  - [x] Etapa 2 prueba 1 (`stream8`, P 16, coalescing 8): **PASS**, 8 × 2000, 200 MB/s, fin 163 876–163 983 µs,
        250 IRQs/canal (kernel +250 exactas, CPU0), **CPU 15,6 %** (predije < 20 %; Z1 con 4 canales 27,5 %),
        500 despertares / 250 sueños, SR `[23:16]` 6–7 (1–2 paquetes tras parar, en el anillo).
  - [x] Prueba 2: coalescing 0/1/40 PASS; CPU 100 / **64,7** (sí duerme: 7976 despertares, 1997 sueños) / **8,7 %**;
        IRQs 0 / 1999–2000 / 50 por canal. Ajuste ~7 µs/IRQ + 0,7 µs/paquete (Z1: 15 + 1). Con 40 el fin se
        escalona ~36 µs por canal (un despertar atiende los 8 en orden).
  - [x] Prueba 3: P 12 PASS (18,9 % CPU), P 10 PASS (22,5 %), P 8 FAIL previsto: 0 descartes, 0 TUSER jumps, gaps
        ~1940, ~4,7 % perdido → **S2MM ~381 MB/s** (0,953 palabras/ciclo; Z1/Z2 0,885). Última muestra +~67 por canal
        en orden de fin. `stream8` solo lee primera/última palabra de cada paquete (no detecta corrupción en medio);
        propuesto al usuario un modo de verificación completa (anillo = toda la corrida, 32 MB, revisión al final).
  - [x] Prueba 4 (`stream8 P coalesce pkts full`, escrito por mí a pedido del usuario): un BD por paquete (+8), sin
        re-armar, ~34 MB de CMA; al final revisa cada muestra: agujeros (salto tras el que la rampa sigue) y palabras
        `wrong` (otro canal, no sube, o la siguiente vuelve abajo). Modelo simulado (`scratchpad/kr8/sim8.c`, polling):
        detecta pérdidas de 60 y de 1 y un bit cambiado (`wrong 1`, 0 agujeros); compilado aarch64 sin warnings.
        **Placa:** P 10 PASS, 8 192 000 muestras, wrong 0, missing 0, CPU 20,8 %, revisión 963 ms. P 8: wrong 0,
        ~48 400 perdidas/canal en ~1940 agujeros de ≤25 (media 24,99): un agujero de ~25 en la palabra 3 de casi
        cada paquete, desde el paquete 49–67 (la FIFO absorbe antes).
  - [x] Paso 4 (reconocimiento) en la KR260 del usuario (`xilinx-kr260-starterkit-20222`, 5.15.36,
        PetaLinux 2022.2): `UIO_PDRV_GENIRQ=m` cargado, `XILINX_DMA=y`, las 5 etiquetas, gcc/make/dtc/
        fpgautil/xmutil, CMA 900 MB. Headers de XRT en **`/usr/include/xrt/xrt/xrt_bo.h`** (vale con
        `-I/usr/include/xrt`), `zocl.ko` en `extra/` (sin cargar: lo trae el overlay), `card0` = DisplayPort,
        `uio0..3` = `axi-pmon`. `cmdline` dice `root=/dev/ram0` pero `/` es **`/dev/sda2` ext4** (SD por USB):
        `/home` persiste. Activa `k26-starter-kits`; `kria_mcdma` = app vieja del usuario, inactiva (no estorba).
  - [x] **Proyecto Hog `Top/kr260_mcdma8`** (build y placa OK; sin probar: XSA con `EXPORT_XSA=true` y build desde clon limpio) (el usuario quiere construir él en la GUI, con Hog, y
        conservar el build por comandos; la guía es para su amigo: **autocontenida**, sin depender
        de las otras guías ni de la historia del proyecto). `hog.conf` con PART/BOARD_PART
        (`kr260_som` 1.1; los board files vienen con Vivado 2022.2 en `data/xhub/boards`, no hace
        falta `boards/`). **`BOARD_CONNECTIONS` en `post-creation.tcl`**: en `hog.conf` Hog lo pone
        antes que `BOARD_PART` y este lo borra (visto en la prueba). Listas: `axis_ramp.vhd`,
        `constraints.con` (fan/LEDs), y las líneas del BD y del wrapper comentadas hasta que el
        usuario cree `BD/kria_bd` en la GUI (*Create Block Design* con *Directory* = `<repo>/BD`,
        luego `source kria_bd.tcl`, que usa el BD vacío, y el añadido a mano o con el `.tcl`).
        `post-bitstream.tcl` copia `.bit`/XSA a `Kria/kr260_mcdma8/out/` + `version.txt`.
        `.gitignore`: reglas de `BD/kria_bd` como los otros BD. `build.tcl` queda como vía sin Hog.
        Probado en una copia aislada (clon en el scratchpad): CREATE, el BD por Tcl como en la GUI
        (switch 1/0/0x7, `.bd` y wrapper en `BD/kria_bd`, git solo ve esos dos). El `WORKFLOW` de
        prueba lo paré a pedido del usuario: **él construye en la GUI con la guía**; no lanzar builds.
        `docs/10` reescrita **autocontenida** (el usuario lo pidió: su amigo no conoce las
        iteraciones): qué se construye, qué hace falta, §10.0 conceptos (AXI4-Stream, rampa, MCDMA
        S2MM con descriptores/anillo/registros, coalescing, overlay/UIO/XRT), sin "iteraciones",
        Z1/Z2 como requisito ni enlaces a otras guías.
- [x] **Plan original de la iteración 3 (hecho: PYNQ, PetaLinux Z1 y KR260):** MCDMA desde **C en espacio de usuario** (sin driver del kernel):
      librería pequeña `mcdma_user.c` que separe dirección virtual y física (el driver `xmcdma` de
      Vitis no sirve tal cual: guarda punteros de CPU en NXTDESC). Primero en el Linux de PYNQ
      (`gcc` en la placa, `/dev/mem`, mismo bitstream); después en **PetaLinux**: registros por
      UIO o `/dev/mem`, buffers en `reserved-memory` o u-dma-buf, deshabilitar el nodo del
      `xilinx_dma` del kernel en `system-user.dtsi`, y 8 IRQs = 8 nodos UIO (o polling /
      `TXINT_SER`/`RXINT_SER`). Sirve para el loopback y para las rampas.
- [x] **`refactor_mcdma/`** (a pedido del usuario, referencia para un repo nuevo de la KR260 que hará en casa,
      escribiendo él el código): el C de `Kria/kr260_mcdma8/sw/` en tres capas: `driver/` (`mcdma`, `ramps`,
      `regs.h`: solo registros y direcciones físicas, sin Linux; canal `s2mm_chan_t` con init/set_irq/start/
      next_done/rearm/ack_irq/dropped), `platform/` (`uio` con `uio_irq_wait_any`, `dmamem_xrt`) y `app/`
      (`ramp_test`, `stream8` con `full`). `sim/sim_platform.c` sustituye a `platform/` en el PC (modelo con
      interrupciones por coalescing). Compilado aarch64 sin warnings; contra el modelo (mingw): todo PASS,
      fallas detectadas. **KR260: PASS** igual que el original (`ramp_test` 4102 µs; `stream8` 250 IRQs/canal,
      CPU 14,4 %; polling 99,9 %; `10 8 2000 full` wrong 0 / missing 0, una vez ~2,6 ms sin despertar → 51–56
      paquetes en una IRQ).
- [x] **Proyecto cerrado:** `devFabian` fusionada en `main` con el tag `v1.0.0`.

Actualiza esta sección al cerrar cada etapa.
