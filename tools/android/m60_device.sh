#!/system/bin/sh
# Keep the compositor ring-buffer reader alive across USB re-enumeration.
set -eu
cd "$1"
pid=$2
package=$3
layer=$4
warmup=$5
duration=$6
logcat --pid="$pid" -s MGIP > renderer.log &
logger=$!
trap 'kill "$logger" 2>/dev/null || true' EXIT
sleep "$warmup"
start=$(cut -d. -f1 /proc/uptime)
next=$start
while true; do
    now=$(cut -d. -f1 /proc/uptime)
    [ "$now" -lt "$((start + duration + 4))" ] || break
    echo BATCH
    dumpsys SurfaceFlinger --latency "$layer"
    if [ "$now" -ge "$next" ]; then
        [ "$(pidof "$package")" = "$pid" ] || exit 2
        {
            echo "elapsed=$((now - start))"
            dumpsys thermalservice
            dumpsys battery
            dumpsys meminfo "$package" | grep -E "TOTAL PSS:|Graphics:"
            cat /sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq || true
        } >> thermal.txt
        next=$((now + 60))
    fi
    sleep .65
done
[ "$(pidof "$package")" = "$pid" ] || exit 2
echo DONE
