# Simulate the stream path of mcdma_ramp_bd (ramp -> packet FIFO -> AXIS switch)
# with the real Vivado IP, in a throw-away project under sim/work/.
# Run through run_tb_axis_chain.sh:  vivado -mode batch -source tb_axis_chain.tcl -tclargs <arb>
#   arb = tlast : switch arbitrates on TLAST, max transfers 0 (what the guide asks for)
#   arb = word  : switch arbitrates after every transfer (IP default; what 6aab0c7 had)

set arb [lindex $argv 0]
if {$arb ni {tlast word}} { error "Usage: -tclargs tlast|word" }

set here [file normalize [file dirname [info script]]]
set repo [file normalize $here/..]
set proj_dir $here/work/chain_$arb

create_project chain_$arb $proj_dir -part xc7z020clg400-1 -force
set_property target_language VHDL [current_project]

add_files -norecurse $repo/src/axis_ramp.vhd
add_files -fileset sim_1 -norecurse $here/tb_axis_chain.vhd
set_property file_type {VHDL 2008} [get_files tb_axis_chain.vhd]

# Same configuration as axis_data_fifo_0 in mcdma_ramp_bd
create_ip -name axis_data_fifo -vendor xilinx.com -library ip -version 2.0 -module_name fifo_pkt
set_property -dict [list \
  CONFIG.TDATA_NUM_BYTES 4 CONFIG.TID_WIDTH 8 CONFIG.TDEST_WIDTH 4 CONFIG.TUSER_WIDTH 16 \
  CONFIG.HAS_TLAST 1 CONFIG.FIFO_DEPTH 2048 CONFIG.FIFO_MODE 2] [get_ips fifo_pkt]

# Same configuration as axis_switch_0, except the arbitration under test
create_ip -name axis_switch -vendor xilinx.com -library ip -version 1.1 -module_name sw_4to1
set_property -dict [list \
  CONFIG.NUM_SI 4 CONFIG.NUM_MI 1 CONFIG.ROUTING_MODE 0 \
  CONFIG.TDATA_NUM_BYTES 4 CONFIG.HAS_TLAST 1 CONFIG.TID_WIDTH 8 CONFIG.TDEST_WIDTH 4 \
  CONFIG.TUSER_WIDTH 16 CONFIG.M00_AXIS_BASETDEST 0x00000000 \
  CONFIG.M00_AXIS_HIGHTDEST 0x00000003] [get_ips sw_4to1]
if {$arb eq "tlast"} {
  # In the GUI, max transfers 0 is only accepted once TLAST arbitration is on
  set_property CONFIG.ARB_ON_TLAST 1 [get_ips sw_4to1]
  set_property CONFIG.ARB_ON_MAX_XFERS 0 [get_ips sw_4to1]
} else {
  set_property -dict [list CONFIG.ARB_ON_TLAST 0 CONFIG.ARB_ON_MAX_XFERS 1] [get_ips sw_4to1]
}
foreach p {ARB_ON_TLAST ARB_ON_MAX_XFERS M00_AXIS_HIGHTDEST} {
  puts "CONFIG sw_4to1 $p = [get_property CONFIG.$p [get_ips sw_4to1]]"
}

# RTL models (the switch also ships a SystemC model)
foreach ip [get_ips] {
  if {[lsearch [list_property $ip] SELECTED_SIM_MODEL] >= 0} {
    set_property SELECTED_SIM_MODEL rtl $ip
  }
}
generate_target simulation [get_ips]

set_property top tb_axis_chain [get_filesets sim_1]
set_property -name xsim.simulate.runtime -value all -objects [get_filesets sim_1]
# Only write compile/elaborate/simulate scripts: run_tb_axis_chain.sh runs them.
# (Launching them from batch Vivado under Git Bash fails with "Spawn failed: Broken pipe".)
launch_simulation -simset sim_1 -mode behavioral -scripts_only
close_project
