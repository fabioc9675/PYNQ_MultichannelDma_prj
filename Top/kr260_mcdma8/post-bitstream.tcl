# User post-bitstream hook, sourced by Hog/Tcl/integrated/post-bitstream.tcl
# at the end of the bitstream step (batch WORKFLOW or GUI "Generate Bitstream").
#
# Hog leaves the bitstream and the XSA in bin/<proj>-<version>/ (traceable names).
# Here they are copied to Kria/kr260_mcdma8/out/ with the fixed names that the
# next steps of docs/10 use (bootgen, overlay).
#
# Variables available from Hog: repo_path, dst_dir, proj_name, describe

set out_dir [file normalize "$repo_path/Kria/kr260_mcdma8/out"]
file mkdir $out_dir
foreach {src dst} [list \
    "$dst_dir/${proj_name}-${describe}.bit" "$out_dir/kr260_mcdma8.bit" \
    "$dst_dir/${proj_name}-${describe}.xsa" "$out_dir/kria_bd_wrapper.xsa"] {
  if {[file exists $src]} {
    file copy -force $src $dst
    Msg Info "Copied [file tail $src] to $dst"
  } else {
    Msg Warning "$src not found: [file tail $dst] not updated in $out_dir"
  }
}
set fp [open "$out_dir/version.txt" w]
puts $fp "${proj_name}-${describe}"
close $fp
