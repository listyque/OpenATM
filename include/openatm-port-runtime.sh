# OpenATM game launcher interface. Source this file, then call openatm_port_init.

openatm_port_geometry() {
    local geometry path virtual_height drm_modes drm_size
    geometry=$(fbset -fb "$1" 2>/dev/null | awk '$1 == "geometry" {print $2, $3, $5; exit}')
    if [ -z "$geometry" ]; then
        path="$(openatm_port_sysfs)/class/graphics/${1##*/}"
        virtual_height=$(sed -n '1s/^[0-9][0-9]*,\([0-9][0-9]*\)$/\1/p' "$path/virtual_size" 2>/dev/null || :)
        geometry=$(sed -n "1s/^[A-Z]:\([0-9][0-9]*\)x\([0-9][0-9]*\).*/\1 \2 ${virtual_height:-0}/p" \
            "$path/mode" 2>/dev/null || :)
    fi
    if [ -z "$geometry" ]; then
        for drm_modes in "$(openatm_port_sysfs)"/class/drm/card*-*/modes; do
            [ -r "$drm_modes" ] || continue
            drm_size=$(sed -n '1s/^\([0-9][0-9]*\)x\([0-9][0-9]*\).*/\1 \2 0/p' "$drm_modes" 2>/dev/null || :)
            if [ -n "$drm_size" ]; then
                geometry=$drm_size
                break
            fi
        done
    fi
    printf '%s\n' "$geometry"
}

openatm_port_sysfs() {
    printf '%s\n' "${OPENATM_PORT_SYSFS:-/sys}"
}

openatm_port_init() {
    local directory=$1 entry=$2 identities profiles record size pages virtual_height
    local panel_w panel_h rotation render_w render_h direct_lcd direct_hdmi input confirm cancel
    identities=${OPENATM_PORT_DEVICETREE:-/proc/device-tree}
    [ -d "$identities" ] || identities="$(openatm_port_sysfs)/firmware/devicetree/base"
    profiles=${OPENATM_PORT_PROFILES:-/etc/openatm/port-profiles.conf}
    [ -r "$profiles" ] || profiles="$directory/openatm-port-profiles.conf"
    if [ ! -r "$profiles" ]; then
        printf 'OpenATM: port profile file is missing at %s\n' "$profiles" >&2
        return 2
    fi
    OPENATM_PORT_BOARD=
    if [ -r "$identities/chosen/openatm,board" ]; then
        OPENATM_PORT_BOARD=$(tr -d '\000' <"$identities/chosen/openatm,board")
    fi
    case "$OPENATM_PORT_BOARD" in ''|*[!a-z0-9_-]*) OPENATM_PORT_BOARD=unknown ;; esac

    OPENATM_PORT_SESSION=native
    OPENATM_PORT_OUTPUT=lcd
    case "$entry" in
        auto) if [ -n "${DISPLAY:-}" ]; then entry=desktop; else entry=lcd; fi ;;
    esac
    case "$entry" in
        desktop)
            OPENATM_PORT_SESSION=desktop
            [ "${OPENATM_DESKTOP_FB:-}" = /dev/fb0 ] || OPENATM_PORT_OUTPUT=hdmi
            ;;
        lcd) ;;
        hdmi) OPENATM_PORT_OUTPUT=hdmi ;;
        *) printf 'OpenATM: unknown port entry point %s\n' "$entry" >&2; return 2 ;;
    esac
    OPENATM_PORT_FB=/dev/fb0
    [ "$OPENATM_PORT_OUTPUT" = lcd ] || OPENATM_PORT_FB=/dev/fb1

    size=$(openatm_port_geometry "$OPENATM_PORT_FB")
    if [ -z "$size" ] && [ "$OPENATM_PORT_SESSION" = desktop ] && [ -n "${DISPLAY:-}" ]; then
        size=$(xrandr --current 2>/dev/null | awk '$1 == "Screen" {
            for (i = 1; i + 3 <= NF; i++) if ($i == "current") {
                height=$(i+3); sub(/,$/, "", height); print $(i+1), height, 0; exit
            }
        }')
    fi
    set -- $size
    OPENATM_PORT_WIDTH=${1:-0}
    OPENATM_PORT_HEIGHT=${2:-0}
    virtual_height=${3:-0}
    case "$OPENATM_PORT_WIDTH:$OPENATM_PORT_HEIGHT:$virtual_height" in
        *[!0-9:]*) return 2 ;;
    esac

    record=$(awk -v board="$OPENATM_PORT_BOARD" -v w="$OPENATM_PORT_WIDTH" -v h="$OPENATM_PORT_HEIGHT" '
        NF != 11 || $1 !~ /^[a-z0-9_-]+$/ || $8 !~ /^(yes|no|probe)$/ ||
        $7 !~ /^(yes|no|probe)$/ || $4 !~ /^(normal|cw|ccw)$/ || $9 !~ /^[a-z0-9_-]+$/ {next}
        $2 !~ /^[1-9][0-9]*$/ || $3 !~ /^[1-9][0-9]*$/ ||
        $5 !~ /^[1-9][0-9]*$/ || $6 !~ /^[1-9][0-9]*$/ ||
        $2 > 16384 || $3 > 16384 || $5 > 16384 || $6 > 16384 {next}
        $10 !~ /^[1-9][0-9]*$/ || $11 !~ /^[1-9][0-9]*$/ || $10 > 767 || $11 > 767 || $10 == $11 {next}
        $1 == board {$1=$1; print; found=1; exit}
        $2 == w && $3 == h {legacy=$4 " " $5 " " $6; n++}
        END {if (!found && n == 1) print legacy}' "$profiles")
    OPENATM_PORT_ROTATION=normal
    OPENATM_PORT_RENDER_WIDTH=640
    OPENATM_PORT_RENDER_HEIGHT=480
    OPENATM_PORT_DIRECT=probe
    OPENATM_PORT_INPUT_PROFILE=generic
    OPENATM_PORT_KEY_CONFIRM=158
    OPENATM_PORT_KEY_CANCEL=352
    case "$record" in
    "$OPENATM_PORT_BOARD "*)
        read -r board panel_w panel_h rotation render_w render_h direct_lcd direct_hdmi input confirm cancel <<EOF
$record
EOF
        OPENATM_PORT_INPUT_PROFILE=$input
        OPENATM_PORT_KEY_CONFIRM=$confirm
        OPENATM_PORT_KEY_CANCEL=$cancel
        if [ "$OPENATM_PORT_OUTPUT" = lcd ]; then
            if [ "$OPENATM_PORT_WIDTH" = "$panel_w" ] && [ "$OPENATM_PORT_HEIGHT" = "$panel_h" ]; then
                OPENATM_PORT_ROTATION=$rotation
                OPENATM_PORT_RENDER_WIDTH=$render_w
                OPENATM_PORT_RENDER_HEIGHT=$render_h
            fi
            OPENATM_PORT_DIRECT=$direct_lcd
        else
            OPENATM_PORT_DIRECT=$direct_hdmi
        fi
        ;;
    ?*)
        # A legacy image can identify the panel geometry without identifying the board.
        if [ "$OPENATM_PORT_BOARD" = unknown ] && [ "$OPENATM_PORT_OUTPUT" = lcd ]; then
            read -r OPENATM_PORT_ROTATION OPENATM_PORT_RENDER_WIDTH OPENATM_PORT_RENDER_HEIGHT <<EOF
$record
EOF
        fi
        ;;
    esac
    pages=0
    if [ "$OPENATM_PORT_HEIGHT" -gt 0 ]; then
        pages=$((virtual_height / OPENATM_PORT_HEIGHT))
    fi
    if [ "$virtual_height" -gt 0 ] && [ "$pages" -lt 2 ] &&
       { [ "$OPENATM_PORT_OUTPUT" = hdmi ] || [ ! -c /dev/openatm-lcd ]; }; then
        OPENATM_PORT_DIRECT=no
    fi

    export OPENATM_PORT_BOARD OPENATM_PORT_SESSION OPENATM_PORT_OUTPUT OPENATM_PORT_FB
    export OPENATM_PORT_WIDTH OPENATM_PORT_HEIGHT OPENATM_PORT_ROTATION
    export OPENATM_PORT_RENDER_WIDTH OPENATM_PORT_RENDER_HEIGHT OPENATM_PORT_DIRECT
    export OPENATM_PORT_INPUT_PROFILE OPENATM_PORT_KEY_CONFIRM OPENATM_PORT_KEY_CANCEL
    if [ "${OPENATM_PORT_TRACE:-0}" = 1 ]; then
        printf 'OpenATM: board=%s session=%s output=%s fb=%s geometry=%sx%s rotation=%s render=%sx%s direct=%s input=%s\n' \
            "$OPENATM_PORT_BOARD" "$OPENATM_PORT_SESSION" "$OPENATM_PORT_OUTPUT" "$OPENATM_PORT_FB" \
            "$OPENATM_PORT_WIDTH" "$OPENATM_PORT_HEIGHT" "$OPENATM_PORT_ROTATION" \
            "$OPENATM_PORT_RENDER_WIDTH" "$OPENATM_PORT_RENDER_HEIGHT" "$OPENATM_PORT_DIRECT" "$OPENATM_PORT_INPUT_PROFILE" >&2
    fi
}

openatm_port_sgx_driver() {
    local driver
    if [ -c /dev/dri/renderD128 ]; then
        driver=$(command -v sgx-mesa-run || :)
        if [ -z "$driver" ] && [ -x "$1/../openatm-runtime/sgx-mesa-run" ]; then
            driver="$1/../openatm-runtime/sgx-mesa-run"
        fi
        if [ -n "$driver" ]; then
            printf '%s\n' "$driver"
            return 0
        fi
    fi
    driver=$(command -v sgx-run || :)
    if [ -z "$driver" ] && [ -x "$1/../openatm-runtime/sgx-run" ]; then
        driver="$1/../openatm-runtime/sgx-run"
    fi
    if [ -z "$driver" ]; then
        driver=$(command -v sgx-mesa-run || :)
    fi
    if [ -z "$driver" ] && [ -x "$1/../openatm-runtime/sgx-mesa-run" ]; then
        driver="$1/../openatm-runtime/sgx-mesa-run"
    fi
    [ -n "$driver" ] || return 1
    printf '%s\n' "$driver"
}
