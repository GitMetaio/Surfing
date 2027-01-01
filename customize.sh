#!/bin/sh

SKIPUNZIP=1
ASH_STANDALONE=1
MIN_KSU_VER=10670; KSU_DIR_VER=10683
LANG_EN=false
TEMP_ROOT_MODE=false
UPDATE_MODE=false

CURRENT_MODULES_DIR="/data/adb/modules"
magisk -v | grep -q lite && abort "Error: Magisk Lite is no longer supported. Please use standard Magisk / KernelSU / APatch"

SURFING_PATH="$CURRENT_MODULES_DIR/Surfing"
BOX_BLL_PATH="/data/adb/box_bll"
BIN_PATH="$BOX_BLL_PATH/bin"

SCRIPTS_PATH="$BOX_BLL_PATH/scripts"
NET_PATH="/data/misc/net"
CTR_PATH="/data/misc/net/rt_tables"
CONFIG_FILE="$BOX_BLL_PATH/clash/config.yaml"
BACKUP_FILE="$BOX_BLL_PATH/clash/proxies/subscribe_urls_backup.txt"
INSTALL_DIR="/data/app"
HOSTS_FILE="$BOX_BLL_PATH/clash/etc/hosts"
HOSTS_PATH="$BOX_BLL_PATH/clash/etc"
HOSTS_BACKUP="$BOX_BLL_PATH/clash/etc/hosts.bak"
SYSTEM_HOSTS="/system/etc/hosts"
SURFING_TILE_ZIP="$MODPATH/SurfingTile.zip"

[ "$BOOTMODE" != true ] && abort "Error: Please install via Magisk Manager / KernelSU Manager / APatch"; [ "$KSU" = true ] && [ "$KSU_VER_CODE" -lt "$MIN_KSU_VER" ] && abort "Error: Please update your KernelSU Manager version"; [ "$KSU" = true ] && [ "$KSU_VER_CODE" -lt "$KSU_DIR_VER" ] && service_dir="/data/adb/ksu/service.d" || service_dir="/data/adb/service.d"

[ ! -d "$service_dir" ] && mkdir -p "$service_dir"; unzip -qo "${ZIPFILE}" -x 'META-INF/*' -d "$MODPATH"

init_busybox_toolchain() { chmod 755 "$BIN_PATH/busybox" && (cd "$BIN_PATH" && find . -type l -delete && ./busybox --install -s . && /system/bin/rm -f mkdir); }

print_lang() { [ "$LANG_EN" = true ] && ui_print "$2" || ui_print "$1"; }

choose_volume_key() {
  timeout_seconds=10
  line=$(timeout $timeout_seconds getevent -ql | awk '/KEY_VOLUME/ {print; exit}')
  if [ -z "$line" ]; then
      print_lang "未检测到输入，执行默认操作..." "No input detected. Running default option..."
      return 1
  fi
  if echo "$line" | grep -q "KEY_VOLUMEUP"; then
      return 0
  else
      return 1
  fi
}

choose_language() {
  ui_print "*********************************"
  ui_print "请选择安装日志语言 / Choose language:"
  ui_print "音量上键 / Vol Up: 中文 (Chinese)"
  ui_print "音量下键 / Vol Down: English"
  ui_print "*********************************"
  ui_print "请在 10 秒内按下音量键 / Please press Vol Key in 10s..."
  if choose_volume_key; then
    LANG_EN=false
    ui_print "已选择: 中文"
  else
    LANG_EN=true
    ui_print "Selected: English"
  fi
  ui_print " "
}

choose_temp_root_mode() {
  print_lang "当前是否为临时 Root 环境？" "Is this a temporary Root environment?"
  print_lang "音量上键: 是 (立即在当前会话启动)" "Volume Up: Yes (start immediately in this session)"
  print_lang "音量下键: 否 (标准安装 重启后生效)" "Volume Down: No (standard install, requires reboot)"
  print_lang "请等待输入 (10s)..." "Waiting for input (10s)..."
  if choose_volume_key; then
    TEMP_ROOT_MODE=true
    print_lang "已选择: 临时 Root 模式" "Selected: temporary Root mode"
  else
    TEMP_ROOT_MODE=false
    print_lang "已选择: 标准安装模式" "Selected: standard install mode"
  fi
  ui_print " "
}

extract_subscribe_urls() {
  if [ -f "$CONFIG_FILE" ]; then
    sed -n '/# 订阅地址相关/,/profile:.*↑/p' "$CONFIG_FILE" > "$BACKUP_FILE"
    
    if [ -s "$BACKUP_FILE" ]; then
      print_lang "已备份订阅配置." "Backed up subscription configuration."
    else
      print_lang "未找到订阅块.将使用默认值." "No subscription block found. Using default."
    fi
  else
    print_lang "配置文件丢失.无法提取订阅." "Config file missing. Cannot extract subscriptions."
  fi
}

restore_subscribe_urls() {
  if [ -f "$BACKUP_FILE" ] && [ -s "$BACKUP_FILE" ]; then
    awk -v backup="$BACKUP_FILE" '
      BEGIN { skip = 0 }
      /# 订阅地址相关/ {
        skip = 1
        while ((getline < backup) > 0) { print }
        close(backup)
        next
      }
      /profile:.*↑/ {
        skip = 0
        next
      }
      !skip { print }
    ' "$CONFIG_FILE" > "$CONFIG_FILE.tmp" && mv "$CONFIG_FILE.tmp" "$CONFIG_FILE"
    print_lang "已恢复订阅配置." "Restored subscription configuration."
  else
    print_lang "未找到有效备份.跳过恢复操作." "No valid backup found. Skipped restore."
  fi
}

install_surfingtile_apk() {
  APK_TMP="$INSTALL_DIR/com.github.surfing.apk"
  rm -f "$APK_TMP"
  unzip -o "$SURFING_TILE_ZIP" "com.github.surfing.apk" -d "$INSTALL_DIR" >/dev/null 2>&1
  if [ -f "$APK_TMP" ]; then
    print_lang "正在安装 SurfingTile APK..." "Installing Surfingtile APK..."
    pm install -r "$APK_TMP"
    rm -f "$APK_TMP"
  else
    print_lang "未找到 SurfingTile APK 文件." "Surfingtile APK not found."
  fi
}

tile_installed_version() {
  v=$(dumpsys package com.github.surfing 2>/dev/null | tr ' ' '\n' | awk -F= '/^versionCode=/{print $2; exit}')
  if [ -z "$v" ]; then
    v=$(cmd package list packages --show-versioncode com.github.surfing 2>/dev/null | awk -F'versionCode:' '/versionCode:/{print $2; exit}' | tr -d ' ')
  fi
  if [ -z "$v" ]; then
    v=$(pm dump com.github.surfing 2>/dev/null | tr ' ' '\n' | awk -F= '/^versionCode=/{print $2; exit}')
  fi
  [ -n "$v" ] && echo "$v" || echo 0
}

tile_zip_version() {
  v=$(unzip -p "$SURFING_TILE_ZIP" version 2>/dev/null | awk -F= '/^versionCode=/{print $2; exit}' | tr -d ' ')
  [ -n "$v" ] && echo "$v" || echo 0
}

install_surfingtile_if_needed() {
  installed=$(tile_installed_version)
  zip_version=$(tile_zip_version)

  if [ "$installed" = "0" ]; then
    print_lang "未检测到 SurfingTile APP，是否安装？" "SurfingTile APP not found. Install it?"
    print_lang "音量上键: 安装" "Volume Up: Install"
    print_lang "音量下键: 跳过" "Volume Down: Skip"
    print_lang "请等待输入 (10s)..." "Waiting for input (10s)..."
    if choose_volume_key; then
      remove_old_surfingtile
      install_surfingtile_apk
    else
      print_lang "已跳过 SurfingTile APP 安装." "Skipped SurfingTile APP installation."
    fi
    return
  fi

  [ "$zip_version" -le "$installed" ] && return

  print_lang "正在更新 SurfingTile APP: $installed → $zip_version" "Updating SurfingTile APP: $installed -> $zip_version"
  install_surfingtile_apk
}

sync_version_from_module_prop() {
  dst_prop="$CURRENT_MODULES_DIR/Surfing/module.prop"
  if [ -f "$MODPATH/module.prop" ] && [ -d "$CURRENT_MODULES_DIR/Surfing" ]; then
    cp -f "$MODPATH/module.prop" "$dst_prop"
  fi
}

choose_to_umount_hosts_file() {
  print_lang "是否挂载 hosts 文件到系统？" "Mount the hosts file to the system?"
  print_lang "音量上键: 挂载" "Volume Up: Mount"
  print_lang "音量下键: 卸载 (恢复默认)" "Volume Down: Uninstall default"
  print_lang "请等待输入 (10s)..." "Waiting for input (10s)..."
  if choose_volume_key; then
    print_lang "Hosts 文件已挂载." "Hosts file mounted."
  else
    print_lang "Hosts 文件卸载完成." "Uninstalling hosts file is complete."
    rm -f "$HOSTS_FILE"
  fi
}

choose_hosts_mount_choice() {
  print_lang "是否挂载 hosts 文件到系统？" "Mount the hosts file to the system?"
  print_lang "音量上键: 挂载" "Volume Up: Mount"
  print_lang "音量下键: 卸载 (恢复默认)" "Volume Down: Uninstall default"
  print_lang "请等待输入 (10s)..." "Waiting for input (10s)..."
  if choose_volume_key; then
    return 0
  fi
  return 1
}

run_in_global_ns() {
  "${BIN_PATH}/busybox" nsenter -t 1 -m "$@"
}

unmount_system_hosts() {
  unmount_try=0
  while grep -q " /system/etc/hosts " /proc/1/mountinfo 2>/dev/null; do
    [ "$unmount_try" -ge 5 ] && return 1
    run_in_global_ns "${BIN_PATH}/busybox" umount -l "$SYSTEM_HOSTS" >/dev/null 2>&1 || return 1
    unmount_try=$((unmount_try + 1))
  done
  return 0
}

apply_update_hosts() {
  if [ -f "$HOSTS_FILE" ]; then
    cp -f "$HOSTS_FILE" "$HOSTS_BACKUP"
  fi

  if [ "$1" = "mount" ]; then
    mkdir -p "$HOSTS_PATH"
    cp -f "$MODPATH/box_bll/clash/etc/hosts" "$HOSTS_FILE"
    if unmount_system_hosts; then
      run_in_global_ns "${BIN_PATH}/busybox" mount -o bind "$HOSTS_FILE" "$SYSTEM_HOSTS" >/dev/null 2>&1
    fi
    print_lang "Hosts 文件已挂载." "Hosts file mounted."
  else
    if unmount_system_hosts; then
      rm -f "$HOSTS_FILE"
    fi
    print_lang "Hosts 文件卸载完成." "Uninstalling hosts file is complete."
  fi
}

choose_to_restore_config() {
  if [ -f "$BOX_BLL_PATH/clash/config.yaml.bak" ]; then
    ui_print " "
    print_lang "检测到已有 Clash 配置，是否保留？" "Existing Clash config found. Keep it?"
    print_lang "音量上键: 保留我的配置" "Volume Up: Keep my config"
    print_lang "音量下键: 使用新默认配置" "Volume Down: Use new default config"
    print_lang "请等待输入 (10s)..." "Waiting for input (10s)..."

    if choose_volume_key; then
      cp -f "$BOX_BLL_PATH/clash/config.yaml.bak" "$BOX_BLL_PATH/clash/config.yaml"
      print_lang "已保留更新前的配置." "Kept the previous config."
    else
      print_lang "已使用新默认配置." "Using the new default config."
    fi
  fi
}

remove_old_surfingtile() {
  pm uninstall "com.surfing.tile" >/dev/null 2>&1 || pm uninstall --user 0 "com.surfing.tile" >/dev/null 2>&1
  OLD_UNINSTALL="$CURRENT_MODULES_DIR/SurfingTile/uninstall.sh"
  [ -f "$OLD_UNINSTALL" ] && sh "$OLD_UNINSTALL"
}

choose_language

if [ ! -d "$BOX_BLL_PATH" ]; then
  choose_temp_root_mode
fi

if [ -d "$BOX_BLL_PATH" ]; then
  for pid in $(pidof inotifyd); do grep -qE "box.inotify|net.inotify|ctr.inotify|box.event|net.event|net.control" "/proc/$pid/cmdline" 2>/dev/null && kill "$pid"; done
  pkill -f "events.monitor daemon" 2>/dev/null
  pkill -f "addr.monitor netlink:addr" 2>/dev/null
  pkill -f "events_monitor daemon" 2>/dev/null
  pkill -f "addr_monitor netlink:addr" 2>/dev/null
  pkill -f "wake.monitor daemon:coloros" 2>/dev/null
  pkill -f "wake_monitor daemon:coloros" 2>/dev/null
  pkill -f "box_monitor events" 2>/dev/null
  pkill -f "box_monitor addr" 2>/dev/null
  pkill -f "box_monitor wake" 2>/dev/null
  pkill -f "box_monitor thaw" 2>/dev/null
  pkill -f "box_guard guard" 2>/dev/null
  sleep 1
fi

sync_version_from_module_prop
    if [ -d "$BOX_BLL_PATH" ]; then
      UPDATE_MODE=true
      print_lang "正在更新模块..." "Updating module..."
      ui_print "↴"

      install_surfingtile_if_needed
      rm -rf "$BIN_PATH"
      mv "$MODPATH/box_bll/bin" "$BIN_PATH"
      chmod 755 "$BIN_PATH/busybox" && init_busybox_toolchain
      rm -f "$BOX_BLL_PATH/scripts/wake.monitor" "$BOX_BLL_PATH/scripts/addr.monitor" "$BOX_BLL_PATH/scripts/events.monitor"
      rm -f "$BOX_BLL_PATH/scripts/box.inotify" "$BOX_BLL_PATH/scripts/net.inotify" "$BOX_BLL_PATH/scripts/ctr.inotify"
      rm -f "$BOX_BLL_PATH/scripts/watchers"
      extract_subscribe_urls

      if pm path "com.github.surfing" >/dev/null 2>&1; then
        CORE_HASH=$(grep '^version=' "$MODPATH/module.prop" | sed 's/.*(//; s/).*//; s/.*-//')
        [ -n "$CORE_HASH" ] && {
          SYNC_DATA=$(settings get global surfing_sync_data 2>/dev/null)
          case "$SYNC_DATA" in
            ""|null) ;;
            *)
              NOW_TS=$(date +%s)
              settings put global surfing_sync_data "$(echo "$SYNC_DATA" | sed "s|^ID=[0-9]*|ID=$NOW_TS|; s|version=[^|]*|version=$CORE_HASH|")"
              ;;
          esac
        }
      fi

      cp "$BOX_BLL_PATH/clash/config.yaml" "$BOX_BLL_PATH/clash/config.yaml.bak"
      cp -f "$MODPATH/box_bll/clash/config.yaml" "$BOX_BLL_PATH/clash/"
      cp -f "$MODPATH/box_bll/clash/config.yaml" "$MODPATH/default_config.yaml"
      
      cp "$BOX_BLL_PATH/scripts/box.config" "$BOX_BLL_PATH/scripts/box.config.bak"
      cp -f "$MODPATH/box_bll/scripts/"* "$BOX_BLL_PATH/scripts/"

      OLD_CONFIG="$BOX_BLL_PATH/scripts/box.config.bak"; NEW_CONFIG="$BOX_BLL_PATH/scripts/box.config"
      [ -f "$OLD_CONFIG" ] && {
        print_lang "正在迁移网络服务控制设置..." "Migrating network service control settings..."
        TMP_CONFIG="${NEW_CONFIG}.tmp"; cp -f "$NEW_CONFIG" "$TMP_CONFIG"
        VARS="bin_name redir_port tproxy_port clash_dns_port mihomo_dns_forward bypass_ike_natt bypass_ike_natt_ports fake_ip_range_v4 fake_ip_range6 tun_device netfilt_logs box_user_group box_path bin_path run_path pid_file intranet intranet6 ipv6 ipv6_disable_exclude proxy_method proxy_mode user_packages_list gid_list ap_list enable_ap_proxy ap_bypass_dns tether_offload ignore_out_list enable_network_service_control bypass_via_iptables enable_cellular_proxy enable_wifi_proxy enable_ssid_filter enable_mac_filter use_wifi_list_mode blacklist_wifi_macs whitelist_wifi_macs blacklist_wifi_ssids whitelist_wifi_ssids"
        for var in $VARS; do
          val=$(grep "^${var}=" "$OLD_CONFIG" | cut -d'=' -f2-)
          [ -n "$val" ] && sed "s@^${var}=.*@${var}=${val}@" "$TMP_CONFIG" > "${TMP_CONFIG}.bak" && mv -f "${TMP_CONFIG}.bak" "$TMP_CONFIG"
        done
        for iface in "swlan+" "softap+"; do
          grep "^ap_list=" "$TMP_CONFIG" | grep -qF "$iface" || sed -i "s@^ap_list=(\(.*\))@ap_list=(\1 \"${iface}\")@" "$TMP_CONFIG"
        done
        mv -f "$TMP_CONFIG" "$NEW_CONFIG"
        print_lang "设置迁移成功." "Settings migrated successfully."
      }

      [ -f "$BOX_BLL_PATH/block.list" ] || echo "com.mobiletools.systemhelper" > "$BOX_BLL_PATH/block.list"

      restore_subscribe_urls

      if choose_hosts_mount_choice; then
        update_hosts_action="mount"
      else
        update_hosts_action="unmount"
      fi
      apply_update_hosts "$update_hosts_action"
      rm -rf "$MODPATH/box_bll"

      choose_to_restore_config
      
      print_lang "更新已完成." "Update completed."
    else
      print_lang "正在安装..." "Installing..."
      ui_print "↴"
      mv "$MODPATH/box_bll" /data/adb/; init_busybox_toolchain; install_surfingtile_apk
      [ -f "$BOX_BLL_PATH/block.list" ] || echo "com.mobiletools.systemhelper" > "$BOX_BLL_PATH/block.list"
      cp -f "$BOX_BLL_PATH/clash/config.yaml" "$MODPATH/default_config.yaml"
      print_lang "模块安装完毕." "Module installation completed."
      
      choose_to_umount_hosts_file
      choose_to_restore_config
    fi

mv -f "$MODPATH/Surfing_service.sh" "$service_dir/"; rm -f "$SURFING_TILE_ZIP"

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm_recursive "$BOX_BLL_PATH" 0 3005 0755 0644
set_perm_recursive "$BOX_BLL_PATH/scripts" 0 3005 0755 0700
set_perm_recursive "$BIN_PATH" 0 0 0755 0755
set_perm_recursive "$BOX_BLL_PATH/clash/etc" 0 0 0755 0644
set_perm "$service_dir/Surfing_service.sh" 0 0 0700

rm -f "$BOX_BLL_PATH/scripts/start" "$BOX_BLL_PATH/scripts/start.sh"
chmod ugo+x "$BOX_BLL_PATH/scripts/"*
ln -sf box_monitor "${BIN_PATH}/box_guard"

if [ "$UPDATE_MODE" = "true" ]; then
  chmod 755 "${BIN_PATH}/box_monitor"
  if [ -x "${BIN_PATH}/busybox" ] && run_in_global_ns "${BIN_PATH}/busybox" true >/dev/null 2>&1; then
    "${BIN_PATH}/busybox" nsenter -t 1 -m "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_monitor" "events" >/dev/null 2>&1 &
    "${BIN_PATH}/busybox" nsenter -t 1 -m "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_monitor" "addr" >/dev/null 2>&1 &
    "${BIN_PATH}/busybox" nsenter -t 1 -m "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_guard" "guard" >/dev/null 2>&1 &
  else
    "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_monitor" "events" >/dev/null 2>&1 &
    "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_monitor" "addr" >/dev/null 2>&1 &
    "${BIN_PATH}/busybox" setsid "${BIN_PATH}/box_guard" "guard" >/dev/null 2>&1 &
  fi
  sleep 1
fi

if [ "$TEMP_ROOT_MODE" = "true" ]; then
  case "$MODPATH" in
    "$SURFING_PATH"|"$SURFING_PATH"/*) ;;
    *)
      /system/bin/rm -rf "$SURFING_PATH"
      /system/bin/mkdir -p "$SURFING_PATH"
      "$BIN_PATH/busybox" cp -a "$MODPATH/." "$SURFING_PATH/"
      /system/bin/rm -f "$SURFING_PATH/customize.sh"
      ;;
  esac
  set_perm_recursive "$SURFING_PATH" 0 0 0755 0644
  print_lang "临时 Root 模式: 正在当前会话启动服务..." "Temporary Root mode: starting service in current session..."
  if [ -x "${BIN_PATH}/busybox" ] && run_in_global_ns "${BIN_PATH}/busybox" true >/dev/null 2>&1; then
    "${BIN_PATH}/busybox" nsenter -t 1 -m "${BIN_PATH}/busybox" setsid /system/bin/sh "$service_dir/Surfing_service.sh" --now >/dev/null 2>&1 &
  else
    "${BIN_PATH}/busybox" setsid /system/bin/sh "$service_dir/Surfing_service.sh" --now >/dev/null 2>&1 &
  fi
  sleep 1
fi

rm -f customize.sh
