#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"

usage() { echo "Usage: ./flash.sh [SERIAL_PORT | --build-only]"; }
if (( $# > 1 )); then usage >&2; exit 2; fi
case ${1:-} in
    -h|--help) usage; exit 0 ;;
    --build-only) build_only=true ;;
    -*) usage >&2; exit 2 ;;
    *) build_only=false ;;
esac

if ! "$build_only"; then
    port=${1:-}
    if [[ -z $port ]]; then
        shopt -s nullglob
        ports=(/dev/ttyACM* /dev/ttyUSB* /dev/cu.usbmodem* /dev/cu.usbserial*)
        if (( ${#ports[@]} != 1 )); then
            echo "Connect the board's USB-to-UART port, or specify its device: ./flash.sh /dev/ttyACM0" >&2
            if (( ${#ports[@]} )); then printf 'Found %s\n' "${ports[@]}" >&2; fi
            exit 1
        fi
        port=${ports[0]}
    fi
    [[ -c $port ]] || { echo "Serial device unavailable: $port" >&2; exit 1; }
fi

if command -v idf.py >/dev/null; then
    if "$build_only"; then exec idf.py -DROVER_CHASSIS_TEST=OFF build; fi
    exec idf.py -DROVER_CHASSIS_TEST=OFF -p "$port" flash
fi

# This workstation keeps IDF in Docker and gives the host access to USB.
mount=$(docker inspect -f '{{range .Mounts}}{{if eq .Destination "/project"}}{{.Source}}{{end}}{{end}}' p4-audio-dev 2>/dev/null || true)
if [[ $mount != "$(pwd -P)" ]]; then
    echo "Activate ESP-IDF v5.5.6 and rerun this command." >&2
    exit 1
fi
if ! "$build_only"; then
    flasher=$(command -v esptool || true)
    flasher=${flasher:-$HOME/.platformio/penv/bin/esptool}
    [[ -x $flasher ]] || { echo "Install esptool on the host to flash from the Docker build." >&2; exit 1; }
fi
docker start p4-audio-dev >/dev/null
docker exec -w /project p4-audio-dev bash -c 'source /opt/esp/idf/export.sh >/dev/null && idf.py -DROVER_CHASSIS_TEST=OFF build'
if ! "$build_only"; then
    cd build
    exec "$flasher" --chip esp32p4 -p "$port" -b 921600 write-flash @flash_args
fi
