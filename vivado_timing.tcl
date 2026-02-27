# Vivado Timing Analysis Script for ETRoute Comparison
# Usage: vivado -mode batch -source vivado_timing.tcl -tclargs <dcp_file> <report_prefix>

set dcp_file [lindex $argv 0]
set prefix   [lindex $argv 1]
if {$prefix eq ""} {
    set prefix [file rootname [file tail $dcp_file]]
}
set rpt_dir [file dirname $dcp_file]

puts "============================================================="
puts " Vivado Timing Analysis"
puts " DCP: $dcp_file"
puts " Reports: ${rpt_dir}/${prefix}_*.rpt"
puts "============================================================="

# Open checkpoint
open_checkpoint $dcp_file

# Route status
report_route_status
report_route_status -file ${rpt_dir}/${prefix}_route_status.rpt

# Unconstrained max delay (no clocks defined in contest benchmarks)
report_timing -no_header -max_paths 20 -delay_type max \
    -file ${rpt_dir}/${prefix}_max_delay.rpt
puts "\n--- Top 5 Max Delay Paths ---"
report_timing -no_header -max_paths 5 -delay_type max

# Design analysis
report_design_analysis -max_paths 20 -logic_level_distribution \
    -file ${rpt_dir}/${prefix}_design_analysis.rpt

# Utilization
report_utilization -file ${rpt_dir}/${prefix}_utilization.rpt

close_design
puts "\nDone. Reports written to ${rpt_dir}/"
