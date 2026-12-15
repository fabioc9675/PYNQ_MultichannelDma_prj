# 5. Iteración 2: rampas generadas en el PL → S2MM → PS

En la iteración 1 los datos salían de la DDR (MM2S) y volvían a ella (S2MM). Ahora el origen es
**hardware**: cuatro generadores de rampa en el PL que se comportan como un ADC, cada uno con su
canal del MCDMA. El PS solo recibe (S2MM).

Igual que en la [guía 2](02_block_design.md), **el BD lo haces tú** en la GUI y lo revisamos paso a
paso. El archivo VHDL propio, `src/axis_ramp.vhd`, también lo escribes tú: lo copias de aquí. Los
testbenches y sus scripts ya están en el repo.

| Etapa | Qué | Estado |
|---|---|---|
| HW | `axis_ramp.vhd` + simulación + BD `mcdma_ramp_bd` + bitstream | ✅ |
| Vitis 1 | Una rampa (canal 1): continuidad, sideband, paquetes descartados, caudal ([guía 6](06_vitis_rampas.md)) | ✅ |
| Vitis 2 | Cuatro rampas a la vez | — |
| Vitis 3 | Streaming continuo con anillo de descriptores; caudal máximo sin overflow | — |

---

## 5.1 Arquitectura

```
  PS.M_AXI_GP0 ─► ps7_0_axi_periph (1×2) ─► axi_gpio_0, MCDMA.S_AXI_LITE

                 axi_gpio_0
                 gpio_io_o[31:0]  ─────────────┬──────────┬──────────┬──────────┐ ctrl
                 gpio2_io_i[31:0] ◄─ Concat ◄──┼─ ovf ────┼─ ovf ────┼─ ovf ────┼─ ovf
                                               ▼          ▼          ▼          ▼
                                          axis_ramp  axis_ramp  axis_ramp  axis_ramp
                                           CH = 1     CH = 2     CH = 3     CH = 4
                                               │          │          │          │
                                          FIFO pkt   FIFO pkt   FIFO pkt   FIFO pkt   (2048, modo paquete)
                                               └────┬─────┴────┬─────┴──────────┘
                                                    ▼  AXI4-Stream Switch 4:1 (arbitra en TLAST)
                                              MCDMA.S_AXIS_S2MM   (canal = TDEST + 1)
                                                    │ M_AXI_S2MM + M_AXI_SG
                                                    ▼
                                              axi_mem_intercon (2×1) ─► PS.S_AXI_HP0 ─► DDR

  IRQ_F2P[3:0] ◄─ Concat ◄─ s2mm_ch1..4_introut        Todo a FCLK_CLK0 = 100 MHz
```

Las decisiones, y qué corrigen del intento anterior (`mcdma_linux_test/pynq_bd`):

| Decisión | Por qué |
|---|---|
| **Proyecto Hog nuevo** `mcdma_ramp`, BD `mcdma_ramp_bd` | El bitstream del loopback (`mcdma`) queda intacto; la iteración 3 lo vuelve a usar |
| **Todo a 100 MHz** (FCLK_CLK0), sin clock wizard | Sin cruces de dominio de reloj. La frecuencia de muestreo la da el *periodo* de la rampa |
| **MCDMA solo S2MM** (4 canales) | No hay nada que transmitir; quedan 4 interrupciones en lugar de 8 |
| **`TLAST` solo en la última palabra** del paquete | El diseño anterior nunca bajaba `tlast_reg`: tras el primer paquete, cada palabra era un paquete |
| **`TVALID` respeta `TREADY`** y obedece a un *enable* | Antes estaba fijo a 1. Ahora, si el DMA no da abasto, la muestra se pierde y **se cuenta** |
| **Una FIFO en modo paquete por rampa** | Sin ella, una rampa lenta bloquea el switch y las demás se desbordan (abajo) |
| **HP0 con su propio interconnect** (`axi_mem_intercon`) | Si S2MM y SG comparten el crossbar de los registros (lo que hace *Connection Automation*), el S2MM escribe a ~180 MB/s; separado, a ~315 MB/s (medido en la guía 6) |
| **AXI GPIO** para control y estado | Sirve igual desde Vitis, PYNQ y C en Linux; el VIO de antes solo servía por JTAG |

### Por qué hace falta la FIFO en modo paquete

El switch entrega el bus a una rampa y **no lo suelta hasta su `TLAST`**: el MCDMA necesita cada
paquete entero, sin palabras de otros canales en medio. Si la rampa saca una muestra cada 10
ciclos, un paquete de 512 palabras ocupa el switch 5120 ciclos, y mientras tanto las otras tres
rampas pierden muestras **aunque el DMA esté sobrado**.

Una *AXI4-Stream Data FIFO* en **modo paquete** retiene cada paquete hasta ver su `TLAST` y solo
entonces lo pasa al switch, a una palabra por ciclo. Una rampa solo pierde muestras si su FIFO se
llena, es decir, si el DMA de verdad no da abasto. Con 2048 palabras y paquetes de 512, cada canal
aguanta 4 paquetes de retraso.

### Dos trampas del AXI4-Stream Switch

En `axis_switch_v1_1` de Vivado 2022.2 los valores por defecto no sirven:

1. **Rango de `TDEST`.** `M00` acepta por defecto solo `TDEST` 0..0. Una palabra fuera de rango da
   *decode error* y **se descarta** sin avisar: los canales 2, 3 y 4 desaparecerían. Hay que poner
   *High TDEST* = `0x3`.
2. **Arbitraje.** Por defecto *Arbitrate on TLAST* = No y *Max transfers* = 1: el switch
   re-arbitra **tras cada palabra**. Mezclaría paquetes de varios canales y, aun con una sola rampa,
   el stream va a **media velocidad** (pierde un ciclo en cada re-arbitraje). Hay que poner
   *Arbitrate on TLAST* = Yes y *Max transfers* = 0.

Al re-customizar o recrear otros bloques del BD, el switch puede volver a esos valores por defecto.
Compruébalo (paso 12) cada vez que edites el BD.

---

## 5.2 El generador `axis_ramp.vhd`

### Qué hace

| Señal | Contenido |
|---|---|
| `TDATA[31:28]` | `CHANNEL` (1..4) |
| `TDATA[27:0]` | Contador de muestras, **continuo entre paquetes**. Un salto = muestras perdidas |
| `TLAST` | Solo en la palabra `PKT_WORDS` del paquete |
| `TUSER[15:0]` | Número de paquete (0, 1, 2…). Un salto = paquete perdido |
| `TDEST[3:0]` | `CHANNEL − 1`: el MCDMA lo entrega al canal S2MM `CHANNEL` |
| `TID[7:0]` | `CHANNEL`, la misma comprobación que en la iteración 1 |
| `overflow[7:0]` | Muestras perdidas desde el último arranque (satura en 255) |

Se comporta como un ADC:

- Cada `periodo` ciclos de reloj "llega una muestra". Con `periodo` 0 o 1 llega una por ciclo
  (100 Msps = 400 MB/s por canal).
- Si cuando llega la muestra la salida sigue ocupada (`TREADY = 0`), la muestra **se pierde**:
  el contador avanza igual (deja un hueco en los datos) y sube `overflow`.
- Al habilitarla (estando parada), todo arranca de cero: muestra 0, paquete 0, `overflow` 0.
- Al deshabilitarla, **termina el paquete en curso** y se para. Nunca deja paquetes a medias.

### Registros del AXI GPIO

| Registro | Bits | Significado |
|---|---|---|
| `GPIO_DATA` (0x00), canal 1, salida | `[3:0]` | enable de las rampas 1..4 (bit 0 = canal 1) |
| | `[15:4]` | sin uso (0) |
| | `[31:16]` | periodo en ciclos de 10 ns, común a las 4 rampas |
| `GPIO2_DATA` (0x08), canal 2, entrada | `[7:0]` | `overflow` de la rampa 1 |
| | `[15:8]`, `[23:16]`, `[31:24]` | `overflow` de las rampas 2, 3, 4 |

Cada rampa recibe los 32 bits de control y toma ella misma su bit de enable (`ctrl(CHANNEL−1)`) y
el periodo: en el BD las cuatro se conectan directamente a `gpio_io_o`, sin bloques *Slice*.

### Paso 1 – Crear `src/axis_ramp.vhd`

Crea el archivo **`src/axis_ramp.vhd`** y pega esto:

```vhdl
-- axis_ramp.vhd
-- Generador de rampa AXI4-Stream que se comporta como un ADC:
--   * Cada PERIOD ciclos de reloj "llega una muestra" (PERIOD 0 o 1 = una por ciclo).
--   * La muestra sale por un registro de salida de una palabra. Si cuando llega la
--     siguiente el registro sigue lleno (TREADY = 0), la muestra se PIERDE: el valor de
--     la rampa avanza igual y se cuenta un overflow. El PS ve el hueco en los datos.
--   * Paquetes de PKT_WORDS palabras: TLAST solo en la ultima, TUSER = numero de paquete.
--   * TDATA = CHANNEL(4 bits) & contador de muestras (28 bits), continuo entre paquetes.
--   * TDEST = CHANNEL - 1 (canal S2MM del MCDMA), TID = CHANNEL.
--   * ctrl (desde el AXI GPIO): bit CHANNEL-1 = enable, [31:16] = periodo.
--     Al poner enable a 1 (estando parada) todo arranca de cero: muestra 0, paquete 0,
--     overflows 0. Al ponerlo a 0 termina el paquete en curso y se para.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity axis_ramp is
  generic (
    CHANNEL   : integer range 1 to 15    := 1;    -- canal S2MM del MCDMA (1..4)
    PKT_WORDS : integer range 2 to 65536 := 512   -- palabras de 32 bits por paquete
  );
  port (
    aclk          : in  std_logic;
    aresetn       : in  std_logic;
    ctrl          : in  std_logic_vector(31 downto 0);
    overflow      : out std_logic_vector(7 downto 0);   -- muestras perdidas (satura en 255)
    m_axis_tvalid : out std_logic;
    m_axis_tready : in  std_logic;
    m_axis_tdata  : out std_logic_vector(31 downto 0);
    m_axis_tlast  : out std_logic;
    m_axis_tid    : out std_logic_vector(7 downto 0);
    m_axis_tdest  : out std_logic_vector(3 downto 0);
    m_axis_tuser  : out std_logic_vector(15 downto 0)
  );
end entity axis_ramp;

architecture rtl of axis_ramp is

  attribute X_INTERFACE_INFO      : string;
  attribute X_INTERFACE_PARAMETER : string;
  attribute X_INTERFACE_INFO      of aclk    : signal is "xilinx.com:signal:clock:1.0 aclk CLK";
  attribute X_INTERFACE_PARAMETER of aclk    : signal is "ASSOCIATED_BUSIF m_axis, ASSOCIATED_RESET aresetn";
  attribute X_INTERFACE_INFO      of aresetn : signal is "xilinx.com:signal:reset:1.0 aresetn RST";
  attribute X_INTERFACE_PARAMETER of aresetn : signal is "POLARITY ACTIVE_LOW";

  signal enable   : std_logic;
  signal period   : unsigned(15 downto 0);

  signal running  : std_logic;
  signal div_cnt  : unsigned(15 downto 0);
  signal sample   : unsigned(27 downto 0);
  signal word_cnt : integer range 0 to PKT_WORDS-1;
  signal pkt_cnt  : unsigned(15 downto 0);
  signal ovf_cnt  : unsigned(7 downto 0);

  signal tvalid_r : std_logic;
  signal tdata_r  : std_logic_vector(31 downto 0);
  signal tlast_r  : std_logic;
  signal tuser_r  : std_logic_vector(15 downto 0);

begin

  enable <= ctrl(CHANNEL-1);
  period <= unsigned(ctrl(31 downto 16));

  process(aclk)
  begin
    if rising_edge(aclk) then
      if aresetn = '0' then
        running  <= '0';
        div_cnt  <= (others => '0');
        sample   <= (others => '0');
        word_cnt <= 0;
        pkt_cnt  <= (others => '0');
        ovf_cnt  <= (others => '0');
        tvalid_r <= '0';
        tdata_r  <= (others => '0');
        tlast_r  <= '0';
        tuser_r  <= (others => '0');
      else
        -- La palabra de salida se consumio en este ciclo
        if tvalid_r = '1' and m_axis_tready = '1' then
          tvalid_r <= '0';
        end if;

        if running = '0' then
          -- Parada: arranca de cero cuando se habilita y la salida esta vacia
          if enable = '1' and tvalid_r = '0' then
            running  <= '1';
            div_cnt  <= (others => '0');
            sample   <= (others => '0');
            word_cnt <= 0;
            pkt_cnt  <= (others => '0');
            ovf_cnt  <= (others => '0');
          end if;

        elsif div_cnt /= 0 then
          div_cnt <= div_cnt - 1;

        else
          -- Llega una muestra
          if period > 1 then
            div_cnt <= period - 1;
          end if;

          if word_cnt = 0 and enable = '0' then
            -- Deshabilitada entre paquetes: se para
            running <= '0';
          else
            sample <= sample + 1;
            if tvalid_r = '0' or m_axis_tready = '1' then
              -- Hay sitio: la muestra sale
              tvalid_r <= '1';
              tdata_r  <= std_logic_vector(to_unsigned(CHANNEL, 4)) & std_logic_vector(sample);
              tuser_r  <= std_logic_vector(pkt_cnt);
              if word_cnt = PKT_WORDS-1 then
                tlast_r  <= '1';
                word_cnt <= 0;
                pkt_cnt  <= pkt_cnt + 1;
              else
                tlast_r  <= '0';
                word_cnt <= word_cnt + 1;
              end if;
            elsif ovf_cnt /= 255 then
              -- Salida llena: la muestra se pierde
              ovf_cnt <= ovf_cnt + 1;
            end if;
          end if;
        end if;
      end if;
    end if;
  end process;

  m_axis_tvalid <= tvalid_r;
  m_axis_tdata  <= tdata_r;
  m_axis_tlast  <= tlast_r;
  m_axis_tuser  <= tuser_r;
  m_axis_tid    <= std_logic_vector(to_unsigned(CHANNEL, 8));
  m_axis_tdest  <= std_logic_vector(to_unsigned(CHANNEL-1, 4));
  overflow      <= std_logic_vector(ovf_cnt);

end architecture rtl;
```

Dos detalles del código:

- **El registro de salida se libera y se carga en el mismo ciclo.** La condición para sacar una
  muestra es `tvalid_r = '0' or m_axis_tready = '1'`: si el switch acepta la palabra actual en
  este flanco, la nueva entra sin perder un ciclo (en VHDL gana la última asignación del proceso).
- **Los atributos `X_INTERFACE_*`** le dicen al IP Integrator que `aclk` es el reloj del bus
  `m_axis` y que `aresetn` es activo en bajo. No se fija `FREQ_HZ`: la propaga el BD desde FCLK_CLK0.

## 5.3 Paso 2 – Simular antes de tocar el BD

El testbench [`sim/tb_axis_ramp.vhd`](../sim/tb_axis_ramp.vhd) instancia la rampa como canal 3 con
paquetes de 8 palabras y revisa **cada palabra aceptada**: canal, `TID`, `TDEST`, `TUSER`, `TLAST`,
continuidad (los huecos se suman como muestras perdidas) y la regla de AXI4-Stream (con
`TVALID = 1` y `TREADY = 0` nada cambia hasta el *handshake*).

En **Git Bash**, desde la raíz del repo (usa el `xsim` de Vivado 2022.2, sin GUI):

```bash
./sim/run_tb_axis_ramp.sh
```

Salida esperada:

```
Note: OK   fase 0: con enable de otros canales no sale nada
Note: OK   fase 1: 5 paquetes, perdidas 0
Note: OK   fase 2: se para al final del paquete (48 palabras)
Note: OK   fase 2: parada de verdad
Note: OK   fase 3: 10 paquetes, perdidas 0, overflow 0
Note: OK   fase 4: perdidas en los datos 108 = overflow 108
Note: OK   fase 4: termina en limite de paquete
Note: OK   fase 5: rearranque con overflow 0
Note: TEST PASSED (264 palabras, 0 errores)
```

La fase 4 es la importante: con `TREADY` aleatorio se pierden muestras, y **los huecos que ve el
receptor coinciden exactamente con el contador `overflow`**, lo mismo que comprobaremos en el PS.
El testbench detecta un `TLAST` que nunca baja y una salida que no espera a `TREADY` (probado con
versiones rotas a propósito).

Opcional: `./sim/run_tb_axis_chain.sh` (~1 min) simula rampa → FIFO en modo paquete → switch con
los IP reales de Vivado y mide el caudal en las dos configuraciones de arbitraje del switch:
`tlast` da ~1 palabra/ciclo (0,998) y `word` (la de por defecto) 0,500.

## 5.4 Paso 3 – El proyecto Hog `mcdma_ramp`

Ya están en el repo:

- `Top/mcdma_ramp/hog.conf`: el mismo part, board y propiedades que `mcdma`.
- `Top/mcdma_ramp/list/`: `axis_ramp.vhd`, el `.bd` y el wrapper.
- `Top/mcdma_ramp/post-bitstream.tcl`: copia el XSA a **`Products/mcdma_ramp_bd_wrapper.xsa`**
  (el del loopback, `Products/mcdma_bd_wrapper.xsa`, no se toca).

El BD también está en el repo: en otro PC, `CREATE` lo importa tal cual y puedes saltar al paso 15.
Los pasos 4–14 explican cómo se construye.

Con `src/axis_ramp.vhd` ya creado (la lista lo nombra), en **Git Bash**:

```bash
./hog.sh CREATE mcdma_ramp
```

`hog.sh` encuentra Vivado 2022.2 en `C:\Xilinx` o `D:\Xilinx` (o en `XILINX_ROOT`). Abre
`Projects/mcdma_ramp/mcdma_ramp.xpr` con Vivado 2022.2.

## 5.5 Block design

### Paso 4 – Crear el BD en la carpeta correcta ⚠️

*Create Block Design*:

- **Design name:** `mcdma_ramp_bd` (el `.gitignore` espera exactamente este nombre).
- **Directory:** la carpeta **`BD`** del repo.

### Paso 5 – Zynq7 PS

Igual que en la [guía 2, paso 2](02_block_design.md#paso-2--zynq7-processing-system): *Block
Automation* con *Apply Board Preset*, **S AXI HP0** (64 bits), **M AXI GP0**, **FCLK_CLK0 = 100
MHz** e **IRQ_F2P**.

### Paso 6 – AXI MCDMA, solo S2MM

Como en la guía 2, con una diferencia: **desmarca *Read Channel (MM2S)***.

| Opción | Valor |
|---|---|
| Enable Asynchronous Clocks / Control-Status Stream | ❌ / ❌ |
| Enable Interrupts per channel | ✅ |
| Width of Buffer Length Register | **23** |
| Address Width | 32 |
| Read Channel (MM2S) | **❌** |
| Write Channel (S2MM) | ✅, **4 canales**, 32 / 32 / burst 16, sin *unaligned* |

Deben quedar `S_AXIS_S2MM` y `s2mm_ch1_introut` … `s2mm_ch4_introut`, sin nada de MM2S.

### Paso 7 – Las cuatro rampas (module reference)

1. Clic derecho en el lienzo → **Add Module…** → `axis_ramp`.
2. Doble clic en el bloque → **CHANNEL = 1**, `PKT_WORDS` = 512 (por defecto).
3. Repite hasta tener `axis_ramp_0` … `axis_ramp_3` con **CHANNEL = 1, 2, 3, 4**.

El pin `m_axis` debe aparecer como bus (con **+**) y, en sus propiedades (*CONFIG*),
`TDATA_NUM_BYTES 4`, `HAS_TLAST 1`, `TID_WIDTH 8`, `TDEST_WIDTH 4`, `TUSER_WIDTH 16`.

### Paso 8 – Una FIFO en modo paquete por rampa

Añade **AXI4-Stream Data FIFO** ×4 (`axis_data_fifo_0..3`). En cada una:

| Opción | Valor |
|---|---|
| FIFO depth | **2048** |
| Enable packet mode | **Yes** |
| Independent clocks | No |

Conecta `axis_ramp_N.m_axis → axis_data_fifo_N.S_AXIS`. Vuelve a abrir una FIFO y comprueba que
heredó `TDEST width = 4`, `TID width = 8`, `TUSER width = 16` y TLAST (con `TDEST` en 0, todo
llegaría al canal 1).

### Paso 9 – AXI4-Stream Switch 4:1 (solo añadir y conectar)

Añade **AXI4-Stream Switch** y conecta `axis_data_fifo_N.M_AXIS → axis_switch_0.S0N_AXIS`
(N = 0..3) y `axis_switch_0.M00_AXIS → axi_mcdma_0.S_AXIS_S2MM`. **No lo configures todavía**: sus
campos de señal (TLAST, TID, TDEST, TUSER) se heredan de las FIFO al validar el diseño, y hasta
entonces la opción de arbitrar en TLAST sale en gris. Se configura en el paso 12.

### Paso 10 – AXI GPIO

Añade **AXI GPIO**:

| Opción | Valor |
|---|---|
| GPIO: All Outputs, width | ✅, **32**, default value `0x00000000` (rampas paradas) |
| Enable Dual Channel | ✅ |
| GPIO 2: All Inputs, width | ✅, **32** |

*Board interface* = *Custom* (que no saque los GPIO a pines de la placa). Despliega el bus `GPIO`
(el **+**) y conecta `gpio_io_o[31:0]` al `ctrl` de las cuatro rampas.

Añade un **Concat** de 4 entradas de 8 bits para el estado y conecta `dout[31:0] →
axi_gpio_0.gpio2_io_i`:

| Entrada | Señal | Bits de `gpio2_io_i` |
|---|---|---|
| In0 | `axis_ramp_0.overflow` | `[7:0]` |
| In1 | `axis_ramp_1.overflow` | `[15:8]` |
| In2 | `axis_ramp_2.overflow` | `[23:16]` |
| In3 | `axis_ramp_3.overflow` | `[31:24]` |

### Paso 11 – Buses AXI, relojes y resets

Dos caminos separados, como en la iteración 1:

1. **Registros (GP0).** *Run Connection Automation* marcando **solo** `axi_gpio_0/S_AXI` y
   `axi_mcdma_0/S_AXI_LITE` (master `M_AXI_GP0`, reloj `FCLK_CLK0`). Crea `ps7_0_axi_periph` (1×2)
   y `rst_ps7_0_100M`.
2. **Memoria (HP0), a mano.** No uses la automatización para `M_AXI_S2MM` ni `M_AXI_SG`: los
   metería en el mismo interconnect de los registros. *Add IP* → **AXI Interconnect**, renómbralo
   **`axi_mem_intercon`**, con **2 esclavos y 1 maestro**:

   | Pin de `axi_mem_intercon` | Conectar a |
   |---|---|
   | `S00_AXI` | `axi_mcdma_0/M_AXI_S2MM` |
   | `S01_AXI` | `axi_mcdma_0/M_AXI_SG` |
   | `M00_AXI` | `processing_system7_0/S_AXI_HP0` |
   | `ACLK`, `S00_ACLK`, `S01_ACLK`, `M00_ACLK` | `FCLK_CLK0` |
   | `ARESETN`, `S00_ARESETN`, `S01_ARESETN`, `M00_ARESETN` | `rst_ps7_0_100M/peripheral_aresetn` |

3. **Resto de relojes y resets, a mano.** Todo pin de reloj a `FCLK_CLK0`: los del MCDMA, las 4
   rampas (`aclk`), las 4 FIFO (`s_axis_aclk`), el switch (`aclk`), `S_AXI_HP0_ACLK` y
   `M_AXI_GP0_ACLK`. Resets desde `peripheral_aresetn`: rampas (`aresetn`), FIFO
   (`s_axis_aresetn`), switch (`aresetn`), MCDMA (`axi_resetn`) y GPIO.

**Valida (F6) hasta que no quede ningún error.** Las advertencias pueden quedar.

### Paso 12 – Configurar el switch

Doble clic en `axis_switch_0`. Pestaña *Switch Properties*:

| Opción | Valor |
|---|---|
| Number of slave / master interfaces | **4** / **1** |
| Use control register routing | **No** (enruta por `TDEST`) |
| TDATA 4 bytes, TLAST Yes, TID 8, TDEST 4, TUSER 16 | heredados (*AUTO*); compruébalos |
| **Arbitrate on TLAST transfer** | **Yes** (primero) |
| **Arbitrate on maximum number of transfers** | **0** (después: con TLAST en No no admite 0) |
| Arbitrate on number of LOW TVALID cycles | 0 |
| Arbiter Algorithm | Round-Robin |

Pestaña *Routing*: **M00 Base TDEST = `0x0`, High TDEST = `0x3`**.

Tras OK, comprueba en la consola Tcl que se guardó:

```tcl
get_property -dict [list CONFIG.ARB_ON_TLAST CONFIG.ARB_ON_MAX_XFERS CONFIG.M00_AXIS_HIGHTDEST] [get_bd_cells axis_switch_0]
```

Debe decir `1`, `0` y `0x00000003`. Repite esta comprobación cada vez que edites el BD.

### Paso 13 – Interrupciones y Address Editor

**Concat de 4 entradas** → `PS.IRQ_F2P`:

| Entrada | Señal | IRQ_F2P | ID en el GIC |
|---|---|---|---|
| In0 | `s2mm_ch1_introut` | 0 | **61** |
| In1 | `s2mm_ch2_introut` | 1 | **62** |
| In2 | `s2mm_ch3_introut` | 2 | **63** |
| In3 | `s2mm_ch4_introut` | 3 | **64** |

En la iteración 1 los canales S2MM eran 65..68 (antes iban los 4 MM2S); aquí quedan en 61..64.

*Address Editor* (si algo sale en *Unassigned*: clic derecho → **Assign All**):

- `processing_system7_0/Data` → `axi_gpio_0` en **`0x4120_0000`** y `axi_mcdma_0` en
  **`0x43C0_0000`**, 64K cada uno.
- `axi_mcdma_0` → `Data_SG` y `Data_S2MM` → `HP0_DDR_LOWOCM` en **`0x0000_0000`, 512M**.

### Paso 14 – Wrapper, Hog y commit

1. *Validate Design* (F6) sin errores y guarda.
2. *Create HDL Wrapper → Let Vivado manage* → `BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd`.
3. Marca el wrapper como top y regenera las listas con los **botones de Hog**:

   ```
   Top/mcdma_ramp/list/ips.src             BD/mcdma_ramp_bd/mcdma_ramp_bd.bd
   Top/mcdma_ramp/list/xil_defaultlib.src  src/axis_ramp.vhd 93
                                           BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd top=mcdma_ramp_bd_wrapper 93
   ```

4. **Cierra Vivado.** Si aparece una carpeta `NA/` (en la raíz o en `Hog/Tcl/`), bórrala.
5. Commit del `.bd`, el wrapper y `Top/mcdma_ramp`, en **Git Bash**. `git status --short` debe
   quedar vacío:

   ```bash
   git add BD/mcdma_ramp_bd/mcdma_ramp_bd.bd BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd Top/mcdma_ramp
   git commit -m "Add mcdma_ramp block design: 4 PL ramps, packet FIFOs and AXIS switch into MCDMA S2MM"
   ```

**El wrapper y el `-dirty`.** Vivado regenera el wrapper (solo cambia la línea `--Date`) cuando el
`.bd` es más nuevo que él: al cerrar la GUI o durante el build. Si cambió, **haz commit** de él,
no lo descartes. Si queda modificado, el build sale `-dirty`: el hardware es el mismo, pero la
versión no queda limpia hasta el siguiente build.

## 5.6 Paso 15 – Bitstream y XSA

Con la GUI cerrada y todo en commit, desde una ventana de **Git Bash** (desde PowerShell, `hog.sh`
abre una ventana aparte que se cierra al terminar y no ves la salida):

```bash
./hog.sh WORKFLOW -recreate mcdma_ramp
```

No lo interrumpas aunque se quede callado unos minutos. El XSA queda en
**`Products/mcdma_ramp_bd_wrapper.xsa`** y se versiona en git. Pégame el final del log.

Resultado de referencia (`mcdma_ramp-v0.0.0-962B830-dirty`, dirty solo por la fecha del wrapper):
**WNS +1.023 ns**, WHS +0.022 ns, 4979 LUT (9.4 %), 7189 FF (6.8 %), 18.5 BRAM (las 4 FIFO de
2048 más las del MCDMA). Siguiente: [guía 6, Vitis](06_vitis_rampas.md).

## Checklist del hardware

- [x] `./sim/run_tb_axis_ramp.sh` → `TEST PASSED`.
- [x] `./hog.sh CREATE mcdma_ramp` crea el proyecto con `axis_ramp`.
- [x] MCDMA solo S2MM, 4 canales; `s2mm_ch1..4_introut` en `IRQ_F2P[3:0]` (GIC 61..64).
- [x] 4 rampas con `CHANNEL` 1..4; 4 FIFO de 2048 en modo paquete que propagan `TDEST`.
- [x] Switch: arbitra en `TLAST`, *max transfers* 0, `M00` con `TDEST` 0..3 (comprobado en Tcl).
- [x] AXI GPIO: canal 1 salida → `ctrl` de las rampas; canal 2 entrada ← overflow.
- [x] GP0 → `ps7_0_axi_periph` 1×2 (GPIO, MCDMA); S2MM y SG → `axi_mem_intercon` 2×1 → HP0.
- [x] Wrapper, listas de Hog y `.bd` en commit; XSA sin violaciones de timing en `Products/`.

## Lo que viene en Vitis

Con `periodo` P, cada rampa produce 400/P MB/s y las cuatro juntas 1600/P MB/s. El stream del
S2MM (32 bits a 100 MHz) admite 400 MB/s, y el S2MM escribe en la DDR a ~315 MB/s (guía 6). Con
**P ≥ 6** (≤ 267 MB/s) debería caber todo; con P = 4 o 5 estamos en el límite. La etapa 3 bajará P
hasta ver overflow.
