#!/bin/sh
# uio_bind.sh - Hand every device-tree node with compatible "generic-uio" to the
# uio_pdrv_genirq driver, whether it is built into the kernel or a module loaded
# without of_id. Run with sudo after loading the overlay.
modprobe uio_pdrv_genirq 2>/dev/null
for d in /sys/bus/platform/devices/*; do
	[ -f "$d/of_node/compatible" ] || continue
	grep -q "generic-uio" "$d/of_node/compatible" || continue
	n=$(basename "$d")
	[ -e "$d/driver" ] && { echo "$n: already bound"; continue; }
	echo uio_pdrv_genirq > "$d/driver_override"
	echo "$n" > /sys/bus/platform/drivers/uio_pdrv_genirq/bind && echo "$n: bound"
done
for u in /sys/class/uio/uio*; do [ -e "$u" ] && echo "$u: $(cat $u/name)"; done
