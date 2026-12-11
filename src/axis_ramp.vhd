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
        CHANNEL : integer range 1 to 15 := 1; -- canal S2MM del MCDMA (1..4)
        PKT_WORDS : integer range 2 to 65536 := 512 -- palabras de 32 bits por paquete
    );
    port (
        aclk : in std_logic;
        aresetn : in std_logic;
        ctrl : in std_logic_vector(31 downto 0);
        overflow : out std_logic_vector(7 downto 0); -- muestras perdidas (satura en 255)
        m_axis_tvalid : out std_logic;
        m_axis_tready : in std_logic;
        m_axis_tdata : out std_logic_vector(31 downto 0);
        m_axis_tlast : out std_logic;
        m_axis_tid : out std_logic_vector(7 downto 0);
        m_axis_tdest : out std_logic_vector(3 downto 0);
        m_axis_tuser : out std_logic_vector(15 downto 0)
    );
end entity axis_ramp;

architecture rtl of axis_ramp is

    attribute X_INTERFACE_INFO : string;
    attribute X_INTERFACE_PARAMETER : string;
    attribute X_INTERFACE_INFO of aclk : signal is "xilinx.com:signal:clock:1.0 aclk CLK";
    attribute X_INTERFACE_PARAMETER of aclk : signal is "ASSOCIATED_BUSIF m_axis, ASSOCIATED_RESET aresetn";
    attribute X_INTERFACE_INFO of aresetn : signal is "xilinx.com:signal:reset:1.0 aresetn RST";
    attribute X_INTERFACE_PARAMETER of aresetn : signal is "POLARITY ACTIVE_LOW";

    signal enable : std_logic;
    signal period : unsigned(15 downto 0);

    signal running : std_logic;
    signal div_cnt : unsigned(15 downto 0);
    signal sample : unsigned(27 downto 0);
    signal word_cnt : integer range 0 to PKT_WORDS - 1;
    signal pkt_cnt : unsigned(15 downto 0);
    signal ovf_cnt : unsigned(7 downto 0);

    signal tvalid_r : std_logic;
    signal tdata_r : std_logic_vector(31 downto 0);
    signal tlast_r : std_logic;
    signal tuser_r : std_logic_vector(15 downto 0);

begin

    enable <= ctrl(CHANNEL - 1);
    period <= unsigned(ctrl(31 downto 16));

    process (aclk)
    begin
        if rising_edge(aclk) then
            if aresetn = '0' then
                running <= '0';
                div_cnt <= (others => '0');
                sample <= (others => '0');
                word_cnt <= 0;
                pkt_cnt <= (others => '0');
                ovf_cnt <= (others => '0');
                tvalid_r <= '0';
                tdata_r <= (others => '0');
                tlast_r <= '0';
                tuser_r <= (others => '0');
            else
                -- La palabra de salida se consumio en este ciclo
                if tvalid_r = '1' and m_axis_tready = '1' then
                    tvalid_r <= '0';
                end if;

                if running = '0' then
                    -- Parada: arranca de cero cuando se habilita y la salida esta vacia
                    if enable = '1' and tvalid_r = '0' then
                        running <= '1';
                        div_cnt <= (others => '0');
                        sample <= (others => '0');
                        word_cnt <= 0;
                        pkt_cnt <= (others => '0');
                        ovf_cnt <= (others => '0');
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
                            tdata_r <= std_logic_vector(to_unsigned(CHANNEL, 4)) & std_logic_vector(sample);
                            tuser_r <= std_logic_vector(pkt_cnt);
                            if word_cnt = PKT_WORDS - 1 then
                                tlast_r <= '1';
                                word_cnt <= 0;
                                pkt_cnt <= pkt_cnt + 1;
                            else
                                tlast_r <= '0';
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
    m_axis_tdata <= tdata_r;
    m_axis_tlast <= tlast_r;
    m_axis_tuser <= tuser_r;
    m_axis_tid <= std_logic_vector(to_unsigned(CHANNEL, 8));
    m_axis_tdest <= std_logic_vector(to_unsigned(CHANNEL - 1, 4));
    overflow <= std_logic_vector(ovf_cnt);

end architecture rtl;