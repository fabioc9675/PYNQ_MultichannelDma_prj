# build.tcl - KR260: base design (kria_bd) + 8 ramps -> MCDMA, from nothing to bitstream and XSA.
# Git Bash, in this folder:  vivado -mode batch -source build.tcl
# (or in the Vivado Tcl console: cd <this folder>; source build.tcl)
# Project in proj/, results (bitstream, XSA, reports) in out/: both ignored by git.
set here [file normalize [file dirname [info script]]]
set repo [file normalize $here/../..]
file mkdir $here/out

create_project kr260_mcdma8 $here/proj -part xck26-sfvc784-2LV-c -force
set_property board_part xilinx.com:kr260_som:part0:1.1 [current_project]
set_property board_connections {som240_1_connector xilinx.com:kr260_carrier:som240_1_connector:1.0 som240_2_connector xilinx.com:kr260_carrier:som240_2_connector:1.0} [current_project]
set_property target_language VHDL [current_project]

# The ramp (module reference in the BD) and the constraints of the base design
add_files -norecurse $repo/src/axis_ramp.vhd
add_files -fileset constrs_1 -norecurse [list $here/base_design/constraints/fan_pinout.xdc $here/base_design/constraints/uf_leds.xdc]
update_compile_order -fileset sources_1

# Base design, then the 8 ramps and the MCDMA on top
source $here/base_design/kria_bd.tcl
source $here/kr260_mcdma8_add.tcl

set w [make_wrapper -files [get_files kria_bd.bd] -top]
add_files -norecurse $w
set_property top kria_bd_wrapper [current_fileset]
update_compile_order -fileset sources_1

launch_runs impl_1 -to_step write_bitstream -jobs 6
wait_on_run impl_1
puts "IMPL STATUS: [get_property STATUS [get_runs impl_1]]"
open_run impl_1
report_timing_summary -file $here/out/timing.rpt
report_utilization -file $here/out/util.rpt
file copy -force [get_property DIRECTORY [get_runs impl_1]]/kria_bd_wrapper.bit $here/out/kr260_mcdma8.bit
write_hw_platform -fixed -include_bit -force -file $here/out/kria_bd_wrapper.xsa
puts "DONE: $here/out"
