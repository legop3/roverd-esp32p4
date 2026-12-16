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

# This workstation uses the same ESP-IDF image for building and USB flashing.
mount=$(docker inspect -f '{{range .Mounts}}{{if eq .Destination "/project"}}{{.Source}}{{end}}{{end}}' p4-audio-dev 2>/dev/null || true)
if [[ $mount != "$(pwd -P)" ]]; then
    echo "Activate ESP-IDF v5.5.6 and rerun this command." >&2
    exit 1
fi
build_and_flash() {
    docker start p4-audio-dev >/dev/null
    docker exec -w /project p4-audio-dev bash -c 'source /opt/esp/idf/export.sh >/dev/null && idf.py -DROVER_CHASSIS_TEST=OFF build'
    if "$build_only"; then return; fi

    local image
    image=$(docker inspect -f '{{.Image}}' p4-audio-dev)
    echo "Flashing $port ..."
    exec docker run --rm --device "$(realpath "$port"):/dev/rover" \
        -v "$(pwd -P)/build:/firmware:ro" -w /firmware "$image" \
        python -m esptool --chip esp32p4 -p /dev/rover -b 460800 write_flash --no-compress @flash_args
}

build_and_flash
