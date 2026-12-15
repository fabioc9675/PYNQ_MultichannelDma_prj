#
# Program the PYNQ-Z2 over JTAG and run mcdma_app (same as Vitis
# "Run As > Launch Hardware"). Board in JTAG boot mode, USB connected.
#
# Usage (Git Bash, from this Vitis/ folder, after building the app):
#   xsct.bat run.tcl          # iteration 1: mcdma_app
#   xsct.bat run.tcl ramp     # iteration 2: ramp_app
#
# The program output goes to the board UART (115200 8N1): open a serial
# terminal on the board COM port BEFORE running this script.

set which [expr {$argc > 0 ? [lindex $argv 0] : "mcdma"}]
switch -- $which {
  mcdma   { set platform mcdma_platform;      set app mcdma_app; set proj mcdma }
  ramp    { set platform mcdma_ramp_platform; set app ramp_app;  set proj mcdma_ramp }
  default { error "Unknown design '$which': use mcdma (default) or ramp" }
}

# $platform/hw is filled by "platform create" (XSA, bitstream, ps7_init);
# export/$platform/hw may be incomplete if "platform generate" failed.
set hw  [file normalize $platform/hw]
set xsa $hw/${proj}_bd_wrapper.xsa
set bit [lindex [glob -nocomplain $hw/*.bit] 0]
set elf [file normalize $app/Debug/$app.elf]

foreach f [list $xsa $bit $elf $hw/ps7_init.tcl] {
  if {$f eq "" || ![file exists $f]} {
    error "Missing file: '$f'. Run platform.tcl and build the app first."
  }
}

puts "Bitstream: $bit"
puts "ELF:       $elf"

# Local hw_server (started automatically by xsct if not running)
connect

# Reset the whole system
targets -set -nocase -filter {name =~ "APU*"}
rst -system
after 2000

# Program the PL with the bitstream
targets -set -nocase -filter {name =~ "xc7z*"}
fpga -file $bit

# Load the hardware description and initialize the PS (DDR, clocks, MIO)
targets -set -nocase -filter {name =~ "APU*"}
loadhw -hw $xsa -mem-ranges [list {0x40000000 0xbfffffff}] -regs
configparams force-mem-access 1
source $hw/ps7_init.tcl
ps7_init
ps7_post_config

# Download and run the application on CPU0
targets -set -nocase -filter {name =~ "*A9*#0"}
rst -processor
dow $elf
configparams force-mem-access 0
con

puts "Application running: check the UART terminal."
