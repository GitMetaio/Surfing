<h1 align="center">
  <img src="./folder/logo.svg" alt="logo" width="200">
  <br>Surfing<br>
</h1>

<h3 align="center">Magisk, Kernelsu, APatch</h3>

<div align="center">
    <a href="https://github.com/GitMetaio/Surfing/releases/tag/Prerelease-Alpha">
        <img alt="Android" src="https://img.shields.io/badge/Module Latestsnapshot-F05033.svg?logo=android&logoColor=white">
    </a>
    <a href="https://github.com/GitMetaio/Surfing/releases">
    <img alt="Downloads" src="https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/GitMetaio/Surfing/data/stats.json">
</a>
</div>
<br>
<div align="center">
    <strong>English</strong> | <a href="./README_CN.md">简体中文</a>
</div>

---

This project is a [Magisk](https://github.com/topjohnwu/Magisk), [Kernelsu](https://github.com/tiann/KernelSU), [APatch](https://github.com/bmax121/APatch) module for Clash丨Mihomo. It supports REDIRECT (TCP only), TPROXY (TCP + UDP) transparent proxy, TUN (TCP + UDP), and hybrid mode REDIRECT (TCP) + TUN (UDP) proxy.

Based on upstream integration for one-stop service, ready to use. Suitable for:
- Lazy people
- Beginners

The project's theme and configuration focus on [Clash丨Mihomo.Meta](https://github.com/MetaCubeX/Clash.Meta).

This module needs to be used in a Magisk, KernelSU, APatch environment. If you don't know how to configure the required environment, you might need applications like ClashForAndroid, v2rayNG, surfboard, SagerNet, AnXray.

# Surfing User Declaration and Disclaimer

Welcome to use Surfing. Before using this project, please carefully read and understand the following statements and disclaimers. By using this project, you agree to accept the following terms and conditions. Hereinafter referred to as **Surfing**.

## Disclaimer

1. **This project is an open-source project for learning and research purposes only and does not provide any form of guarantee. Users must bear full responsibility for the risks and consequences of using this project.**

2. **This project is only for the convenience of simplifying the installation and configuration of Surfing for Clash丨Mihomo services in the Android Magisk, KernelSU, APatch environment. It does not make any guarantees about the functionality and performance of Surfing. The developer of this project is not responsible for any problems or losses.**

3. **The use of this projects Surfing module may violate the laws and regulations of your region or the terms of service of service providers. You need to bear the risks of using this project on your own. The developer of this project is not responsible for your actions or the consequences of use.**

4. **The developer of this project is not responsible for any direct or indirect losses or damages resulting from the use of this project, including but not limited to data loss, device damage, service interruption, personal privacy leaks, etc.**

## Instructions for Use

1. **Before using the Surfing module, please make sure you have carefully read and understood the usage instructions and related documents of Clash丨Mihomo, Magisk, KernelSU, and APatch, and comply with their rules and terms.**

2. **Before using this project, back up your device data and related settings to prevent unexpected situations. The developer of this project is not responsible for your data loss or damage.**

3. **Please comply with local laws and regulations and respect the legitimate rights and interests of other users when using this project. It is forbidden to use this project for illegal, abusive, or infringing activities.**

4. **If you encounter any problems or have any suggestions when using this project, you are welcome to provide feedback to the developer of this project, but the developer is not obligated to resolve issues or respond to feedback.**

Please decide whether to use the Surfing module only after clearly understanding and accepting the above statements and disclaimers. If you do not agree or cannot accept the above terms, please stop using this project immediately.

## Applicable Law

**During the use of this project, you must comply with the laws and regulations of your region. In case of any disputes, interpretation and resolution should be carried out in accordance with local laws and regulations.**

## Installation

- Download the module zip file from the [Release](https://github.com/GitMetaio/Surfing/releases) page and install it via Magisk Manager, KernelSU Manager, or APatch.
- Version changes: [📲log](changelog.md)

## Uninstall

- Uninstall this module directly from **Magisk Manager / KernelSU Manager / APatch**  
  [👉🏻 Force Remove Script](https://github.com/GitMetaio/Surfing/blob/main/uninstall.sh#L3-L4)

> Uninstalling this module via the manager will remove all related service data, including Web and SurfingTile tile app data.

## Group Telegram

<a href="https://t.me/Surfingbox">
  <img src="./folder/Group.png" alt="Group" width="100">
</a>

## Wiki

<details>
<summary>1. First Time Use</summary>

- After the module is installed for the first time, **please first** add your subscription URL to `/data/adb/box_bll/clash/config.yaml`, or fill in the subscription on the Config Override page of SurfingTile App. Note that SurfingTile requires Root permission.
- During installation, you can choose Temporary Root mode to start immediately in the current session; standard installation requires a manual reboot.
- After reboot, the module automatically starts the core and rebuilds rules; no need to open the APP first.
- On first opening SurfingTile App, the running status may still show stopped; tap Start once to sync the status.
- Due to network issues, **rules**/**subscriptions** may not be fully downloaded automatically; please manually refresh them from the panel.
- If the subscription fails to load, try switching the **Ua** in the configuration.
- If the issue persists, make sure your network environment is working properly.

- SurfingTile App:
    - Add subscriptions or edit configuration via Menu → Config Override
    - Manage app filters, network filters, nodes, connections, logs and diagnostics

> If the panel content is displayed incorrectly or cannot be displayed,  
please update the `com.google.android.webview` component through the Google Play Store.

</details>

#

<details>
<summary>2. Controlling Operation</summary>

- You can control start/stop via **WiFi SSID/MAC** blacklist/whitelist and cellular/WiFi switches; disabled by default, enable it by setting `enable_network_service_control="true"` in `box.config`.
- You can control service using the module toggle switch  
  `Changes take effect in real time, no reboot required`
- You can add the module's control tile to the system status bar  
  `If SurfingTile is already installed`
- `box_guard` clears firewall rules and automatically restarts the core when it exits abnormally; repeated abnormal exits pause automatic restarts.
- Creating `/data/adb/box_bll/manual` disables automatic start/stop and automatic repair.

</details>

#

<details>
<summary>3. Routing Rules</summary>

- GitHub Actions builds automatically  
  All routing rules use online subscriptions to ensure they are always up-to-date

> Automatically updates every 24 hours

</details>

#

<details>
<summary>4. Future Updates</summary>

- If you are using all default configurations, updates will be seamless.
- Supports online updates from the client; rebooting the device is recommended after updating to ensure the new core and rules take effect.
- During updates, configuration files will be backed up to:
   - `config.yaml.bak`
- User configuration files will be backed up to:
   - `box.config.bak`
- Subscription URLs will be automatically extracted and backed up to:
   - `proxies/subscribe_urls_backup.txt`
   - The backup will be automatically restored into the new configuration, suitable for default configuration usage.

> Ps: Mainly follows upstream updates and pushes some configuration adjustments.

</details>

#

<details>
<summary>5. Usage Issues</summary>

### Proxy Specific Apps (Blacklist / Whitelist)

- Open `/data/adb/box_bll/scripts/box.config` and select the routing mode with `proxy_mode`
  - `blacklist`: apps in the list bypass the proxy (default)
  - `whitelist`: only apps in the list enter the proxy
  - `core`: pure TUN mode, not using firewall blacklist/whitelist routing
- `user_packages_list` is for app UIDs; element format is `UserID:package_name`, separated by spaces, for example `user_packages_list=("0:com.android.captiveportallogin" "10:com.tencent.mm")`
- `gid_list` filters by GID: bypassed in blacklist mode, included in proxy in whitelist mode
- Use `pm list users` to view user IDs and `pm list packages --user <ID>` to view packages under a user
- You can also maintain the BOX blacklist/whitelist and TUN filters on the App Filter page in SurfingTile App

> The blacklist/whitelist only controls whether proxy traffic enters Clash; it does not exempt apps from module DNS hijacking. Bypassed apps still use Clash DNS.  
> When saving a non-empty BOX blacklist/whitelist in SurfingTile App, `enhanced-mode` in `config.yaml` is switched to `redir-host`.

### TUN Mode
- Disabled by default
- Choose `Pure TUN` in SurfingTile App under Config Override → Inbound Mode, or manually enable `tun.enable` in `config.yaml` and set `proxy_mode` to `core`
- `proxy_method="MIXED"` uses REDIRECT TCP + TUN UDP
- TUN app routing is controlled by `tun.exclude-package` / `tun.include-package` in `config.yaml` or the TUN include/exclude settings in SurfingTile App, separate from the `box.config` blacklist/whitelist
- Restart the module service after changing TUN filters
- TUN hotspot forwarding is enabled only when `enable_ap_proxy="true"`

> Can be enabled or disabled manually via configuration if required.

### Routing Rules
- Optimized for Mainland China
- Meets most daily usage requirements

> With increasingly robust routing rules, blacklist/whitelist is becoming less necessary.

### Panel Management
- Magisk font modules

> May affect proper display of panel fonts.

### LAN Sharing
- Enable hotspot to allow other devices to connect
- Default `enable_ap_proxy="true"`; hotspot clients also use the proxy
- When `enable_ap_proxy` is disabled, hotspot clients connect directly; `ap_bypass_dns` can forward port 53 traffic to the phone gateway to a specified DNS
- `tether_offload` controls hotspot forwarding acceleration, disabled by default; restart hotspot after changing
- The panel listens on `0.0.0.0:9090`; other devices can access `http://<phone-hotspot-gateway-IP>:9090/ui`

### Host File
- Path: `/data/adb/box_bll/clash/etc/hosts`
- No need to mount: delete this file and the module restores the system default hosts
- To remount: create a `hosts` file in `/data/adb/box_bll/clash/etc/`; it is automatically mounted to `/system/etc/hosts` after modification
- All changes take effect immediately
- During update/installation, you can use volume keys Up(**Mount**) / Down(**Unmount**) to choose

> Local IP redirection for domains, forced binding

</details>

#

<details>
<summary>6. SurfingTile</summary>

### App Requirements
> Supports Android 10+

- Requires **Root** permission
- Works through the **Clash API** and module Root scripts; make sure the API settings are correct
  - **Path:** → Home Settings → More Settings → Port Settings

### Main Features
- Config Override, subscription management and configuration file editing
- App Filter: BOX blacklist/whitelist, TUN include/exclude, UID blocking
- Network Filter: WiFi SSID/MAC and cellular/WiFi switches
- View nodes, connections, logs, running status and diagnostics

### Hidden Easter Egg
> Long press the home icon to toggle **Gold Privilege**

- Preview

<p align="center">
  <img src="folder/preview/preview-1.png" width="300" alt="SurfingTile screen 1">
  <img src="folder/preview/preview-2.png" width="300" alt="SurfingTile screen 2">
  <br>
  <img src="folder/preview/preview-3.png" width="300" alt="SurfingTile screen 3">
  <img src="folder/preview/preview-4.png" width="300" alt="SurfingTile screen 4">
</p>

</details>

#

<details>
<summary>7. Shell</summary>

Surfing control is split into the module master switch, service process, iptables rules, DNS hijacking and app filtering, network events and UID blocking

Full reference and state files: [Operations documentation (Chinese)](docs/control-commands.md)

> The `box.*` commands live in `/data/adb/box_bll/scripts/` and require Root

### Common commands

| Purpose | Command | Description |
|---|---|---|
| Full stop | `touch /data/adb/modules/Surfing/disable` | Stop the core and clean all rules |
| Full start | `rm -f /data/adb/modules/Surfing/disable` | Start the core and rebuild all rules |
| Stop core | `box.service stop` | Stops the core only, keeps rules |
| Start core | `box.service start` | Starts the core, does not build rules |
| Pause proxy | `box.iptables disarm` | Keeps the chains for fast resume |
| Resume proxy | `box.iptables arm` | Arms the gate only |
| Full rebuild | `box.iptables enable` | Cleans residual rules, rebuilds and self-checks |
| Full cleanup | `box.iptables disable` | Removes rules, gate, state and conntrack |
| Check | `box.iptables check` | Full rule check |
| Fast check | `box.iptables check-fast` | Checks phase, gate, and rule structure |
| Repair | `box.iptables repair` | Repairs after a failed check |
| UID block reload | `box.block reload` | Reloads `block.list` rules and applies immediately |

> `box.iptables renew` is equivalent to `box.iptables enable`
>
> `box_guard` cleans firewall rules and automatically restarts the core when it exits abnormally; repeated abnormal exits pause automatic restarts
>
> **Note**: `box.service stop` only stops the core

</details>

---

<a href="./LICENSE">
    <img alt="License" src="https://img.shields.io/github/license/GitMetaio/Surfing.svg">
</a>

## Acknowledgements

<div align="center">
  <a href="https://github.com/CHIZI-0618">
    <img src="https://github.com/CHIZI-0618.png" width="100" height="100" alt="CHIZI-0618">
    <br>
    <strong>CHIZI-0618</strong>
  </a>
</div>

<div align="center">
  <p> > Thanks for providing valuable foundation for the implementation of this project. < </p>
</div>