-- tb_axis_chain.vhd
-- Mide el caudal del camino de stream del BD mcdma_ramp, sin el MCDMA:
--   axis_ramp (canal 1, periodo 1) -> AXIS Data FIFO 2048 en modo paquete
--   -> AXI4-Stream Switch 4:1 (S00; S01..S03 sin datos) -> sumidero siempre listo.
-- La FIFO y el switch son los IP de Vivado (fifo_pkt, sw_4to1), creados por
-- tb_axis_chain.tcl con la misma configuracion que el BD; el switch con el modo de
-- arbitraje que se pase al script.
--
-- Resultado: palabras por ciclo a la salida del switch en regimen (ventana fija),
-- overflow de la rampa y continuidad de los datos que salen.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_axis_chain is
end entity tb_axis_chain;

architecture sim of tb_axis_chain is

    constant T_CLK      : time    := 10 ns;
    constant WIN_START  : natural := 5000;    -- ciclo de inicio de la ventana de medida
    constant WIN_CYCLES : natural := 20000;   -- ciclos de la ventana

    component fifo_pkt
        port (
            s_axis_aresetn : in  std_logic;
            s_axis_aclk    : in  std_logic;
            s_axis_tvalid  : in  std_logic;
            s_axis_tready  : out std_logic;
            s_axis_tdata   : in  std_logic_vector(31 downto 0);
            s_axis_tlast   : in  std_logic;
            s_axis_tid     : in  std_logic_vector(7 downto 0);
            s_axis_tdest   : in  std_logic_vector(3 downto 0);
            s_axis_tuser   : in  std_logic_vector(15 downto 0);
            m_axis_tvalid  : out std_logic;
            m_axis_tready  : in  std_logic;
            m_axis_tdata   : out std_logic_vector(31 downto 0);
            m_axis_tlast   : out std_logic;
            m_axis_tid     : out std_logic_vector(7 downto 0);
            m_axis_tdest   : out std_logic_vector(3 downto 0);
            m_axis_tuser   : out std_logic_vector(15 downto 0)
        );
    end component;

    component sw_4to1
        port (
            aclk           : in  std_logic;
            aresetn        : in  std_logic;
            s_axis_tvalid  : in  std_logic_vector(3 downto 0);
            s_axis_tready  : out std_logic_vector(3 downto 0);
            s_axis_tdata   : in  std_logic_vector(127 downto 0);
            s_axis_tlast   : in  std_logic_vector(3 downto 0);
            s_axis_tid     : in  std_logic_vector(31 downto 0);
            s_axis_tdest   : in  std_logic_vector(15 downto 0);
            s_axis_tuser   : in  std_logic_vector(63 downto 0);
            m_axis_tvalid  : out std_logic_vector(0 downto 0);
            m_axis_tready  : in  std_logic_vector(0 downto 0);
            m_axis_tdata   : out std_logic_vector(31 downto 0);
            m_axis_tlast   : out std_logic_vector(0 downto 0);
            m_axis_tid     : out std_logic_vector(7 downto 0);
            m_axis_tdest   : out std_logic_vector(3 downto 0);
            m_axis_tuser   : out std_logic_vector(15 downto 0);
            s_req_suppress : in  std_logic_vector(3 downto 0);
            s_decode_err   : out std_logic_vector(3 downto 0)
        );
    end component;

    signal clk      : std_logic := '0';
    signal aresetn  : std_logic := '0';
    signal ctrl     : std_logic_vector(31 downto 0) := (others => '0');
    signal overflow : std_logic_vector(7 downto 0);
    signal done     : boolean := false;

    -- rampa -> FIFO
    signal r_tvalid, r_tready, r_tlast : std_logic;
    signal r_tdata : std_logic_vector(31 downto 0);
    signal r_tid   : std_logic_vector(7 downto 0);
    signal r_tdest : std_logic_vector(3 downto 0);
    signal r_tuser : std_logic_vector(15 downto 0);

    -- FIFO -> switch S00
    signal f_tvalid, f_tready, f_tlast : std_logic;
    signal f_tdata : std_logic_vector(31 downto 0);
    signal f_tid   : std_logic_vector(7 downto 0);
    signal f_tdest : std_logic_vector(3 downto 0);
    signal f_tuser : std_logic_vector(15 downto 0);

    -- switch: entradas de 4 puertos (solo S00 tiene datos)
    signal s_tvalid, s_tready, s_tlast : std_logic_vector(3 downto 0);
    signal s_tdata : std_logic_vector(127 downto 0);
    signal s_tid   : std_logic_vector(31 downto 0);
    signal s_tdest : std_logic_vector(15 downto 0);
    signal s_tuser : std_logic_vector(63 downto 0);
    signal decode_err : std_logic_vector(3 downto 0);

    -- switch -> sumidero
    signal m_tvalid, m_tlast : std_logic_vector(0 downto 0);
    signal m_tready : std_logic_vector(0 downto 0) := "1";
    signal m_tdata : std_logic_vector(31 downto 0);
    signal m_tid   : std_logic_vector(7 downto 0);
    signal m_tdest : std_logic_vector(3 downto 0);
    signal m_tuser : std_logic_vector(15 downto 0);

begin

    clk <= not clk after T_CLK / 2 when not done;

    ramp : entity work.axis_ramp
        generic map (CHANNEL => 1, PKT_WORDS => 512)
        port map (
            aclk => clk, aresetn => aresetn, ctrl => ctrl, overflow => overflow,
            m_axis_tvalid => r_tvalid, m_axis_tready => r_tready,
            m_axis_tdata => r_tdata, m_axis_tlast => r_tlast,
            m_axis_tid => r_tid, m_axis_tdest => r_tdest, m_axis_tuser => r_tuser);

    fifo : fifo_pkt
        port map (
            s_axis_aresetn => aresetn, s_axis_aclk => clk,
            s_axis_tvalid => r_tvalid, s_axis_tready => r_tready,
            s_axis_tdata => r_tdata, s_axis_tlast => r_tlast,
            s_axis_tid => r_tid, s_axis_tdest => r_tdest, s_axis_tuser => r_tuser,
            m_axis_tvalid => f_tvalid, m_axis_tready => f_tready,
            m_axis_tdata => f_tdata, m_axis_tlast => f_tlast,
            m_axis_tid => f_tid, m_axis_tdest => f_tdest, m_axis_tuser => f_tuser);

    s_tvalid <= "000" & f_tvalid;
    s_tlast  <= "000" & f_tlast;
    s_tdata  <= (127 downto 32 => '0') & f_tdata;
    s_tid    <= (31 downto 8 => '0') & f_tid;
    s_tdest  <= (15 downto 4 => '0') & f_tdest;
    s_tuser  <= (63 downto 16 => '0') & f_tuser;
    f_tready <= s_tready(0);

    switch : sw_4to1
        port map (
            aclk => clk, aresetn => aresetn,
            s_axis_tvalid => s_tvalid, s_axis_tready => s_tready,
            s_axis_tdata => s_tdata, s_axis_tlast => s_tlast,
            s_axis_tid => s_tid, s_axis_tdest => s_tdest, s_axis_tuser => s_tuser,
            m_axis_tvalid => m_tvalid, m_axis_tready => m_tready,
            m_axis_tdata => m_tdata, m_axis_tlast => m_tlast,
            m_axis_tid => m_tid, m_axis_tdest => m_tdest, m_axis_tuser => m_tuser,
            s_req_suppress => "0000", s_decode_err => decode_err);

    stim : process
        variable cycle      : natural := 0;
        variable words      : natural := 0;   -- palabras en la ventana
        variable total      : natural := 0;   -- palabras en toda la corrida
        variable pkts       : natural := 0;
        variable gaps       : natural := 0;   -- saltos en la rampa a la salida
        variable expected   : unsigned(27 downto 0) := (others => '0');
        variable first_seen : integer := -1;
        variable rate_x1000 : natural;
    begin
        aresetn <= '0';
        for i in 1 to 20 loop
            wait until rising_edge(clk);
        end loop;
        aresetn <= '1';
        for i in 1 to 20 loop
            wait until rising_edge(clk);
        end loop;
        ctrl <= x"0001" & x"0001";            -- periodo 1, enable canal 1

        while cycle < WIN_START + WIN_CYCLES loop
            wait until rising_edge(clk);
            cycle := cycle + 1;
            if m_tvalid(0) = '1' and m_tready(0) = '1' then
                if first_seen < 0 then
                    first_seen := cycle;
                end if;
                total := total + 1;
                if unsigned(m_tdata(27 downto 0)) /= expected then
                    gaps := gaps + 1;
                end if;
                expected := unsigned(m_tdata(27 downto 0)) + 1;
                if m_tlast(0) = '1' then
                    pkts := pkts + 1;
                end if;
                if cycle > WIN_START then
                    words := words + 1;
                end if;
            end if;
        end loop;

        rate_x1000 := words * 1000 / WIN_CYCLES;
        report "RESULT first_output_cycle=" & integer'image(first_seen) &
               " total_words=" & integer'image(total) &
               " packets=" & integer'image(pkts) &
               " window_words=" & integer'image(words) &
               " window_cycles=" & integer'image(WIN_CYCLES) &
               " rate_x1000=" & integer'image(rate_x1000) & " (palabras por 1000 ciclos)" &
               " gaps=" & integer'image(gaps) &
               " ramp_overflow=" & integer'image(to_integer(unsigned(overflow))) &
               " decode_err=" & integer'image(to_integer(unsigned(decode_err)));
        done <= true;
        wait;
    end process;

end architecture sim;
