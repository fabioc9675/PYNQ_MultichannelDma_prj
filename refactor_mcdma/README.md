# refactor_mcdma — el código C de la KR260, separado en capas

Es el mismo código que `Kria/kr260_mcdma8/sw/` (verificado en la KR260: `ramp_test`, `stream8`
con anillo, interrupciones y modo `full`), reorganizado para que sirva de **referencia para un
repositorio nuevo**. Hace lo mismo y da la misma salida; lo que cambia es dónde vive cada cosa.

## Las tres capas

```
app/        lo que se prueba               ramp_test.c, stream8.c, common.h
  │  usa
  ▼
driver/     el hardware                    mcdma.c/.h (AXI MCDMA, S2MM), ramps.c/.h (rampas + GPIO), regs.h
  ▲  recibe punteros y direcciones físicas, no sabe de Linux
  │
platform/   cómo se consiguen en Linux     uio.c/.h (registros e interrupciones), dmamem_xrt.c/.h (memoria DMA)
sim/        lo mismo, pero en el PC        sim_platform.c: modelo del diseño (sustituye a platform/)
```

- **`driver/`** solo conoce registros y descriptores. Recibe la ventana de registros (`regs_t`, un
  puntero) y, por canal, dos trozos de memoria DMA con su dirección virtual (para la CPU) y física
  (para el DMA). No abre nada, no reserva nada, no incluye cabeceras de Linux. Por eso el mismo
  driver serviría en bare-metal, con `/dev/mem`, con u-dma-buf o contra el modelo.
  - `mcdma.h`: offsets y bits (de `xmcdma_hw.h`), el descriptor de 64 B, y un objeto canal
    `s2mm_chan_t` con `init` (arma el anillo), `set_irq` (coalescing), `start` (CURDESC, RS,
    fetch, TAILDESC, CHEN), `next_done` (siguiente descriptor completo), `rearm` (borra STATUS y
    mueve TAILDESC), `ack_irq` (borra SR antes de recorrer el anillo) y `dropped`.
  - `ramps.h`: arrancar/parar las 8 rampas (`ctrl` = enables + periodo) y leer su `overflow`.
- **`platform/`** es lo único que depende de Linux y de la imagen:
  - `uio.h`: buscar un `/dev/uioN` por nombre, mapear sus registros, esperar interrupciones en
    varios a la vez (`uio_irq_wait_any`, con `poll()` + `read()`) y rehabilitarlas (`write` 1).
  - `dmamem.h`: un trozo grande de memoria DMA (aquí un BO de XRT: CMA sin caché) que se corta
    con `dmamem_alloc()`. Otra forma de pedir memoria = otro `.c` con la misma cabecera.
- **`app/`** junta las dos: pide registros y memoria a la plataforma y se los da al driver
  (`chan_setup()` en `common.h`), y hace las pruebas y las revisiones de datos.

Correspondencia con el código original: la primera mitad de `mcdma8.c` → `platform/`, la segunda
→ `driver/mcdma.c`; las macros `GPIO_DATA`/`CTRL_WORD` y `overflow_of()` → `driver/ramps.c`; el
`poll()` de `stream8.c` → `uio_irq_wait_any()`.

## Compilar y correr

En la KR260 (con el diseño cargado y `uio_bind.sh` hecho, como en `docs/10_kria_kr260.md`):

```bash
make
sudo ./ramp_test
sudo ./stream8 16 8 2000          # o: sudo ./stream8 10 8 2000 full
```

En un PC con Linux, **sin placa**, contra el modelo:

```bash
make sim
./sim_ramp_test
./sim_stream8 16 8 2000 full
SIM_LOSS=60 ./sim_stream8 16 8 2000 full     # el modelo pierde 60 muestras cada 10 paquetes
SIM_CORRUPT=1 ./sim_stream8 16 8 2000 full   # y aquí cambia un bit de una palabra
```

En Windows con MSYS2/mingw64 hace falta un `sys/resource.h` mínimo (struct `rusage` con
`ru_nvcsw` y un `getrusage` que devuelva 0) y `-include pthread_time.h`; los tiempos y la CPU del
modelo no significan nada (corre tan rápido como puede).

El modelo hace de 8 rampas + S2MM: sigue los descriptores por dirección física, se queda idle en
TAILDESC y sigue cuando se mueve, descarta el paquete si no hay descriptor, y levanta la
interrupción del canal cada `coalesce` paquetes. No modela los bits de `SR` (escribir 1 para
borrar), los tiempos, el `overflow` ni los errores del DMA.

## Qué se probó

- Todos los `.c` compilan sin warnings para aarch64 (`aarch64-linux-gnu-gcc` 2022.2 de Vitis,
  `-O0` y `-O2`, `-Wall -Wextra`), `dmamem_xrt.c` contra las cabeceras de XRT 2.14.
- Contra el modelo (mingw64 en Windows): `ramp_test` PASS; `stream8` con coalescing 0, 1, 8 y 40
  PASS (250 interrupciones por canal con 8, 50 con 40), con `full` PASS; con `SIM_LOSS=60` cuenta
  12 000 muestras en 200 agujeros; con `SIM_CORRUPT=1`, `wrong 1` y 0 agujeros.
- **En la KR260** (`make` en la placa sin warnings, gcc + XRT 2.14 de la imagen), mismos resultados
  que el código original:

  | Prueba | Resultado |
  |---|---|
  | `ramp_test` | PASS, 8/8, `0x8C000800`, TUSER 0..7, gaps 0, 4102 µs, 1 descartado |
  | `stream8` (P 16, coalescing 8) | PASS, 8 × 2000, 250 interrupciones por canal, CPU 14,4 % |
  | `stream8 16 0` (polling) | PASS, CPU 99,9 % |
  | `stream8 10 8 2000 full` | PASS, 8 192 000 muestras, wrong 0, missing 0, revisión 948 ms |

  En la corrida `full`, 245 interrupciones por canal con hasta 51–56 paquetes en una: una vez el
  proceso tardó ~2,6 ms en despertar (Linux no es tiempo real). Sin pérdidas; con el anillo de 128
  descriptores a P = 10 habría ~6,5 ms de margen.
- Sin probar: `make sim` en un Linux de verdad (solo en Windows con mingw64).
