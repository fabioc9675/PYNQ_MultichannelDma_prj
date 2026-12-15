# User post-creation hook, sourced by Hog after creating the project and adding its files.
# The KR260 carrier connection (the two SOM240 connectors). It is not in hog.conf because
# Hog sets the properties of [main] in its own order and BOARD_PART, set afterwards, clears it.
set_property board_connections {som240_1_connector xilinx.com:kr260_carrier:som240_1_connector:1.0 som240_2_connector xilinx.com:kr260_carrier:som240_2_connector:1.0} [current_project]
Msg Info "KR260 carrier connection: [get_property board_connections [current_project]]"
