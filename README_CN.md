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
    <a href="./README.md">English</a> | <strong>简体中文</strong>
</div>

---

本项目为 Clash丨Mihomo 的 [Magisk](https://github.com/topjohnwu/Magisk) 、 [Kernelsu](https://github.com/tiann/KernelSU) 、 [APatch](https://github.com/bmax121/APatch) 模块。支持 REDIRECT（仅 TCP）、TPROXY（TCP + UDP）透明代理，支持 TUN（TCP + UDP）亦可 REDIRECT（TCP）+ TUN（UDP） 混合模式代理。

基于上游为集成式一体服务、开箱即用   
此适用以下人群：
- 懒癌
- 小白

项目主题及配置仅围绕 [Clash丨Mihomo.Meta](https://github.com/MetaCubeX/Clash.Meta)  

本模块需在 Magisk、KernelSU、APatch 环境进行使用，如果你不知道如何配置所需环境，你可能需要像 ClashForAndroid、v2rayNG、surfboard、SagerNet、AnXray 等应用程序。  

[Windows 用户](https://github.com/GitMetaio/SurfingWin)

# Surfing用户声明及免责

欢迎使用 在使用本项目前，请您仔细阅读并理解以下声明及免责条款。通过使用本项目，即表示您同意接受以下条款和条件。以下简称 **Surfing**

## 免责声明

1. **本项目是一个开源项目，仅供学习和研究之用，不提供任何形式的担保。使用者必须对使用本项目的风险和后果负全部责任。**

2. **本项目仅为简化 Surfing 对 Clash丨Mihomo 服务在 Android Magisk、KernelSU、APatch 环境中的安装和配置提供便利，并不对 Surfing 的功能和性能做出任何保证。如有任何问题或损失，本项目开发者概不负责。**

3. **本项目 Surfing 模块的使用可能会违反您所在地区的法律法规或服务提供商的使用条款。您需要自行承担使用本项目所带来的风险。本项目开发者不对您的行为或使用后果负责。**

4. **本项目开发者不对使用本项目产生的任何直接或间接损失或损害负责，包括但不限于数据丢失、设备损坏、服务中断、个人隐私泄露等。**

## 使用须知

1. **在使用本项目 Surfing 模块前，请确保您已经仔细阅读并理解 Clash丨Mihomo 以及 Magisk、KernelSU、APatch 的使用说明和相关文档，并遵守其规定和条款。**

2. **在使用本项目之前，请先备份您的设备数据和相关设置，以防发生意外情况。本项目开发者不对您的数据丢失或损坏负责。**

3. **请在使用本项目时遵守当地的法律法规，并尊重其他用户的合法权益。禁止使用本项目进行任何违法、滥用或侵权的行为。**

4. **如果您在使用本项目时遇到任何问题或有任何建议，欢迎您向本项目开发者反馈，但开发者对于解决问题和回应反馈没有义务和责任。**

请您在明确理解并接受上述声明及免责条款后，再决定是否使用 Surfing 模块。如果您不同意或无法接受上述条款，请立即停止使用本项目。

## 法律适用

**在使用本项目的过程中，您须遵守您所在地区的法律法规。如有任何争议，应依照当地法律法规进行解释和处理。**

## 安装

- 从 [Release](https://github.com/GitMetaio/Surfing/releases) 页下载模块压缩包，然后通过 Magisk Manager 或 KernelSU Manager 或 APatch 安装
- 各版本变化 [📲日志.log](changelog.md)

## 卸载

 - 从 Magisk Manager 、Kernelsu Manager 、APatch 应用卸载本模块即可 [👉🏻铲屎流程](https://github.com/GitMetaio/Surfing/blob/main/uninstall.sh#L3-L4)

> 通过管理器卸载本模块，会卸载所有相应的服务数据，Web 等 SurfingTile 磁贴应用数据

## Group Telegram

<a href="https://t.me/Surfingbox">
  <img src="./folder/Group.png" alt="Group" width="100">
</a>

## Wiki

<details>
<summary>1. 首次使用</summary>

- 首次安装模块完成后，**请先**于 `/data/adb/box_bll/clash/config.yaml` 添加你的订阅地址，或者通过 SurfingTile App 的配置覆写页填写订阅，注意 SurfingTile 需要 Root 权限
- 安装时可选择临时 Root 模式立即在当前会话启动，标准安装需要手动重启设备一次
- 设备重启后，模块会自动启动内核并重建规则，不需要先打开 APP
- 首次打开 SurfingTile App 时，运行状态可能仍显示停止，点击一次开启即可同步运行状态
- 可能因网络原因不会自动下载完全部 **规则**/**订阅**，请至面板手动刷新一下
- 如遇订阅无法加载请尝试切换配置里面的 **Ua**
- 如上述失败，确保你的网络环境正常

- SurfingTile App：
    - 可通过菜单 → 配置覆写 → 填写订阅或编辑配置
    - 可管理应用过滤、网络过滤、节点、连接、日志和诊断信息

> 如遇面板显示内容异常 / 或内容无法显示  
需通过 Google play 商店更新 com.google.android.webview 组件版本

</details>

#

<details>
<summary>2. 控制运行</summary>

- 可通过 WiFi SSID/MAC 黑白名单和蜂窝/WiFi 开关控制启停，默认关闭，需要在 `box.config` 中设置 `enable_network_service_control="true"` 后启用
- 可通过模块开关进行 关闭/开启 控制运行  
  `操作实时生效无需重启`
- 可向系统状态栏添加模块的控制开关磁贴  
  `如已安装SurfingTile`
- `box_guard` 会在内核异常退出时清理防火墙规则并自动拉起内核，连续异常会暂停自动重启
- 创建 `/data/adb/box_bll/manual` 可禁止自动启停和自动修复

</details>

#

<details>
<summary>3. 路由规则</summary>

- GitHub Actions 自动构建  
  路由规则全系在线订阅，保证规则最新

> 24小时自动更新

</details>

#

<details>
<summary>4. 后续更新</summary>

- 如果你全部使用默认配置，更新将是无感
- 支持在客户端中在线更新模块，更新后建议重启设备，确保新内核和新规则生效
- 更新时配置文件会备份至
   - `config.yaml.bak`
- 更新时会备份旧文件用户配置，至
   - `box.config.bak`
- 更新时会自动提取你的订阅地址并备份，至
   - `proxies/subscribe_urls_backup.txt`
   - 自动提取备份并恢复至新配置中，适用于使用默认配置文件

> Ps：主要跟随上游更新，及下发一些配置

</details>

#

<details>
<summary>5. 使用问题</summary>

### 代理特定应用程序(黑白名单)

- 打开 `/data/adb/box_bll/scripts/box.config`，通过 `proxy_mode` 选择分流方式
  - `blacklist`：列表内的应用绕过代理（默认）
  - `whitelist`：仅列表内的应用进入代理
  - `core`：纯 TUN 模式，不走防火墙黑白名单分流
- `user_packages_list` 用于应用 UID，元素格式为 `用户ID:应用包名`，元素之间用空格隔开，例如 `user_packages_list=("0:com.android.captiveportallogin" "10:com.tencent.mm")`
- `gid_list` 用于 GID 过滤，黑名单模式下绕过，白名单模式下纳入代理
- 可通过 `pm list users` 查看用户 ID，通过 `pm list packages --user <ID>` 查看对应用户下的包名
- 也可在 SurfingTile App 的应用过滤页维护 BOX 黑白名单和 TUN 过滤

> 黑白名单只决定代理流量是否进入 Clash，不豁免模块 DNS 劫持，被绕过的应用仍然使用 Clash DNS  
> 通过 SurfingTile App 保存非空 BOX 黑白名单时，会将 `config.yaml` 的 `enhanced-mode` 切换为 `redir-host`

### TUN 模式
- 默认关闭
- 可在 SurfingTile App 的配置覆写 → 入站模式中选择 `纯 TUN`，或手动开启 `config.yaml` 的 `tun.enable` 并将 `proxy_mode` 设为 `core`
- `proxy_method="MIXED"` 模式为 REDIRECT TCP + TUN UDP
- TUN 应用分流由 `config.yaml` 的 `tun.exclude-package` / `include-package` 或 SurfingTile App 的 TUN 包含/排除控制，与 `box.config` 黑白名单分开
- 修改 TUN 过滤后需要重启模块服务
- `enable_ap_proxy="true"` 时才会启用 TUN 热点转发

> 如特殊需要可自行通过配置开启

### 路由规则
- 为大陆饶行
- 基本能满足大多数日常使用需求

> 在分流规则日益健壮的情况下 黑白名单意义不大

### 面板管理
- Magisk字体模块

> 可能会影响页面字体正常显示

### 局域网共享
- 开启热点让其它设备连接即可
- 默认 `enable_ap_proxy="true"`，热点客户端也走代理
- 关闭 `enable_ap_proxy` 时热点客户端直连，`ap_bypass_dns` 可把发往本机网关的 53 端口转发到指定 DNS
- `tether_offload` 控制热点转发加速，默认关闭，修改后需重启热点
- 面板监听 `0.0.0.0:9090`，其它设备可通过 `http://<手机热点网关IP>:9090/ui` 访问

### Host 文件
- 文件路径：`/data/adb/box_bll/clash/etc/hosts`
- 无需挂载：删除该文件即可，模块会恢复系统默认 hosts
- 重新挂载：在 `/data/adb/box_bll/clash/etc/` 新建 `hosts` 文件，修改后会自动挂载到 `/system/etc/hosts`
- 所有修改均实时生效
- 更新/安装时可通过音量键 上(**挂载**) 下(**卸载**) 选择

> 域名本地 IP 重定向，强制绑定

</details>

#

<details>
<summary>6. SurfingTile</summary>

### 应用要求
> 支持 Android 10+

- 需要持有 **Root** 权限
- 通过 **Clash API** 和模块 Root 脚本共同工作，请检查 API 设置是否正确
  - **路径:** → 主页设置 → 更多设置 → 端口设置

### 主要功能
- 配置覆写、订阅管理和配置文件编辑
- 应用过滤：BOX 黑白名单、TUN 包含/排除、UID 断网
- 网络过滤：WiFi SSID/MAC 和蜂窝/WiFi 开关
- 查看节点、连接、日志、运行状态和诊断信息

### 隐藏彩蛋
> 通过长按首页图标 开启/关闭 **金牌特权**

- 预览

<p align="center">
  <img src="folder/preview/preview-1.png" width="300" alt="SurfingTile 界面 1">
  <img src="folder/preview/preview-2.png" width="300" alt="SurfingTile 界面 2">
  <br>
  <img src="folder/preview/preview-3.png" width="300" alt="SurfingTile 界面 3">
  <img src="folder/preview/preview-4.png" width="300" alt="SurfingTile 界面 4">
</p>

</details>

#

<details>
<summary>7. Shell</summary>

Surfing 的控制分为模块总开关、服务进程、iptables 规则、DNS 劫持与应用过滤、网络事件和 UID 断网

完整说明、状态文件和故障场景见 [操作文档](docs/control-commands.md)

> 下文 `box.*` 命令位于 `/data/adb/box_bll/scripts/`，均需要 Root

### 常用命令

| 需求 | 命令 | 说明 |
|---|---|---|
| 彻底关闭 | `touch /data/adb/modules/Surfing/disable` | 停止内核并完整清理规则 |
| 彻底开启 | `rm -f /data/adb/modules/Surfing/disable` | 启动内核并完整重建规则 |
| 只停内核 | `box.service stop` | 只停止内核，不清理规则 |
| 启动内核 | `box.service start` | 启动内核，不构建规则 |
| 临时暂停代理 | `box.iptables disarm` | 保留常驻链，快速恢复 |
| 恢复代理 | `box.iptables arm` | 只打开门控 |
| 完整重建规则 | `box.iptables enable` | 清理残留后重建并自检 |
| 完整清理规则 | `box.iptables disable` | 清理规则、gate、状态和 conntrack |
| 检查规则 | `box.iptables check` | 完整规则检查 |
| 快速检查 | `box.iptables check-fast` | 检查 phase、gate 和规则结构 |
| 自动修复 | `box.iptables repair` | 检查失败后修复 |
| UID 断网重载 | `box.block reload` | 按 `block.list` 重载断网规则并立即生效 |

> `box.iptables renew` 等价于 `box.iptables enable`
>
> `box_guard` 会在内核异常退出时清理防火墙规则并自动拉起内核，连续异常会暂停自动重启
>
> **注意**：`box.service stop` 只停止内核，不清理规则

</details>

---

<a href="./LICENSE">
    <img alt="License" src="https://img.shields.io/github/license/GitMetaio/Surfing.svg">
</a>

## 致谢

<div align="center">
  <a href="https://github.com/CHIZI-0618">
    <img src="https://github.com/CHIZI-0618.png" width="100" height="100" alt="CHIZI-0618">
    <br>
    <strong>CHIZI-0618</strong>
  </a>
</div>

<div align="center">
  <p> > 感谢为本项目的实现提供了宝贵的基础 < </p>
</div>