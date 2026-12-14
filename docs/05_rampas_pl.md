# 5. Iteración 2: rampas generadas en el PL → S2MM → PS

En la iteración 1 los datos salían de la DDR (MM2S) y volvían a ella (S2MM). Ahora el origen es
**hardware**: cuatro generadores de rampa en el PL que se comportan como un ADC, cada uno con su
canal del MCDMA. El PS solo recibe (S2MM).

Esta parte es hardware. Igual que en la [guía 2](02_block_design.md), **el BD lo haces tú** en la GUI
y lo revisamos paso a paso. Lo nuevo es el archivo VHDL propio, `src/axis_ramp.vhd`: también lo
escribes tú (lo copias de aquí). El testbench y su script ya están en el repo.

| Etapa | Qué | Estado |
|---|---|---|
| HW | `axis_ramp.vhd` + simulación + BD `mcdma_ramp_bd` + bitstream | ⏳ |
| Vitis 1 | Una rampa (canal 1): continuidad, `TDEST`, `TID`, `TUSER` | — |
| Vitis 2 | Cuatro rampas a la vez | — |
| Vitis 3 | Streaming continuo con anillo de descriptores; caudal máximo sin overflow | — |

Las etapas Vitis van en su propia guía (`docs/06_…`) cuando el bitstream esté listo.

---

## 5.1 Arquitectura

```
                 AXI GPIO (2 canales)
  PS ── GP0 ──►  gpio_io_o[31:0]  ─────────────┬──────────┬──────────┬──────────┐ ctrl
                 gpio2_io_i[31:0] ◄─ Concat ◄──┼─ ovf ────┼─ ovf ────┼─ ovf ────┼─ ovf
                                               ▼          ▼          ▼          ▼
                                          axis_ramp  axis_ramp  axis_ramp  axis_ramp
                                           CH = 1     CH = 2     CH = 3     CH = 4
                                               │          │          │          │
                                          FIFO pkt   FIFO pkt   FIFO pkt   FIFO pkt   (2048, modo paquete)
                                               └────┬─────┴────┬─────┴──────────┘
                                                    ▼  AXI4-Stream Switch 4:1 (arbitra en TLAST)
                                              MCDMA.S_AXIS_S2MM ──► M_AXI_S2MM ─► HP0 ─► DDR
                                              (canal = TDEST + 1)
  IRQ_F2P[3:0] ◄─ Concat ◄─ s2mm_ch1..4_introut        Todo a FCLK_CLK0 = 100 MHz
```

Las decisiones, y qué corrigen del intento anterior (`mcdma_linux_test/pynq_bd`):

| Decisión | Por qué |
|---|---|
| **Proyecto Hog nuevo** `mcdma_ramp`, BD `mcdma_ramp_bd` | El bitstream del loopback (`mcdma`) queda intacto y reproducible; la iteración 3 lo vuelve a usar |
| **Todo a 100 MHz** (FCLK_CLK0), sin clock wizard | Sin cruces de dominio de reloj. La frecuencia de muestreo se simula con el *periodo* de la rampa |
| **MCDMA solo S2MM** (4 canales) | No hay nada que transmitir; quedan 4 interrupciones en lugar de 8 |
| **`TLAST` solo en la última palabra** del paquete | El diseño anterior nunca bajaba `tlast_reg`: tras el primer paquete, cada palabra era un paquete |
| **`TVALID` respeta `TREADY`** y obedece a un *enable* | Antes estaba fijo a 1. Ahora, si el DMA no da abasto, la muestra se pierde y **se cuenta** |
| **Una FIFO en modo paquete por rampa** | Ver abajo: sin ella, una rampa lenta bloquea el switch y las demás se desbordan |
| **AXI GPIO** para control y estado | Sirve igual desde Vitis, PYNQ y C en Linux; el VIO de antes solo servía por JTAG |

### Por qué hace falta la FIFO en modo paquete

El switch entrega el bus a una rampa y **no lo suelta hasta su `TLAST`**: el MCDMA necesita cada
paquete entero y seguido, sin palabras de otros canales en medio. Si la rampa saca una muestra
cada 10 ciclos, un paquete de 512 palabras ocupa el switch 5120 ciclos. Durante ese tiempo las
otras tres rampas no pueden sacar nada y pierden muestras, **aunque el DMA esté sobrado**.

Una *AXI4-Stream Data FIFO* en **modo paquete** retiene cada paquete hasta tenerlo completo
(hasta ver su `TLAST`), y solo entonces lo pasa al switch, a una palabra por ciclo. Así el switch
siempre mueve paquetes a toda velocidad, y una rampa solo pierde muestras si su FIFO se llena,
es decir, si el DMA de verdad no da abasto. Con 2048 palabras de profundidad y paquetes de 512,
cada canal aguanta 4 paquetes de retraso.

### Dos trampas del AXI4-Stream Switch (vistas en su HDL)

En `axis_switch_v1_1` de Vivado 2022.2:

1. **Rango de `TDEST`.** Con enrutado por `TDEST`, el maestro `M00` acepta por defecto solo
   `TDEST` entre `0x0` y `0x0`. Una palabra con `TDEST` fuera de rango da *decode error* y **se
   descarta** sin avisar: los canales 2, 3 y 4 desaparecerían. Hay que poner *High TDEST* = `0x3`.
2. **Arbitraje.** Por defecto *Arbitrate on TLAST* = No y *Max transfers* = 1: el switch
   **cambia de rampa en cada palabra** y mezclaría paquetes de varios canales. Hay que poner
   *Arbitrate on TLAST* = Yes y *Max transfers* = 0 (desactivado).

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

### Registros del AXI GPIO (mapa que usaremos en Vitis)

| Registro | Bits | Significado |
|---|---|---|
| `GPIO_DATA` (0x00), canal 1, salida | `[3:0]` | enable de las rampas 1..4 (bit 0 = canal 1) |
| | `[15:4]` | sin uso (0) |
| | `[31:16]` | periodo en ciclos de 10 ns, común a las 4 rampas |
| `GPIO2_DATA` (0x08), canal 2, entrada | `[7:0]` | `overflow` de la rampa 1 |
| | `[15:8]`, `[23:16]`, `[31:24]` | `overflow` de las rampas 2, 3, 4 |

Cada rampa recibe los 32 bits de control y toma ella misma su bit de enable (`ctrl(CHANNEL−1)`)
y el periodo. Así en el BD no hacen falta bloques *Slice*: las cuatro se conectan directamente a
`gpio_io_o`.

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

- **El registro de salida se libera y se carga en el mismo ciclo.** La condición para sacar
  una muestra es `tvalid_r = '0' or m_axis_tready = '1'`: si el switch está aceptando la palabra
  actual en este flanco, la nueva entra sin perder un ciclo. Por eso el `tvalid_r <= '0'` del
  principio del proceso lo pisa el `tvalid_r <= '1'` de más abajo: en VHDL gana la última
  asignación a una señal dentro del proceso.
- **Los atributos `X_INTERFACE_*`** le dicen al IP Integrator que `aclk` es el reloj del bus
  `m_axis` y que `aresetn` es activo en bajo. Las señales `m_axis_*` las reconoce solo por el
  nombre como un bus AXI4-Stream. A diferencia del diseño anterior, **no** se fija `FREQ_HZ`:
  la frecuencia la propaga el BD desde FCLK_CLK0.

## 5.3 Paso 2 – Simular antes de tocar el BD

El testbench [`sim/tb_axis_ramp.vhd`](../sim/tb_axis_ramp.vhd) ya está en el repo. Instancia la
rampa como canal 3 con paquetes de 8 palabras, y un monitor revisa **cada palabra aceptada**:
canal, `TID`, `TDEST`, `TUSER`, `TLAST` en su sitio, que la rampa crezca (los huecos se suman como
muestras perdidas) y la regla de AXI4-Stream: con `TVALID = 1` y `TREADY = 0` nada puede cambiar
hasta el *handshake*.

En **Git Bash**, desde la raíz del repo (usa el `xsim` de Vivado 2022.2, sin GUI ni proyecto):

```bash
./sim/run_tb_axis_ramp.sh
```

Salida esperada (ya probada con el código de arriba):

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
receptor en los datos coinciden exactamente con el contador `overflow`**. Es lo mismo que
comprobaremos en el PS.

Para ver que el testbench no pasa "porque sí", lo probé también con dos versiones rotas a
propósito, y las dos fallan:

- `TLAST` que nunca baja (el bug del diseño anterior) → `ERROR: TLAST en la palabra 0`.
- Salida que se sobrescribe sin esperar `TREADY` → `ERROR: payload cambio sin handshake`.

Los archivos de la simulación quedan en `sim/work/`, que git ignora.

## 5.4 Paso 3 – El proyecto Hog `mcdma_ramp`

Ya están en el repo:

- `Top/mcdma_ramp/hog.conf`: el mismo part, board y propiedades que `mcdma`.
- `Top/mcdma_ramp/list/xil_defaultlib.src`: de momento solo `src/axis_ramp.vhd 93`.
- `Top/mcdma_ramp/post-bitstream.tcl`: copia el XSA a **`Products/mcdma_ramp_bd_wrapper.xsa`**.
  El del loopback (`Products/mcdma_bd_wrapper.xsa`) no se toca.
- `.gitignore`: las mismas reglas del BD para `BD/mcdma_ramp_bd/`.

Con `src/axis_ramp.vhd` ya creado (si no existe, `CREATE` falla porque la lista lo nombra), en
**Git Bash**:

```bash
./hog.sh CREATE mcdma_ramp
```

Abre `Projects/mcdma_ramp/mcdma_ramp.xpr` con Vivado 2022.2. En *Sources* debe aparecer
`axis_ramp` (de momento como top, por ser el único archivo; lo cambiamos en el paso 14).

## 5.5 Block design

### Paso 4 – Crear el BD en la carpeta correcta ⚠️

*Create Block Design*:

- **Design name:** `mcdma_ramp_bd` (el `.gitignore` espera exactamente este nombre).
- **Directory:** la carpeta **`BD`** del repo (`C:/GitHub/PYNQ_MultichannelDma_prj/BD`).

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

Comprueba que desaparecen `M_AXI_MM2S`, `M_AXIS_MM2S` y las `mm2s_chX_introut`, y que quedan
`S_AXIS_S2MM` y `s2mm_ch1_introut` … `s2mm_ch4_introut`.

### Paso 7 – Las cuatro rampas (module reference)

1. Clic derecho en el lienzo → **Add Module…** → `axis_ramp`.
2. Doble clic en el bloque → **CHANNEL = 1**, `PKT_WORDS` = 512 (por defecto).
3. Repite hasta tener `axis_ramp_0` … `axis_ramp_3` con **CHANNEL = 1, 2, 3, 4**.

Selecciona el pin `m_axis` de una rampa y mira sus propiedades (*Block Interface Properties* →
*CONFIG*). Debe decir `TDATA_NUM_BYTES 4`, `HAS_TLAST 1`, `TID_WIDTH 8`, `TDEST_WIDTH 4`,
`TUSER_WIDTH 16`. Si el bloque no muestra `m_axis` como bus (con el **+**), avísame antes de seguir.

### Paso 8 – Una FIFO en modo paquete por rampa

Añade **AXI4-Stream Data FIFO** ×4 (`axis_data_fifo_0..3`). En cada una:

| Opción | Valor |
|---|---|
| FIFO depth | **2048** |
| Enable packet mode | **Yes** |
| Independent clocks | No |

Conecta `axis_ramp_N.m_axis → axis_data_fifo_N.S_AXIS`. Después vuelve a abrir una FIFO y
comprueba que heredó `TDEST width = 4`, `TID width = 8`, `TUSER width = 16` y TLAST. Como en la
iteración 1: si `TDEST` aparece en 0, todos los paquetes llegarían al canal 1.

### Paso 9 – AXI4-Stream Switch 4:1 (solo añadir y conectar)

Añade **AXI4-Stream Switch** y conecta `axis_data_fifo_N.M_AXIS → axis_switch_0.S0N_AXIS`
(N = 0..3) y `axis_switch_0.M00_AXIS → axi_mcdma_0.S_AXIS_S2MM`. **No lo configures todavía**: eso es
el paso 12.

> ⚠️ **Por qué esperar (lo que pasó al armarlo).** Los campos de señal del switch (TDATA, TLAST,
> TID, TDEST, TUSER) están en *AUTO*: los hereda de las FIFO cuando *Validate Design* propaga las
> propiedades del bus, y **la validación no propaga si hay errores de reloj**. Antes de eso el
> switch muestra TDATA 1 byte, TLAST No y TID/TDEST/TUSER 0, y *Arbitrate on TLAST transfer*
> aparece **en gris**: el GUI solo lo habilita con TLAST y más de un esclavo
> (`update_PARAM_VALUE.ARB_ON_TLAST` en `axis_switch_v1_1.tcl`).

### Paso 10 – AXI GPIO

Añade **AXI GPIO**:

| Opción | Valor |
|---|---|
| GPIO: All Outputs, width | ✅, **32**, default value `0x00000000` (rampas paradas) |
| Enable Dual Channel | ✅ |
| GPIO 2: All Inputs, width | ✅, **32** |

No dejes que *Connection Automation* saque los GPIO a pines de la placa (*Board interface* =
*Custom*). Despliega el bus `GPIO` (el **+**) y conecta `gpio_io_o[31:0]` al `ctrl` de las cuatro
rampas.

Añade un **Concat** de 4 entradas para el estado:

| Entrada | Señal | Bits de `gpio2_io_i` |
|---|---|---|
| In0 | `axis_ramp_0.overflow` | `[7:0]` |
| In1 | `axis_ramp_1.overflow` | `[15:8]` |
| In2 | `axis_ramp_2.overflow` | `[23:16]` |
| In3 | `axis_ramp_3.overflow` | `[31:24]` |

`dout[31:0] → axi_gpio_0.gpio2_io_i`. El Concat toma solo los anchos de 8 bits al conectar
(en nuestro BD quedó `IN0..3_WIDTH = 8`, `dout` 32); si no, ponlos a mano.

### Paso 11 – Conexiones AXI, relojes, resets y primera validación

- `axi_mcdma_0.S_AXI_LITE` y `axi_gpio_0.S_AXI` → `PS.M_AXI_GP0`.
- `axi_mcdma_0.M_AXI_SG` y `axi_mcdma_0.M_AXI_S2MM` → `PS.S_AXI_HP0`.
- **Todo** a `FCLK_CLK0`: MCDMA, GPIO, interconnect, las 4 rampas (`aclk`), las 4 FIFO
  (`s_axis_aclk`), el switch (`aclk`), `S_AXI_HP0_ACLK` y `M_AXI_GP0_ACLK`.
- Resets desde `peripheral_aresetn` del *Processor System Reset*: rampas (`aresetn`), FIFO
  (`s_axis_aresetn`), switch (`aresetn`), MCDMA (`axi_resetn`) y GPIO.

*Run Connection Automation* conecta los buses AXI y los relojes/resets de los bloques AXI, pero
**no** los de los bloques AXI4-Stream (rampas, FIFO, switch): esos se conectan a mano.

Lo que hizo la automatización en nuestro BD, distinto de la iteración 1: metió todo en **un solo
AXI Interconnect** `ps7_0_axi_periph` de 3×3 (GP0, SG y S2MM como esclavos; GPIO, MCDMA y HP0
como maestros), con el crossbar a 64 bits y todos sus resets en `peripheral_aresetn`. Funciona
(64 bits a 100 MHz = 800 MB/s, por encima de los 400 MB/s del stream) y lo dejamos así. Si en la
etapa 3 el caudal sale bajo, lo primero será separar la ruta a HP0 en su propio interconnect.

**Valida (F6) hasta que no quede ningún error.** Las advertencias pueden quedar.

### Paso 12 – Configurar el switch

Ahora sí, doble clic en `axis_switch_0`. Pestaña *Switch Properties*:

| Opción | Valor |
|---|---|
| Number of slave interfaces | **4** |
| Number of master interfaces | **1** |
| Use control register routing | **No** (enruta por `TDEST`) |
| TDATA 4 bytes, TLAST Yes, TID 8, TDEST 4, TUSER 16 | heredados (*AUTO*); compruébalos |
| **Arbitrate on TLAST transfer** | **Yes** ⚠️ (primero) |
| **Arbitrate on maximum number of transfers** | **0** ⚠️ (después: mientras TLAST esté en No el GUI no admite 0) |
| Arbitrate on number of LOW TVALID cycles | 0 |
| Arbiter Algorithm | Round-Robin |

Pestaña *Routing*: **M00 Base TDEST = `0x0`, High TDEST = `0x3`** ⚠️. Las razones de las tres ⚠️
están en la sección 5.1.

> ⚠️ **Comprueba que el *High TDEST* se guardó.** En nuestro BD la primera vez quedó en `0x0`
> (se veía todo bien salvo eso): con ese valor solo pasaría la rampa 1. Tras OK y guardar, en
> **Git Bash**:
>
> ```bash
> grep -A1 '"M00_AXIS_HIGHTDEST"' BD/mcdma_ramp_bd/mcdma_ramp_bd.bd
> ```
>
> Debe aparecer `"value": "0x00000003"`. Si no sale nada, el valor sigue en el de defecto (0).

### Paso 13 – Interrupciones y Address Editor

**Concat de 4 entradas** → `PS.IRQ_F2P`:

| Entrada | Señal | IRQ_F2P | ID en el GIC |
|---|---|---|---|
| In0 | `s2mm_ch1_introut` | 0 | **61** |
| In1 | `s2mm_ch2_introut` | 1 | **62** |
| In2 | `s2mm_ch3_introut` | 2 | **63** |
| In3 | `s2mm_ch4_introut` | 3 | **64** |

Ojo: en la iteración 1 los canales S2MM eran 65..68 (antes iban los 4 MM2S). Aquí, sin MM2S,
quedan en 61..64.

*Address Editor* (lo que quedó en nuestro BD):

- `axi_mcdma_0/S_AXI_LITE` → `0x43C0_0000`, 64K.
- `axi_gpio_0/S_AXI` → `0x4120_0000`, 64K.
- `Data_SG` y `Data_S2MM` del MCDMA → `HP0_DDR_LOWOCM` en `0x0000_0000`, 512M; el GPIO y el
  propio MCDMA aparecen *Excluded* para el MCDMA (correcto).
- Desde el PS, `HP0_DDR_LOWOCM` aparece *Excluded* (correcto: con el interconnect compartido el
  PS "vería" HP0 a través del PL, y no hace falta).

### Paso 14 – Validar, wrapper y Hog

1. *Validate Design* (F6) → sin errores. Guarda.
2. *Create HDL Wrapper → Let Vivado manage* → queda en
   `BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd`.
3. Marca el wrapper como top y regenera las listas con los **botones de Hog**. Quedó así (el
   `hog.conf` no cambia):

   ```
   Top/mcdma_ramp/list/ips.src             BD/mcdma_ramp_bd/mcdma_ramp_bd.bd
   Top/mcdma_ramp/list/xil_defaultlib.src  src/axis_ramp.vhd 93
                                           BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd top=mcdma_ramp_bd_wrapper 93
   ```

4. La GUI del PS puede dejar una carpeta **`NA/`** con `ps7_summary.html` en la raíz del repo:
   bórrala, no se versiona.
5. **Cierra la GUI de Vivado antes del commit.** Al cerrar (o al guardar después de tocar el BD)
   Vivado vuelve a generar el wrapper, y solo cambia la línea `--Date`. Si eso pasa después del
   commit, el wrapper queda modificado y el build sale **`-dirty`**: nos pasó en el primer build
   (`mcdma_ramp-v0.0.0-23357BA-dirty`, con `diff_presynthesis.txt` mostrando solo esa fecha).
6. Commit del `.bd`, el wrapper y `Top/mcdma_ramp` (en **Git Bash**), y revisa que
   `git status --short` quede vacío:

   ```bash
   git add BD/mcdma_ramp_bd/mcdma_ramp_bd.bd BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd Top/mcdma_ramp
   git commit -m "Add mcdma_ramp block design: 4 PL ramps, packet FIFOs and AXIS switch into MCDMA S2MM"
   ```

## 5.6 Paso 15 – Bitstream y XSA

Cierra la GUI y, con todo en commit (en **Git Bash**):

```bash
./hog.sh WORKFLOW -recreate mcdma_ramp
```

El XSA queda en **`Products/mcdma_ramp_bd_wrapper.xsa`**. Pégame el final del log (versión, WNS y
utilización).

Resultado del primer build: `mcdma_ramp-v0.0.0-23357BA-dirty`, **WNS +0.268 ns** (más justo que
el +1.01 ns del loopback, pero cumple), 6612 LUT (12.4 %), 8773 FF (8.3 %), 18.5 BRAM (13 %: las
4 FIFO de 2048 más las del MCDMA). Siguiente: [guía 6, Vitis](06_vitis_rampas.md).

## 5.7 Separar el camino a HP0 (¿por qué el S2MM va a 180 MB/s?)

En el [experimento A](06_vitis_rampas.md#experimento-a-la-rampa-a-toda-velocidad) el S2MM escribió
en la DDR a **~180 MB/s**; en la iteración 1, a **~306 MB/s** (y con el MM2S leyendo a la vez).
Comparando los dos `.bd`, el MCDMA tiene la misma configuración y lo único distinto es el camino a
HP0:

| | Iteración 1 (`mcdma_bd`) | Rampas, primer build | Rampas, este cambio |
|---|---|---|---|
| GP0 → registros | `ps7_0_axi_periph` 1×1 | `ps7_0_axi_periph` **3×3**, compartido con… | `ps7_0_axi_periph` **1×2** (GPIO, MCDMA) |
| SG + S2MM → HP0 | `axi_mem_intercon` propio (3×1) | …el mismo crossbar | `axi_mem_intercon` **propio (2×1)** |

Es **un solo cambio** de hardware y el código de Vitis no cambia (direcciones e IRQ iguales): si el
caudal sube, el culpable era el crossbar compartido. El build anterior no se pierde: su XSA está en
git (`git show 28546f1:Products/mcdma_ramp_bd_wrapper.xsa > viejo.xsa`).

### Paso 16 – Abrir el proyecto

En un PC sin `Projects/mcdma_ramp` (por ejemplo, el de casa), créalo primero, en **Git Bash** desde
la raíz del repo:

```bash
./hog.sh CREATE mcdma_ramp
```

`hog.sh` encuentra Vivado 2022.2 en `C:\Xilinx` o `D:\Xilinx` (o en `XILINX_ROOT=/e/Xilinx`).
Abre `Projects/mcdma_ramp/mcdma_ramp.xpr` en la GUI de Vivado 2022.2 y el BD `mcdma_ramp_bd`.

### Paso 17 – Quitar HP0 del interconnect compartido

En el diagrama, **borra estas tres conexiones** (clic en la línea → `Delete`); los bloques no se
tocan:

| Conexión | De | A |
|---|---|---|
| 1 | `axi_mcdma_0/M_AXI_S2MM` | `ps7_0_axi_periph/S01_AXI` |
| 2 | `axi_mcdma_0/M_AXI_SG` | `ps7_0_axi_periph/S02_AXI` |
| 3 | `ps7_0_axi_periph/M02_AXI` | `processing_system7_0/S_AXI_HP0` |

### Paso 18 – Dejar `ps7_0_axi_periph` en 1×2

Doble clic en `ps7_0_axi_periph`: **Number of Slave Interfaces = 1**, **Number of Master
Interfaces = 2**. OK.

Como los quitados son los últimos (`S01`, `S02`, `M02`), lo que queda sigue igual: `S00_AXI` ←
`M_AXI_GP0`, `M00_AXI` → GPIO, `M01_AXI` → `S_AXI_LITE` del MCDMA. Sus pines `S01/S02/M02_ACLK` y
`_ARESETN` desaparecen solos.

> ⚠️ **A nosotros nos falló.** Tras reconfigurar, la validación dio
> `[BD 41-758] … not connected to a valid clock source: /ps7_0_axi_periph/xbar/aclk`, con `ACLK` y
> `ARESETN` del bloque bien conectados por fuera: el interior quedó roto. Lo que funcionó fue
> **borrar `ps7_0_axi_periph`** y volver a crearlo con *Run Connection Automation* marcando **solo**
> `axi_gpio_0/S_AXI` y `axi_mcdma_0/S_AXI_LITE` (master `M_AXI_GP0`). La automatización lo crea
> 1×2 con `FCLK_CLK0` y `peripheral_aresetn`; después revisa en el Address Editor que el GPIO siga
> en `0x4120_0000` y el MCDMA en `0x43C0_0000`. Si te pasa lo mismo, ve directo a eso.

### Paso 19 – Un interconnect propio para HP0

*Add IP* → **AXI Interconnect**. Renómbralo **`axi_mem_intercon`** (*Block Properties → Name*,
como en la iteración 1). Doble clic: **Number of Slave Interfaces = 2**, **Number of Master
Interfaces = 1**. Conéctalo **a mano** (no uses *Run Connection Automation*: podría volver a
llevarlo al interconnect compartido):

| Pin de `axi_mem_intercon` | Conectar a |
|---|---|
| `S00_AXI` | `axi_mcdma_0/M_AXI_S2MM` |
| `S01_AXI` | `axi_mcdma_0/M_AXI_SG` |
| `M00_AXI` | `processing_system7_0/S_AXI_HP0` |
| `ACLK`, `S00_ACLK`, `S01_ACLK`, `M00_ACLK` | `processing_system7_0/FCLK_CLK0` |
| `ARESETN`, `S00_ARESETN`, `S01_ARESETN`, `M00_ARESETN` | `rst_ps7_0_100M/peripheral_aresetn` |

Los relojes y resets son los mismos que usaba la iteración 1 (comprobado en su `.bd`).
`S_AXI_HP0_ACLK` sigue en `FCLK_CLK0`: no lo toques.

### Paso 20 – Address Editor

Al recablear, las ventanas del MCDMA hacia la DDR pueden quedar sin asignar. Si aparecen en
*Unassigned*, clic derecho → **Assign All**. Debe quedar:

- `axi_mcdma_0` → `Data_SG` y `Data_S2MM` → `processing_system7_0/S_AXI_HP0/HP0_DDR_LOWOCM` en
  **`0x0000_0000`, 512M** (igual que antes).
- `processing_system7_0/Data` → `axi_gpio_0` en **`0x4120_0000`** y `axi_mcdma_0` en
  **`0x43C0_0000`**, 64K cada uno (igual que antes).
- Ya **no** deben aparecer las líneas *Excluded* de antes (el PS viendo `HP0_DDR_LOWOCM` y el MCDMA
  viendo GPIO/MCDMA): eran consecuencia de compartir el crossbar.

### Paso 21 – Validar y commit

1. *Validate Design* (F6) → sin errores. Guarda.
2. **No** hace falta regenerar el wrapper: los puertos externos del BD no cambian. Hog tampoco
   necesita listas nuevas (el interconnect vive dentro del `.bd`).
3. **Cierra Vivado** y borra la carpeta `NA/` si apareció en la raíz.
4. En **Git Bash**, mira qué cambió:

   ```bash
   git status --short
   git diff BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd
   ```

   Si el wrapper cambió **solo** en `--Date`/`--Host`, **inclúyelo en el commit**, no lo descartes.
   Vivado regenera el wrapper cuando el `.bd` es más nuevo que él. Si lo descartas, queda "viejo" y
   el build lo regenera a mitad de camino: el árbol queda modificado y la versión sale `-dirty`.
   Nos pasó dos veces: en el primer build y aquí, hasta que hicimos commit del wrapper regenerado
   (`4e5897b`). Con eso el build salió limpio y no volvió a tocarlo.

5. Pégame `git status --short` y, si puedes, una captura del diagrama y del Address Editor; reviso
   el `.bd` antes del commit. Luego:

   ```bash
   git add BD/mcdma_ramp_bd/mcdma_ramp_bd.bd BD/mcdma_ramp_bd/hdl/mcdma_ramp_bd_wrapper.vhd
   git commit -m "Give S2MM and SG their own interconnect to HP0 in mcdma_ramp_bd"
   ```

### Paso 22 – Bitstream y XSA

Con la GUI cerrada y todo en commit (en **Git Bash**):

```bash
./hog.sh WORKFLOW -recreate mcdma_ramp
```

Pégame el final del log (versión, WNS y utilización). Esperado: timing parecido al anterior
(WNS +0.268 ns) y unos LUT de diferencia (sale un crossbar 3×3 a 64 bits; entran uno 1×2 y otro
2×1). El nuevo XSA sustituye a `Products/mcdma_ramp_bd_wrapper.xsa`; se versiona en otro commit.

Lánzalo desde una ventana de **Git Bash**, no desde PowerShell: ahí `./hog.sh` abre una ventana
aparte que se cierra al terminar o al fallar, y no ves la salida. No lo interrumpas aunque se quede
callado unos minutos: tras la lista de *changelogs* de los IP, Hog calcula hashes de git.

**Resultado: `mcdma_ramp-v0.0.1-4E5897B`** (limpio). WNS **+1.204 ns**, WHS +0.020 ns, **4970 LUT
(9.3 %)**, 7189 FF (6.8 %), 18.5 BRAM. Frente al primer build: −1642 LUT y −1584 FF, y más holgura
de setup (+0.268 → +1.204 ns). El crossbar 3×3 de 64 bits, con sus conversores de ancho para GP0 y
los AXI4-Lite, era la parte más cara del interconnect.
Siguiente: [experimento A'](06_vitis_rampas.md#experimento-a-repetir-a-con-hp0-separado).

### Paso 23 – Volver a configurar el arbitraje del switch

El experimento A' dio un stream a 0,5 palabras/ciclo exactas, y la simulación de la cadena
(`./sim/run_tb_axis_chain.sh`) lo reproduce con el switch arbitrando en cada palabra. En el commit
`6aab0c7` (pasos 16–21) el `axis_switch_0` volvió a los valores por defecto del IP: *Arbitrate on
TLAST* = No, *Max transfers* = 1. Hay que dejarlo como en §5.1:

1. Abre `Projects/mcdma_ramp`
   en la GUI como en el paso 16 y abre el block design.
2. Doble clic en **`axis_switch_0`** → pestaña de arbitraje:
   - *Arbitrate on TLAST transfer* = **Yes**.
   - *Max transfers* = **0** (la GUI solo acepta 0 una vez activado lo anterior).
   - Comprueba en la misma ventana que *High TDEST* de `M00` sigue en **`0x3`**.
3. **Validate Design** (F6), guarda, y comprueba en la consola Tcl:
   ```tcl
   get_property -dict [list CONFIG.ARB_ON_TLAST CONFIG.ARB_ON_MAX_XFERS CONFIG.M00_AXIS_HIGHTDEST] [get_bd_cells axis_switch_0]
   ```
   Debe decir `1`, `0` y `0x00000003`.
4. Cierra la GUI. Haz commit del `.bd` **y** del wrapper si Vivado lo regeneró (paso 21).
5. Build como en el paso 22 y prueba con el [experimento A''](06_vitis_rampas.md#experimento-a-hp0-separado-y-el-switch-bien).

> ⚠️ **Lección.** Al re-customizar o recrear bloques del BD, otros IP pueden volver a sus valores por
> defecto. Tras cada edición del BD, revisa en el `.bd` los parámetros que no son de fábrica (aquí:
> `HIGHTDEST`, `ARB_ON_TLAST`, `ARB_ON_MAX_XFERS`, `FIFO_MODE`), no solo lo que tocaste.

## Checklist del hardware

- [x] `./sim/run_tb_axis_ramp.sh` → `TEST PASSED` (también con el archivo escrito por ti).
- [x] `./hog.sh CREATE mcdma_ramp` crea el proyecto con `axis_ramp`.
- [x] MCDMA solo S2MM, 4 canales; `s2mm_ch1..4_introut` en `IRQ_F2P[3:0]` (GIC 61..64).
- [x] 4 rampas con `CHANNEL` 1..4; su `m_axis` lleva `TID 8`, `TDEST 4`, `TUSER 16`, `TLAST`.
- [x] 4 FIFO de 2048 en modo paquete que propagan `TDEST`.
- [x] Switch: arbitra en `TLAST`, *max transfers* 0, `M00` con `TDEST` 0..3 (comprobado en el `.bd`; se perdió en 5.7, ver paso 23).
- [x] AXI GPIO: canal 1 salida → `ctrl` de las rampas; canal 2 entrada ← overflow.
- [x] Listas y `hog.conf` regenerados con los botones de Hog, en un commit.
- [x] `Products/mcdma_ramp_bd_wrapper.xsa` sin violaciones de timing. Build
      `mcdma_ramp-v0.0.0-23357BA-dirty` (dirty solo por la fecha del wrapper, ver paso 14; decidimos
      usarlo): WNS +0.268 ns, WHS +0.034 ns, 6612 LUT (12.4 %), 8773 FF (8.3 %), 18.5 BRAM (13 %).
- [x] 5.7: `ps7_0_axi_periph` 1×2 (GP0 → GPIO, MCDMA) y `axi_mem_intercon` 2×1 (S2MM, SG → HP0);
      Address Editor igual; `.bd` revisado y en commit (`ps7_0_axi_periph` hubo que recrearlo).
- [x] 5.7: build `mcdma_ramp-v0.0.1-4E5897B` limpio: WNS +1.204 ns, WHS +0.020 ns, 4970 LUT (9.3 %),
      7189 FF, 18.5 BRAM; XSA en `Products/` y en commit.
- [ ] Paso 23: switch otra vez con *Arbitrate on TLAST* = Yes y *Max transfers* = 0 (en `6aab0c7`
      había vuelto a `0 / 1`); build nuevo.

## Lo que viene en Vitis

Una predicción para comprobar en la etapa 3. Con `periodo` P, cada rampa produce 400/P MB/s, y
las cuatro juntas 1600/P MB/s. El stream del S2MM es de 32 bits a 100 MHz: como mucho 400 MB/s.
Entonces:

- con **P = 4** (400 MB/s) estamos justo en el límite del stream, y cualquier pausa del DMA
  (descriptores, escrituras a la DDR) debería dar overflow;
- con **P ≥ 5** (≤ 320 MB/s) depende de cuánto aguante la escritura a la DDR. En la iteración 1
  medimos ~306 MB/s, pero entonces HP0 también leía para el MM2S; ahora solo escribe.

La etapa 3 bajará P hasta que aparezcan overflows, para ver dónde está el límite de verdad.
