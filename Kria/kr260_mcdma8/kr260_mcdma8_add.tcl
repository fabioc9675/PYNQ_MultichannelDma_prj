# kr260_mcdma8_add.tcl - Adds the 8-ramp MCDMA capture to the Kria base design
# (kria_bd: clk_wiz 100/200 MHz, axi_intc, uf_leds, fan on HPM0_LPD).
#   8 x axis_ramp -> 8 x AXIS Data FIFO (2048, packet mode) -> AXIS Switch 8:1
#   -> AXI MCDMA (S2MM only, 8 channels, 64-bit addresses) -> S_AXI_HP0_FPD -> DDR
# Registers on the existing ps8_0_axi_periph (M_AXI_HPM0_LPD):
#   0x8001_0000 MCDMA, 0x8002_0000 ovf_gpio (overflow 5..8), 0x8003_0000 ramp_gpio (ctrl + overflow 1..4);
#   the base design's uf_leds moves from 0x800A_0000 to 0x8004_0000 (the map of the repo's kria_bd.bd)
# Interrupts: s2mm_ch1..8 -> pl_ps_irq1[7:0] = GIC 136..143 (pl_ps_irq0 stays for axi_intc).
# Everything new runs on clk_wiz_0/clk_out1 (100 MHz) with proc_sys_reset_1.
#
# Use: open the project with kria_bd open and axis_ramp.vhd among the sources, then
#   source kr260_mcdma8_add.tcl
set NRAMPS 8
set ps [get_bd_cells zynq_ultra_ps_e_0]
set clk [get_bd_pins clk_wiz_0/clk_out1]
set aresetn [get_bd_pins proc_sys_reset_1/peripheral_aresetn]

# --- PS: HP0 for the DMA and the second group of PL interrupts ---------------------------
set_property -dict [list CONFIG.PSU__USE__S_AXI_GP2 {1} CONFIG.PSU__USE__IRQ1 {1}] $ps
connect_bd_net $clk [get_bd_pins $ps/saxihp0_fpd_aclk]

# --- AXI MCDMA: S2MM only, 8 channels, 64-bit addresses -----------------------------------
set mcdma [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_mcdma:1.1 axi_mcdma_0]
set_property -dict [list \
  CONFIG.c_include_mm2s {0} \
  CONFIG.c_num_s2mm_channels $NRAMPS \
  CONFIG.c_sg_length_width {23} \
  CONFIG.c_addr_width {64} \
] $mcdma

# --- GPIO: ramp_gpio ch1 out = ctrl, ch2 in = overflow 1..4; ovf_gpio in = overflow 5..8 ---
set gpio_ctrl [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 ramp_gpio]
set_property -dict [list CONFIG.C_ALL_OUTPUTS {1} CONFIG.C_GPIO_WIDTH {32} CONFIG.C_DOUT_DEFAULT {0x00000000} \
  CONFIG.C_IS_DUAL {1} CONFIG.C_ALL_INPUTS_2 {1} CONFIG.C_GPIO2_WIDTH {32}] $gpio_ctrl
set gpio_ovf [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 ovf_gpio]
set_property -dict [list CONFIG.C_ALL_INPUTS {1} CONFIG.C_GPIO_WIDTH {32}] $gpio_ovf
set ovf_lo [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:2.1 concat_ovf_lo]
set ovf_hi [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:2.1 concat_ovf_hi]
foreach c [list $ovf_lo $ovf_hi] {
  set_property -dict [list CONFIG.NUM_PORTS {4} CONFIG.IN0_WIDTH {8} CONFIG.IN1_WIDTH {8} \
    CONFIG.IN2_WIDTH {8} CONFIG.IN3_WIDTH {8}] $c
}

# --- Ramps, packet FIFOs, switch -------------------------------------------------------------
set sw [create_bd_cell -type ip -vlnv xilinx.com:ip:axis_switch:1.1 axis_switch_0]
set_property -dict [list CONFIG.NUM_SI $NRAMPS CONFIG.NUM_MI {1}] $sw
for {set n 0} {$n < $NRAMPS} {incr n} {
  set ramp [create_bd_cell -type module -reference axis_ramp axis_ramp_$n]
  set_property CONFIG.CHANNEL [expr {$n + 1}] $ramp
  set fifo [create_bd_cell -type ip -vlnv xilinx.com:ip:axis_data_fifo:2.0 axis_data_fifo_$n]
  set_property -dict [list CONFIG.FIFO_DEPTH {2048} CONFIG.FIFO_MODE {2}] $fifo
  connect_bd_intf_net [get_bd_intf_pins $ramp/m_axis] [get_bd_intf_pins $fifo/S_AXIS]
  connect_bd_intf_net [get_bd_intf_pins $fifo/M_AXIS] [get_bd_intf_pins $sw/S[format %02d $n]_AXIS]
  connect_bd_net [get_bd_pins $gpio_ctrl/gpio_io_o] [get_bd_pins $ramp/ctrl]
  connect_bd_net $clk [get_bd_pins $ramp/aclk] [get_bd_pins $fifo/s_axis_aclk]
  connect_bd_net $aresetn [get_bd_pins $ramp/aresetn] [get_bd_pins $fifo/s_axis_aresetn]
  if {$n < 4} { set cc $ovf_lo; set k $n } else { set cc $ovf_hi; set k [expr {$n - 4}] }
  connect_bd_net [get_bd_pins $ramp/overflow] [get_bd_pins $cc/In$k]
}
connect_bd_net [get_bd_pins $ovf_lo/dout] [get_bd_pins $gpio_ctrl/gpio2_io_i]
connect_bd_net [get_bd_pins $ovf_hi/dout] [get_bd_pins $gpio_ovf/gpio_io_i]
connect_bd_intf_net [get_bd_intf_pins $sw/M00_AXIS] [get_bd_intf_pins $mcdma/S_AXIS_S2MM]
connect_bd_net $clk [get_bd_pins $sw/aclk]
connect_bd_net $aresetn [get_bd_pins $sw/aresetn]

# --- Registers: three more masters on the existing ps8_0_axi_periph (HPM0_LPD) ----------------
set periph [get_bd_cells ps8_0_axi_periph]
set_property CONFIG.NUM_MI {5} $periph
connect_bd_intf_net [get_bd_intf_pins $periph/M02_AXI] [get_bd_intf_pins $mcdma/S_AXI_LITE]
connect_bd_intf_net [get_bd_intf_pins $periph/M03_AXI] [get_bd_intf_pins $gpio_ctrl/S_AXI]
connect_bd_intf_net [get_bd_intf_pins $periph/M04_AXI] [get_bd_intf_pins $gpio_ovf/S_AXI]
foreach m {M02 M03 M04} {
  connect_bd_net $clk [get_bd_pins $periph/${m}_ACLK]
  connect_bd_net $aresetn [get_bd_pins $periph/${m}_ARESETN]
}

# --- Memory: MCDMA S2MM + SG -> new interconnect 2x1 -> S_AXI_HP0_FPD -------------------------
set mem [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_interconnect:2.1 axi_mem_intercon]
set_property -dict [list CONFIG.NUM_SI {2} CONFIG.NUM_MI {1}] $mem
connect_bd_intf_net [get_bd_intf_pins $mcdma/M_AXI_S2MM] [get_bd_intf_pins $mem/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins $mcdma/M_AXI_SG] [get_bd_intf_pins $mem/S01_AXI]
connect_bd_intf_net [get_bd_intf_pins $mem/M00_AXI] [get_bd_intf_pins $ps/S_AXI_HP0_FPD]
foreach p [get_bd_pins -of_objects $mem -filter {TYPE == clk}] { connect_bd_net $clk $p }
foreach p [get_bd_pins -of_objects $mem -filter {TYPE == rst}] { connect_bd_net $aresetn $p }

# --- MCDMA and GPIO clocks/resets ------------------------------------------------------------------
foreach p [get_bd_pins -of_objects $mcdma -filter {TYPE == clk}] { connect_bd_net $clk $p }
connect_bd_net $aresetn [get_bd_pins $mcdma/axi_resetn]
foreach g [list $gpio_ctrl $gpio_ovf] {
  connect_bd_net $clk [get_bd_pins $g/s_axi_aclk]
  connect_bd_net $aresetn [get_bd_pins $g/s_axi_aresetn]
}

# --- Interrupts: s2mm_ch1..8 -> pl_ps_irq1[7:0] ------------------------------------------------
set irq [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:2.1 concat_mcdma_irq]
set_property CONFIG.NUM_PORTS $NRAMPS $irq
for {set n 0} {$n < $NRAMPS} {incr n} {
  connect_bd_net [get_bd_pins $mcdma/s2mm_ch[expr {$n + 1}]_introut] [get_bd_pins $irq/In$n]
}
connect_bd_net [get_bd_pins $irq/dout] [get_bd_pins $ps/pl_ps_irq1]

# --- Switch: route by TDEST 0..7, re-arbitrate only at TLAST (needs the inherited TLAST) -------
validate_bd_design -quiet
set_property -dict [list CONFIG.ARB_ON_TLAST {1}] $sw
set_property -dict [list CONFIG.ARB_ON_MAX_XFERS {0} CONFIG.M00_AXIS_HIGHTDEST {0x00000007}] $sw

# --- Addresses ----------------------------------------------------------------------------------------
set data [get_bd_addr_spaces zynq_ultra_ps_e_0/Data]
assign_bd_address -offset 0x80010000 -range 0x00010000 -target_address_space $data [get_bd_addr_segs axi_mcdma_0/S_AXI_LITE/Reg] -force
assign_bd_address -offset 0x80020000 -range 0x00010000 -target_address_space $data [get_bd_addr_segs ovf_gpio/S_AXI/Reg] -force
assign_bd_address -offset 0x80030000 -range 0x00010000 -target_address_space $data [get_bd_addr_segs ramp_gpio/S_AXI/Reg] -force
set_property offset 0x80040000 [get_bd_addr_segs zynq_ultra_ps_e_0/Data/SEG_uf_leds_Reg]
assign_bd_address ;# the MCDMA's SG and S2MM spaces -> HP0 (DDR low and high)

validate_bd_design
foreach p {CONFIG.ARB_ON_TLAST CONFIG.ARB_ON_MAX_XFERS CONFIG.M00_AXIS_HIGHTDEST} { puts "SWITCH: $p = [get_property $p $sw]" }
save_bd_design
