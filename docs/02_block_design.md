# 2. Block design: MCDMA de 4 canales en loopback

Esta parte **la haces tú** en la GUI. Aquí está el *qué* y el *por qué* de cada paso;
cuando termines un paso, revísalo conmigo antes de seguir.

Es el mismo esquema del proyecto SG, con el AXI MCDMA en lugar del AXI DMA:

```
             M_AXI_GP0                            S_AXI_HP0
 ZYNQ7 PS ───────────► AXI Interconnect ─► MCDMA.S_AXI_LITE
    ▲                                       MCDMA.M_AXI_SG   ─┐
    │ IRQ_F2P[7:0] ◄─ Concat (8) ◄─ mm2s_ch1..4_introut       ├─► SmartConnect ─► PS.S_AXI_HP0 ─► DDR
    │                             s2mm_ch1..4_introut          │
    │                                       MCDMA.M_AXI_MM2S ─┤
    │                                       MCDMA.M_AXI_S2MM ─┘
    └ FCLK_CLK0 (100 MHz) para todo
                                            MCDMA.M_AXIS_MM2S ─► AXIS Data FIFO ─► MCDMA.S_AXIS_S2MM
                                                  (TDATA + TLAST + TDEST)
```

## Paso 0 – Abrir el proyecto

En **Git Bash**, desde la raíz del repo:

```bash
./hog.sh CREATE mcdma
```

Abre `Projects/mcdma/mcdma.xpr` con Vivado 2022.2.

## Paso 1 – Crear el block design en la carpeta correcta ⚠️

*Flow Navigator → IP INTEGRATOR → Create Block Design*

- **Design name:** `mcdma_bd` (el `.gitignore` ya espera exactamente este nombre).
- **Directory:** cámbialo de `<Local to Project>` a la carpeta **`BD`** del repo
  (`C:/GitHub/PYNQ_MultichannelDma_prj/BD`).

Así el archivo queda en `BD/mcdma_bd/mcdma_bd.bd`, fuera de `Projects/`, y Hog lo puede versionar.

## Paso 2 – Zynq7 Processing System

Igual que en el proyecto SG:

1. Añade **ZYNQ7 Processing System**.
2. *Run Block Automation* → deja marcado *Apply Board Preset*.
3. Doble clic en el PS y configura:
   - *PS-PL Configuration → HP Slave AXI Interface* → habilita **S AXI HP0** (data width **64**).
   - *GP Master AXI Interface* → **M AXI GP0** habilitado (viene por defecto).
   - *Clock Configuration → PL Fabric Clocks* → **FCLK_CLK0 = 100 MHz**.
   - *Interrupts* → habilita **Fabric Interrupts → PL-PS Interrupt Ports → IRQ_F2P[15:0]**.

## Paso 3 – AXI MCDMA

Añade **AXI MCDMA** (en el catálogo aparece como *AXI MCDMA*) y configúralo.

Pestaña **Basic**:

| Opción | Valor | Por qué |
|---|---|---|
| Enable Asynchronous Clocks | ❌ | Todo corre con FCLK_CLK0 |
| Enable Control / Status Stream | ❌ | Solo se usa con APP0–APP4 (p. ej. Ethernet) |
| Enable Interrupts per channel | ✅ (por defecto) | Una interrupción por canal: 4 TX + 4 RX |
| Width of Buffer Length Register | **23** | Hasta 8 MB por descriptor (por defecto viene en 14 = 16 KB) |
| Address Width | **32** | Zynq-7000 tiene espacio de 32 bits |
| **Read Channel (MM2S)** | ✅ | |
| · Number of Channels | **4** | |
| · Memory Map Data Width | 32 | |
| · Stream Data Width | 32 | |
| · Max Burst Size | 16 | |
| · Queue Scheduler | **WRR** (por defecto) | Turnos entre canales; lo cambiaremos para experimentar |
| · Allow Unaligned Transfers | ❌ | Obliga a alinear buffers; más simple en HW |
| **Write Channel (S2MM)** | ✅ | |
| · Number of Channels | **4** | |
| · Memory Map / Stream Data Width, Max Burst | 32 / 32 / 16 | Igual que MM2S |
| · Allow Unaligned Transfers | ❌ | |

Deja **Enable Store and Forward** como viene (marcado) y la pestaña **Advanced** sin cambios.

Fíjate en los puertos que aparecen: además de los mismos buses del AXI DMA (`S_AXI_LITE`,
`M_AXI_SG`, `M_AXI_MM2S`, `M_AXI_S2MM`, `M_AXIS_MM2S`, `S_AXIS_S2MM`), hay **8 salidas de
interrupción**: `mm2s_ch1_introut` … `mm2s_ch4_introut` y `s2mm_ch1_introut` … `s2mm_ch4_introut`.

## Paso 4 – Loopback con `TDEST`

Añade **AXI4-Stream Data FIFO** (FIFO depth **1024**).

Conecta `MCDMA.M_AXIS_MM2S → FIFO.S_AXIS` y `FIFO.M_AXIS → MCDMA.S_AXIS_S2MM`.

Luego abre la configuración de la FIFO y comprueba que heredó del MCDMA las señales laterales:

- **TDEST width = 4** ← la más importante: es el número de canal.
- **TID width = 8**, **TUSER width = 16**.
- **Enable TLAST** marcado.

Si `TDEST width` aparece en 0, la FIFO se come el número de canal y **todos** los paquetes
llegarían al canal RX 1. En ese caso ponlo a mano en 4.

Pregunta para ti: en el proyecto SG la FIFO solo necesitaba `TLAST`. ¿Qué pasaría aquí si
`TDEST` no llega al S2MM pero `TLAST` sí?

## Paso 5 – Conexiones AXI

Puedes usar *Run Connection Automation*, pero **revisa** lo que hace:

- `MCDMA.S_AXI_LITE` → maestro `PS.M_AXI_GP0` (crea AXI Interconnect + Processor System Reset).
- `MCDMA.M_AXI_SG`, `MCDMA.M_AXI_MM2S`, `MCDMA.M_AXI_S2MM` → esclavo `PS.S_AXI_HP0`.
  Los **tres** deben terminar en el mismo SmartConnect/Interconnect hacia HP0.
- Todos los relojes del MCDMA (`s_axi_lite_aclk`, `s_axi_aclk`, `m_axi_sg_aclk`,
  `m_axi_mm2s_aclk`, `m_axi_s2mm_aclk`), la FIFO, los interconnects, `S_AXI_HP0_ACLK` y
  `M_AXI_GP0_ACLK` a **FCLK_CLK0**.
- `axi_resetn` del MCDMA y los resets de la FIFO e interconnects desde el *Processor System
  Reset* (`peripheral_aresetn` / `interconnect_aresetn`).

## Paso 6 – Interrupciones

Añade **Concat** con **8 entradas** (*Number of Ports = 8*):

| Entrada | Señal | IRQ_F2P | ID en el GIC |
|---|---|---|---|
| In0 | `mm2s_ch1_introut` | 0 | 61 |
| In1 | `mm2s_ch2_introut` | 1 | 62 |
| In2 | `mm2s_ch3_introut` | 2 | 63 |
| In3 | `mm2s_ch4_introut` | 3 | 64 |
| In4 | `s2mm_ch1_introut` | 4 | 65 |
| In5 | `s2mm_ch2_introut` | 5 | 66 |
| In6 | `s2mm_ch3_introut` | 6 | 67 |
| In7 | `s2mm_ch4_introut` | 7 | 68 |

`dout → PS.IRQ_F2P`. Respeta este orden: los IDs los usaremos en Vitis.

## Paso 7 – Address Editor

Revisa la pestaña *Address Editor*:

- `axi_mcdma_0/S_AXI_LITE` visto desde el PS → anota la dirección y el rango (en nuestro diseño quedó en `0x43C0_0000`, 64K).
- Para **cada** maestro del MCDMA (`Data_SG`, `Data_MM2S`, `Data_S2MM`) debe aparecer
  `processing_system7_0/S_AXI_HP0/HP0_DDR_LOWOCM` en `0x0000_0000`, rango 512M.

Si algún segmento aparece *Excluded* o *Unassigned*, asígnalo.

## Paso 8 – Validar y guardar

- *Validate Design* (F6) → sin errores críticos.
- Guarda el BD.

## Paso 9 – Top del proyecto y registro en Hog

1. *Clic derecho sobre el BD → Create HDL Wrapper → "Let Vivado manage wrapper..."*.
   Vivado lo genera en `BD/mcdma_bd/hdl/mcdma_bd_wrapper.vhd` (el `.gitignore` ya lo deja pasar).
2. Marca el wrapper como top y usa los **botones de Hog** para regenerar las listas y el
   `hog.conf`. Debería quedar:

   ```
   Top/mcdma/list/ips.src             BD/mcdma_bd/mcdma_bd.bd
   Top/mcdma/list/xil_defaultlib.src  BD/mcdma_bd/hdl/mcdma_bd_wrapper.vhd top=mcdma_bd_wrapper 93
   ```

   Hog puede dejar `Top/mcdma/list/bd.src` (solo comentarios): bórralo si sobra.
3. Revisa con `git diff` y haz commit (en **Git Bash**):

```bash
git add -A .gitignore BD Top
git commit -m "Add 4-channel MCDMA loopback block design with VHDL wrapper as top"
```

## Paso 10 – Bitstream y XSA

Cierra la GUI de Vivado y, con todo en commit (en **Git Bash**):

```bash
./hog.sh WORKFLOW -recreate mcdma
```

El XSA queda en **`Products/mcdma_bd_wrapper.xsa`**, la entrada para Vitis.

## Checklist antes de pasar a Vitis

- [x] El MCDMA tiene 4 canales MM2S y 4 canales S2MM.
- [x] La FIFO propaga `TDEST` (4 bits) y `TLAST`.
- [x] Los tres maestros del MCDMA ven la DDR en el Address Editor.
- [x] Las 8 interrupciones llegan a `IRQ_F2P[7:0]` en el orden de la tabla.
- [x] Las listas y el `hog.conf` regenerados con los botones de Hog están en un commit.
- [x] `Products/mcdma_bd_wrapper.xsa` existe y viene de un build limpio.
- [x] Bitstream generado sin violaciones de timing.
