#ifndef BOX_MONITOR_NET_SYNC_H
#define BOX_MONITOR_NET_SYNC_H

void box_escape_app_cgroup(void);

/*
 * Run the native network sync pipeline (equivalent to net.event + box.iptables
 * sync-local-ips / ipv6-refresh / check-fast) without spawning /system/bin/sh
 * on the normal runtime path. Only invokes box.iptables repair on actual rule
 * corruption or non-ready phase.
 */
int box_net_sync_run(const char *scripts_dir, int force_rules_add);

/*
 * Fast-path check before spawning net.control.
 * Returns 1 if enable_network_service_control="true" or residual bypass state
 * (wifi_bypassed marker or NET_BYPASS chain) needs cleanup; 0 when net.control
 * would be a no-op.
 */
int box_net_control_needed(const char *scripts_dir);

/*
 * Returns 1 if companion native watchers (box_monitor addr and box_guard guard)
 * are currently alive, allowing events.c to skip spawning box.event for
 * unrelated file touches in the module or hosts directories.
 */
int box_watchers_alive(const char *scripts_dir);

/*
 * Standalone CLI entry: `box_monitor net-sync [--force]`.
 */
int box_net_sync_main(int argc, char **argv);

#endif
