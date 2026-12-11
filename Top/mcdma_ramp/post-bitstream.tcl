# User post-bitstream hook, sourced by Hog/Tcl/integrated/post-bitstream.tcl
# at the end of the bitstream step (batch WORKFLOW or GUI "Generate Bitstream").
#
# Hog exports the XSA to bin/<proj>-<version>/<proj>-<version>.xsa (traceable name).
# Here we copy it to Products/ with a stable name, so Vitis' platform.tcl
# can always point to the same path.
#
# Variables available from Hog: repo_path, dst_dir, proj_name, describe

set products_dir [file normalize "$repo_path/Products"]
set src_xsa      [file normalize "$dst_dir/${proj_name}-${describe}.xsa"]
set dst_xsa_name "mcdma_ramp_bd_wrapper.xsa"

if {[file exists $src_xsa]} {
  file mkdir $products_dir
  file copy -force $src_xsa "$products_dir/$dst_xsa_name"
  # Keep a note of which version the stable XSA comes from
  set fp [open "$products_dir/xsa_version_${proj_name}.txt" w]
  puts $fp "${proj_name}-${describe}"
  close $fp
  Msg Info "XSA copied to $products_dir/$dst_xsa_name (version ${describe})"
} else {
  Msg Warning "XSA not found at $src_xsa: nothing copied to Products/. \
  Check Projects/$proj_name/$proj_name.runs/impl_1/hog_write_hw_platform.log"
}
