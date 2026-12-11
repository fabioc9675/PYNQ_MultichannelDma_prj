#
# Program the PYNQ-Z2 over JTAG and run mcdma_app (same as Vitis
# "Run As > Launch Hardware"). Board in JTAG boot mode, USB connected.
#
# Usage (Git Bash, from this Vitis/ folder, after building the app):
#   xsct.bat run.tcl
#
# The program output goes to the board UART (115200 8N1): open a serial
# terminal on the board COM port BEFORE running this script.

set hw  [file normalize mcdma_platform/export/mcdma_platform/hw]
set xsa $hw/mcdma_bd_wrapper.xsa
set bit [lindex [glob -nocomplain $hw/*.bit] 0]
set elf [file normalize mcdma_app/Debug/mcdma_app.elf]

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
