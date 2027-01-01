#!/system/bin/sh

if [ "${SURFING_SERVICE_SHELL:-}" != "mksh" ]; then
    export SURFING_SERVICE_SHELL=mksh
    exec /system/bin/sh "$0" "$@"
fi

if [ "${1:-}" != "--now" ] && [ -f /dev/.surf_svc_boot ]; then
    exit 0
fi
: > /dev/.surf_svc_boot

export PATH="/data/adb/box_bll/bin:$PATH"

BASE_MODULES_DIR="/data/adb/modules"

SURFING_DIR="${BASE_MODULES_DIR}/Surfing"
SCRIPTS_DIR="/data/adb/box_bll/scripts"
BIN_DIR="/data/adb/box_bll/bin"

[ -f "${SCRIPTS_DIR}/box.config" ] && . "${SCRIPTS_DIR}/box.config"
state_dir="${state_dir:-/dev/.surfing}"
WATCHERS_LIB_ONLY=1
. "${SCRIPTS_DIR}/box.watchers"
unset WATCHERS_LIB_ONLY

(
until [ "$(getprop sys.boot_completed)" = "1" ]; do
  sleep 3
done
BOX_BOOT=1 "${SCRIPTS_DIR}/box.boot"
) &

HOSTS_PATH="/data/adb/box_bll/clash/etc"
HOSTS_FILE="${HOSTS_PATH}/hosts"
SYSTEM_HOSTS="/system/etc/hosts"

/system/bin/mkdir -p "$HOSTS_PATH" "$state_dir"
chmod 700 "$state_dir" 2>/dev/null
[ -w "$state_dir" ] || echo "状态目录不可写: $state_dir" >&2

if [ -f "$HOSTS_FILE" ]; then
    mount -o bind "$HOSTS_FILE" "$SYSTEM_HOSTS" 2>/dev/null
fi

sleep 1
watcher_stop_all
watcher_start_all

delete_op_coloros16_fw_rules() {
    brand=$(getprop ro.product.brand | tr '[:upper:]' '[:lower:]')
    case "$brand" in
        oppo|oneplus|realme|oplus)
            ;;
        *)
            return 0
            ;;
    esac

    sleep 120

    CHAINS="fw_INPUT fw_OUTPUT"
    PROTOS="ipv4 ipv6"
    for proto in $PROTOS; do
        [ "$proto" = "ipv4" ] && cmd="iptables" || cmd="ip6tables"
        
        for chain in $CHAINS; do
            $cmd -t filter -nL "$chain" >/dev/null 2>&1 || continue
            lines=$($cmd -t filter -nL "$chain" --line-numbers \
                    | grep "REJECT" \
                    | awk '{print $1}' \
                    | sort -rn)
            for line in $lines; do
                [ -n "$line" ] && [ "$line" -gt 0 ] || continue
                $cmd -t filter -D "$chain" "$line" 2>/dev/null
            done
        done
    done
}

delete_op_coloros16_fw_rules &
