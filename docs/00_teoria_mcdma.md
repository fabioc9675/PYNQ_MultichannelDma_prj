# 0. Teoría: AXI MCDMA (DMA multicanal)

Referencia oficial: **PG288 – AXI Multichannel Direct Memory Access (AXI MCDMA) v1.1**.
Este documento supone que ya conoces el AXI DMA en modo Scatter-Gather (proyecto
`PYNQ_DmaScatterGatter_prj`): descriptores, CURDESC/TAILDESC, SOF/EOF, coalescing y caché.
Aquí solo explicamos **qué cambia** al pasar a varios canales.

## ¿Para qué varios canales?

Con el AXI DMA hay **un** canal de lectura (MM2S) y **uno** de escritura (S2MM). Si tienes varias
fuentes o destinos de datos (4 sensores, 4 colas de red, varios bloques de procesamiento), tienes
dos opciones:

- **Un AXI DMA por flujo:** mucha lógica repetida, un juego de registros, interrupciones y puertos
  AXI por cada uno.
- **Un MCDMA:** un solo IP con hasta **16 canales MM2S y 16 canales S2MM** que comparten los buses
  AXI y el stream. Cada canal tiene **su propia cadena de descriptores**, sus registros de
  CURDESC/TAILDESC, su coalescing y su interrupción.

El MCDMA **siempre** trabaja en Scatter-Gather: no tiene modo simple.

> El AXI DMA v7.1 tiene una casilla *Enable Multi Channel Support*, pero es un modo heredado que
> Xilinx no recomienda para diseños nuevos. Para multicanal se usa el MCDMA.

## Cómo se distinguen los canales en el stream: `TDEST`

Todos los canales salen por **un solo** `M_AXIS_MM2S` y entran por **un solo** `S_AXIS_S2MM`.
Lo que distingue a qué canal pertenece cada paquete es la señal **`TDEST`** de AXI4-Stream
(4 bits en el MCDMA):

```
          canal TX 1 ─┐                                  ┌─► canal RX 1
          canal TX 2 ─┤  M_AXIS_MM2S          S_AXIS_S2MM ├─► canal RX 2
 DDR ───► canal TX 3 ─┼──► TDATA + TLAST + TDEST ───────►─┼─► canal RX 3 ───► DDR
          canal TX 4 ─┘   (un paquete a la vez)           └─► canal RX 4
```

- **MM2S:** el MCDMA marca cada paquete que sale con el `TDEST` del canal que lo envió, contando
  desde 0: canal 1 → `TDEST` 0, …, canal 4 → `TDEST` 3 (confirmado en la placa en la etapa 1 de Vitis).
- **S2MM:** el MCDMA mira el `TDEST` de cada paquete que entra y lo escribe con los descriptores
  del canal correspondiente.

En nuestro loopback (`MM2S → FIFO → S2MM`) un paquete enviado por el canal TX *k* llega al canal
RX *k*, porque la FIFO deja pasar el `TDEST` sin tocarlo. Por eso la FIFO **tiene** que
propagar `TDEST` además de `TLAST`.

Además de `TDEST`, el stream lleva `TID` (8 bits) y `TUSER` (16 bits). En MM2S los pone el
software en el descriptor; en S2MM el MCDMA los guarda en el descriptor al recibir.

## El scheduler de MM2S

Si varios canales TX tienen datos listos al mismo tiempo, el MCDMA decide cuál transmite. Es la
opción **Queue Scheduler** del IP:

| Scheduler | Comportamiento |
|---|---|
| **Strict Priority** | Siempre gana el canal de número más bajo que tenga datos. Puede dejar sin servicio a los demás. |
| **WRR** (*Weighted Round Robin*, por defecto) | Turnos entre canales, con un peso programable por canal (registros `TX_WRR`). |
| **WRR Fair Distribution** | Variante de WRR que reparte de forma más pareja. |
| **Programmable** | El software elige el tipo en tiempo de ejecución. |

Del lado S2MM no hay scheduler: el orden lo decide quien genera el stream (aquí, el orden en que
MM2S envió los paquetes).

## Mapa de registros

Hay registros **comunes** (todo el MCDMA) y registros **por canal**. Offsets desde la base del IP
(tomados de `xmcdma_hw.h`, driver `mcdma_v1_7` de Vitis 2022.2):

| Bloque | Offset |
|---|---|
| MM2S comunes | `0x000` – `0x03C` |
| MM2S canal *n* (1..16) | `0x040 + (n-1)·0x40` |
| S2MM comunes | `0x500` – `0x53C` |
| S2MM canal *n* (1..16) | `0x540 + (n-1)·0x40` |

Registros comunes (dentro de cada bloque MM2S o S2MM):

| Offset | Nombre | Uso |
|---|---|---|
| `0x00` | CCR | Control común: bit 0 **RS** (Run/Stop), bit 2 **Reset** |
| `0x04` | CSR | Estado común: bit 0 **Halted**, bit 1 **Idle** |
| `0x08` | CHEN | **Channel Enable**: un bit por canal (bit 0 = canal 1) |
| `0x0C` | CHSER | Canal en servicio |
| `0x10` | ERR | Errores (DMA y SG: interno, esclavo, decodificación) |

Registros por canal (offset dentro del bloque del canal):

| Offset | Nombre | Uso |
|---|---|---|
| `+0x00` | CR | Control del canal: bit 0 **Fetch** (el canal puede leer descriptores), habilitación de IRQ (bits 5 IOC, 6 Delay, 7 Error), **coalescing** `[23:16]`, delay `[31:24]` |
| `+0x04` | SR | Estado del canal e IRQ pendientes |
| `+0x08` | CURDESC | Primer descriptor de la cadena del canal |
| `+0x10` | TAILDESC | Último descriptor: escribirlo **arranca** el canal |

Diferencia clave con el AXI DMA: además de **RS** en el CCR común, cada canal necesita su bit
**Fetch** en su CR y su bit en **CHEN**. Un canal sin esos bits no procesa descriptores aunque
tenga TAILDESC.

## El descriptor del MCDMA

Sigue ocupando 0x40 bytes (alineado a 0x40), pero los campos **no están en los mismos offsets**
que en el AXI DMA y TX y RX no son iguales:

| Offset | TX (MM2S) | RX (S2MM) |
|---|---|---|
| `0x00` | NXTDESC | NXTDESC |
| `0x08` | BUFFER_ADDRESS | BUFFER_ADDRESS |
| `0x14` | CONTROL: longitud `[25:0]`, bit 31 **SOF**, bit 30 **EOF** | CONTROL: longitud del buffer |
| `0x18` | CONTROL_SIDEBAND: `TID` `[31:24]`, `TUSER` `[15:0]` | STATUS: bit 31 **Cmplt**, errores `[30:28]`, bit 27 **RXSOF**, bit 26 **RXEOF**, bytes recibidos |
| `0x1C` | STATUS: bit 31 **Cmplt**, errores, bytes transferidos | SIDEBAND_STATUS: `TID` `[31:24]`, **`TDEST`** `[19:16]`, `TUSER` `[15:0]` |
| `0x20`–`0x30` | APP0–APP4 | APP0–APP4 |

Ojo con dos cambios respecto al AXI DMA:

- **SOF y EOF** de TX están en los bits **31 y 30** (en el AXI DMA eran 27 y 26).
- En RX, la palabra `0x1C` te dice **con qué `TDEST` llegó** el paquete: así compruebas que cada
  paquete cayó en el canal correcto.

## Secuencia de arranque (por canal)

1. Construir la cadena de descriptores del canal y hacer *flush* de caché.
2. Escribir **CURDESC** del canal.
3. Poner **RS = 1** en el CCR común (una vez para todo el bloque MM2S o S2MM).
4. Configurar el **CR** del canal: interrupciones, coalescing y bit **Fetch**.
5. Escribir **TAILDESC** del canal.
6. Habilitar el canal en **CHEN** → el canal empieza a procesar.

Es el orden que usa el driver de Xilinx (`XMcdma_UpdateChanTDesc` y `XMcDma_ChanToHw`).

Igual que antes: arranca los canales **S2MM antes que MM2S**, para que el receptor esté listo
cuando los datos den la vuelta por el loopback.

## Interrupciones

Con *Enable Interrupts per channel* (opción por defecto) cada canal tiene su propia salida:
`mm2s_ch1_introut` … `mm2s_chN_introut` y `s2mm_ch1_introut` … `s2mm_chN_introut`. Con 4 + 4
canales son 8 líneas hacia el PS. El coalescing es **por canal** y, como en el AXI DMA, cuenta
**paquetes** (descriptores con EOF), no descriptores.

## Nuestro diseño de prueba

Iteración 1: **loopback con 4 canales**. `M_AXIS_MM2S → AXI4-Stream Data FIFO → S_AXIS_S2MM`.
Cada canal TX envía sus propios paquetes con un patrón que identifica al canal; comprobamos que
cada paquete llega al canal RX con el mismo número y que el `TDEST` guardado en el descriptor RX
coincide. Luego experimentamos con el scheduler, con canales de distinta carga y con
interrupciones por canal.

Iteración 2: **datos generados en el PL**. Cambiamos el lado TX por 4 generadores de rampa en
VHDL (uno por canal, cada uno con su `TDEST`) que entran por un AXIS Interconnect/Switch 4:1 que
arbitra por `TLAST` hacia `S_AXIS_S2MM`. Es el caso real de un ADC multicanal: el PS solo recibe.
El software de RX de la iteración 1 se reutiliza tal cual.
