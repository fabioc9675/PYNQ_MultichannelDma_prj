-- tb_axis_ramp.vhd : testbench autoverificable de axis_ramp (VHDL-2008)
-- Canal 3, paquetes de 8 palabras. Un monitor comprueba cada palabra aceptada:
--   TDATA[31:28] = 3, TID = 3, TDEST = 2, TUSER = numero de paquete,
--   TLAST solo en la palabra 8, rampa creciente (los huecos se suman como "perdidas"),
--   y la regla AXI4-Stream: con TVALID = 1 y TREADY = 0 nada cambia en el ciclo siguiente.
-- Fases:
--   0) solo enables de otros canales      -> no sale nada
--   1) periodo 1, TREADY siempre 1         -> 0 perdidas, 0 overflows
--   2) enable a 0 a mitad de paquete       -> termina el paquete y se para
--   3) periodo 4, TREADY 1 de cada 3       -> rearranca de 0, 0 perdidas
--   4) periodo 1, TREADY aleatorio (~50 %) -> perdidas = overflow > 0
--   5) se para y vuelve a arrancar          -> overflow vuelve a 0
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_axis_ramp is
end entity;

architecture sim of tb_axis_ramp is
  constant CH  : integer := 3;
  constant PKT : integer := 8;

  signal aclk     : std_logic := '0';
  signal aresetn  : std_logic := '0';
  signal ctrl     : std_logic_vector(31 downto 0) := (others => '0');
  signal overflow : std_logic_vector(7 downto 0);
  signal tvalid, tready, tlast : std_logic;
  signal tdata    : std_logic_vector(31 downto 0);
  signal tid      : std_logic_vector(7 downto 0);
  signal tdest    : std_logic_vector(3 downto 0);
  signal tuser    : std_logic_vector(15 downto 0);

  signal ready_mode : integer := 0;   -- 0 siempre, 1 uno de cada 3, 2 aleatorio
  signal restart    : boolean := false; -- el monitor espera muestra 0 / paquete 0
  signal words, pkts, lost, errors : integer := 0;
  signal done : boolean := false;

  procedure set_ctrl(signal c : out std_logic_vector(31 downto 0);
                     en : std_logic_vector(3 downto 0); per : integer) is
  begin
    c <= std_logic_vector(to_unsigned(per, 16)) & x"000" & en;
  end procedure;
begin
  aclk <= not aclk after 5 ns when not done;

  dut : entity work.axis_ramp
    generic map (CHANNEL => CH, PKT_WORDS => PKT)
    port map (aclk, aresetn, ctrl, overflow, tvalid, tready, tdata, tlast, tid, tdest, tuser);

  -- TREADY segun el modo
  ready_gen : process(aclk)
    variable lfsr : std_logic_vector(15 downto 0) := x"ACE1";
    variable n    : integer := 0;
  begin
    if rising_edge(aclk) then
      lfsr := lfsr(14 downto 0) & (lfsr(15) xor lfsr(13) xor lfsr(12) xor lfsr(10));
      n := (n + 1) mod 3;
      case ready_mode is
        when 0      => tready <= '1';
        when 1      => tready <= '1' when n = 0 else '0';
        when others => tready <= lfsr(0);
      end case;
    end if;
  end process;

  monitor : process(aclk)
    variable widx : integer := 0;
    variable exp_pkt : integer := 0;
    variable prev : integer := -1;
    variable cur  : integer;
    variable stalled : boolean := false;
    variable last_payload : std_logic_vector(31 downto 0);
    variable last_ctl : std_logic_vector(16 downto 0);
    variable r_words, r_pkts, r_lost, r_err : integer := 0;
    procedure fail(msg : string) is
    begin
      report "ERROR: " & msg severity error;
      r_err := r_err + 1;
    end procedure;
  begin
    if rising_edge(aclk) then
      if restart then
        widx := 0; exp_pkt := 0; prev := -1; r_lost := 0;
      end if;
      -- Regla AXI4-Stream: estable mientras espera
      if stalled then
        if tvalid /= '1' then fail("TVALID cayo sin handshake"); end if;
        if tdata /= last_payload or (tlast & tuser) /= last_ctl then
          fail("payload cambio sin handshake");
        end if;
      end if;
      stalled := (tvalid = '1' and tready = '0');
      last_payload := tdata; last_ctl := tlast & tuser;

      if tvalid = '1' and tready = '1' then
        cur := to_integer(unsigned(tdata(27 downto 0)));
        if unsigned(tdata(31 downto 28)) /= CH then fail("canal en TDATA"); end if;
        if unsigned(tid) /= CH        then fail("TID"); end if;
        if unsigned(tdest) /= CH - 1  then fail("TDEST"); end if;
        if to_integer(unsigned(tuser)) /= exp_pkt then
          fail("TUSER " & integer'image(to_integer(unsigned(tuser))) & " esperado " & integer'image(exp_pkt));
        end if;
        if (tlast = '1') /= (widx = PKT - 1) then fail("TLAST en la palabra " & integer'image(widx)); end if;
        if prev = -1 then
          if cur /= 0 then fail("no arranco en 0: " & integer'image(cur)); end if;
        elsif cur <= prev then
          fail("rampa no crece: " & integer'image(prev) & " -> " & integer'image(cur));
        else
          r_lost := r_lost + (cur - prev - 1);
        end if;
        prev := cur;
        r_words := r_words + 1;
        if widx = PKT - 1 then
          widx := 0; exp_pkt := exp_pkt + 1; r_pkts := r_pkts + 1;
        else
          widx := widx + 1;
        end if;
      end if;
      words <= r_words; pkts <= r_pkts; lost <= r_lost; errors <= r_err;
    end if;
  end process;

  stim : process
    procedure clocks(n : integer) is
    begin
      for i in 1 to n loop wait until rising_edge(aclk); end loop;
    end procedure;
    procedure check(cond : boolean; msg : string) is
    begin
      if cond then report "OK   " & msg;
      else report "FAIL " & msg severity error; end if;
    end procedure;
    procedure do_restart is
    begin
      restart <= true; wait until rising_edge(aclk); restart <= false;
    end procedure;
    variable w0, p0 : integer;
  begin
    clocks(5); aresetn <= '1'; clocks(2);

    -- Fase 0: habilitados los otros canales, no el 3 (bit 2)
    set_ctrl(ctrl, "1011", 1); clocks(50);
    check(words = 0, "fase 0: con enable de otros canales no sale nada");

    -- Fase 1: periodo 1, sin contrapresion
    do_restart;
    set_ctrl(ctrl, "0100", 1); clocks(5 * PKT + 3);
    check(pkts >= 4 and lost = 0 and unsigned(overflow) = 0,
          "fase 1: " & integer'image(pkts) & " paquetes, perdidas " & integer'image(lost));

    -- Fase 2: enable a 0 a mitad de paquete
    clocks(3);
    set_ctrl(ctrl, "0000", 1); clocks(40);
    check(words mod PKT = 0 and tvalid = '0',
          "fase 2: se para al final del paquete (" & integer'image(words) & " palabras)");
    w0 := words; clocks(30);
    check(words = w0, "fase 2: parada de verdad");

    -- Fase 3: periodo 4, TREADY 1 de cada 3 (siempre hay sitio a tiempo)
    do_restart; p0 := pkts;
    ready_mode <= 1;
    set_ctrl(ctrl, "0100", 4); clocks(10 * PKT * 4);
    set_ctrl(ctrl, "0000", 4); clocks(PKT * 4 + 20);
    check(pkts - p0 >= 9 and lost = 0 and unsigned(overflow) = 0 and errors = 0,
          "fase 3: " & integer'image(pkts - p0) & " paquetes, perdidas " & integer'image(lost) &
          ", overflow " & integer'image(to_integer(unsigned(overflow))));

    -- Fase 4: periodo 1, TREADY aleatorio: hay perdidas y coinciden con overflow
    do_restart;
    ready_mode <= 2;
    set_ctrl(ctrl, "0100", 1); clocks(200);
    set_ctrl(ctrl, "0000", 1); clocks(100);
    check(lost > 0 and lost = to_integer(unsigned(overflow)),
          "fase 4: perdidas en los datos " & integer'image(lost) &
          " = overflow " & integer'image(to_integer(unsigned(overflow))));
    check(words mod PKT = 0, "fase 4: termina en limite de paquete");

    -- Fase 5: rearranque limpia el overflow
    do_restart;
    ready_mode <= 0;
    set_ctrl(ctrl, "0100", 2); clocks(4 * PKT * 2);
    check(unsigned(overflow) = 0 and lost = 0, "fase 5: rearranque con overflow 0");
    set_ctrl(ctrl, "0000", 2); clocks(PKT * 2 + 10);

    clocks(2);
    if errors = 0 then report "TEST PASSED (" & integer'image(words) & " palabras, 0 errores)";
    else report "TEST FAILED: " & integer'image(errors) & " errores" severity error; end if;
    done <= true;
    wait;
  end process;
end architecture;
