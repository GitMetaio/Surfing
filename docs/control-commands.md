# Surfing 操作文档

服务开关、规则控制、DNS 劫持、应用过滤、网络事件、启动流程和状态文件说明
> 最后更新 2027-01-02

```text
/data/adb/box_bll/
├── clash/
│   └── config.yaml        # clash 配置
├── scripts/
│   └── box.config         # box 配置
└── bin/
    └── clash              # 代理内核，架构 arm64-v8a，来源 MetaCubeX/mihomo Releases
```

---

## 快速判断

| 我想做什么 | 使用方式 | 是否清理规则 |
|---|---|---|
| 彻底关闭 Surfing | 创建 `disable` 文件 | 是，完整清理 |
| 彻底开启 Surfing | 删除 `disable` 文件 | 否，完整重建 |
| 只停止内核 | `box.service stop` | 否，需再处理规则 |
| 临时暂停代理 | `box.iptables disarm` | 否，保留常驻链 |
| 恢复代理 | `box.iptables arm` | 否，只打开门控 |
| 完整重建规则 | `box.iptables enable` | 先清理再重建 |
| 完整清理规则 | `box.iptables disable` | 是 |
| 检查规则 | `box.iptables check` | 否 |
| 快速结构检查 | `box.iptables check-fast` | 否 |
| 自动修复 | `box.iptables repair` | 失败时可能重建 |
| 调整应用黑白名单 | 应用过滤页或修改 `box.config` | 否，需重启内核和规则 |
| 理解 DNS 劫持与 fake-ip | 查看第 4 节 | 否 |

---

## 1. 模块总开关

### 1.1 关闭

```sh
# 创建 disable 文件，停止内核并完整清理规则
su -c 'touch /data/adb/modules/Surfing/disable'
```

执行链路：

```text
box.event 收到 n（创建）事件
  -> box.service stop
  -> box.iptables disable
```

结果：

- clash/mihomo 内核停止
- IPv4/IPv6 规则完整清理
- gate 和状态文件清理
- TUN/AP 转发和 DNS 旁路清理
- `check-clean` 通过

### 1.2 开启

```sh
# 删除 disable 文件，完整重建规则
su -c 'rm -f /data/adb/modules/Surfing/disable'
```

执行链路：

```text
box.event 收到 d（删除）事件
  -> box.service start
  -> box.iptables enable
```

结果：

- 内核启动并等待 socket 就绪
- 规则完整重建
- gate 默认 arm
- `phase=ready`

### 1.3 注意

`/data/adb/box_bll/manual` 存在时，自动启停会被禁止：

```sh
# 禁止自动控制
su -c 'touch /data/adb/box_bll/manual'

# 恢复自动控制
su -c 'rm -f /data/adb/box_bll/manual'
```

`settings global surfing` 只是 APP/脚本之间的状态标记，不是服务触发器

---

## 2. 服务进程控制

```sh
# 启动内核并等待 socket 就绪，不构建规则
su -c '/data/adb/box_bll/scripts/box.service start'

# 停止内核进程，不清理规则，写入受控停止标记
su -c '/data/adb/box_bll/scripts/box.service stop'

# 重新启动内核，启动失败时自动清理防火墙规则
su -c '/data/adb/box_bll/scripts/box.service restart'

# 输出 PID、UID/GID、内存、CPU、运行时间
su -c '/data/adb/box_bll/scripts/box.service status'
```

注意：

- `box.service stop` 只停内核，不会自动清理 iptables
- 临时暂停代理配合 `box.iptables disarm`，彻底关闭配合 `box.iptables disable` 或总开关文件
- 内核异常退出（非受控停止）由 `box_guard guard` 监听，先执行 `box.iptables disable` 清理残留规则，再自动拉起内核并重建防火墙规则，连续异常退出时会暂停自动重启
- 模块禁用、manual 模式或受控停止时不会自动拉起内核，软重启恢复时也会先清理旧规则再启动内核

---

## 3. 规则控制

### 3.1 生命周期

```sh
# 完整构建规则并 arm，有残留时先清理
su -c '/data/adb/box_bll/scripts/box.iptables enable'

# 完整清理规则、gate、状态和 conntrack
su -c '/data/adb/box_bll/scripts/box.iptables disable'

# 强制执行一次完整 enable
su -c '/data/adb/box_bll/scripts/box.iptables renew'

# 只打开门控，规则保留
su -c '/data/adb/box_bll/scripts/box.iptables arm'

# 只关闭门控，规则保留
su -c '/data/adb/box_bll/scripts/box.iptables disarm'
```

区别：

- `enable/disable`：完整构建和完整清理
- `arm/disarm`：只切换门控，保留常驻链

`arm`、`disarm` 在 gate 元数据缺失时会自动回退完整 `enable` 或 `disable`

### 3.2 自检与修复

```sh
# 完整检查链、钩子、TPROXY、标记、DNS、INPUT
su -c '/data/adb/box_bll/scripts/box.iptables check'

# 检查 phase、gate，并执行完整钩子、ip rule 与路由结构检查
su -c '/data/adb/box_bll/scripts/box.iptables check-fast'

# 检查规则是否已经清理干净
su -c '/data/adb/box_bll/scripts/box.iptables check-clean'

# 完整检查失败后修复，带冷却和次数限制
su -c '/data/adb/box_bll/scripts/box.iptables repair'
```

`repair` 不会在以下情况执行：

- `iptables_disabled` 存在
- 模块 `disable` 文件存在
- `manual` 文件存在
- 内核进程不存在
- phase 为 `building/stopping/stopped`

### 3.3 动态规则

```sh
# 批量重建 LOCAL_IP_V4/V6 防回环地址链
su -c '/data/adb/box_bll/scripts/box.iptables sync-local-ips'

# 检查并按当前网络重新应用接口 IPv6 禁用或恢复状态
su -c '/data/adb/box_bll/scripts/box.iptables ipv6-refresh'
```

### 3.4 临时旁路

```sh
# 检查旁路规则是否存在
su -c '/data/adb/box_bll/scripts/box.iptables bypass-present'

# 插入 NET_BYPASS 临时旁路
su -c '/data/adb/box_bll/scripts/box.iptables bypass-enable'

# 移除临时旁路
su -c '/data/adb/box_bll/scripts/box.iptables bypass-disable'
```

`bypass-*` 是临时旁路，不是服务总开关

当 `bypass_via_iptables=true` 时，SSID/MAC 旁路使用 `bypass-enable/disable`，内核和常驻链保留
当 `bypass_via_iptables=false` 时，旁路会停止内核并调用 `box.iptables disarm`

### 3.5 IPv6 控制

```sh
# 恢复被禁用的接口 IPv6
su -c '/data/adb/box_bll/scripts/box.iptables enable_ipv6'

# 接口级禁用 IPv6，自动排除 IMS PDN 接口
su -c '/data/adb/box_bll/scripts/box.iptables disable_ipv6'
```

`ipv6="disable"` 的行为：

- 禁用 `rmnet*`、`ccmni*`、`seth*`、`wwan*`、`pdp*` 及 `ap_list` 接口的 IPv6
- 通过 `dumpsys connectivity` 识别 Capabilities 包含 IMS 的接口并自动排除，保留 VoLTE/VoNR IPv6
- `ipv6_disable_exclude` 可额外排除接口，支持通配符，多个接口用空格分隔

```sh
# ipv6_disable_exclude 示例
ipv6_disable_exclude=("ccmni1" "ccmni2")
```

### 3.6 TUN 转发

```sh
# 开启 TUN 热点和网卡转发规则
su -c '/data/adb/box_bll/scripts/box.iptables tun_forward_enable'

# 关闭 TUN 热点和网卡转发规则
su -c '/data/adb/box_bll/scripts/box.iptables tun_forward_disable'
```

`tun_forward_enable` 的行为：

- 用于 `proxy_mode="core"` 或 `proxy_method="MIXED"` 场景
- 等待 TUN 设备就绪后开启 IPv4 转发并设置 `rp_filter`
- 添加 TUN 设备的 ip rule 和 FORWARD 放行规则
- `enable_ap_proxy="false"` 时不开启热点转发，并绕过 TUN 热点共享

---

## 4. DNS 劫持与应用过滤

### 4.1 模块 DNS 劫持范围

默认配置：

```sh
# DNS 劫持目标端口
clash_dns_port="1053"

# mihomo 是否启用模块 DNS 转发
mihomo_dns_forward="true"

# IPv4 fake-ip 地址范围
fake_ip_range_v4="198.18.0.0/16"

# IPv6 fake-ip 地址范围
fake_ip_range6="fdfe:dcba:9876::/64"
```

默认 Clash DNS 监听：

```yaml
# Clash DNS 监听地址
dns:
  listen: 0.0.0.0:1053
```

行为范围：

| 场景 | 规则链或配置 | 劫持对象 | 条件 |
|---|---|---|---|
| 本机应用 | `CLASH_DNS_LOCAL` | 本机生成的 UDP/53 | TPROXY、REDIRECT、MIXED |
| 热点客户端 | `CLASH_DNS_EXTERNAL` | 热点接口进入的 UDP/53 | TPROXY、REDIRECT、MIXED，且 `enable_ap_proxy="true"` |
| TUN 模式 | Clash TUN `dns-hijack` | 默认包含 `any:53` 和 `tcp://any:53` | `proxy_mode="core"` |
| 内核自身查询 | 无 | 不劫持 | `box_user` 和 `box_group` 自身豁免 |

关键限制：

- 模块防火墙只劫持 UDP/53
- TCP/53、DoT 853、DoH HTTPS 443 不经过模块 DNS 劫持链
- `bin_name="clash"` 默认安装模块 DNS 劫持链
- `bin_name="mihomo"` 需要 `mihomo_dns_forward="true"` 才安装模块 DNS 劫持链
- `ipv6="disable"` 时不安装 IPv6 DNS 劫持链
- `proxy_mode="core"` 的 TUN 分支不安装 `CLASH_DNS_EXTERNAL` 和 `CLASH_DNS_LOCAL`，DNS 由 Clash TUN 的 `dns-hijack` 处理
- `enable_ap_proxy="false"` 时热点接口不进入 Clash DNS
- `enable_ap_proxy="false"` 时 `ap_dns_bypass_enable` 会把热点客户端访问私网地址的 UDP/TCP 53 转发到 `ap_bypass_dns`，默认是 `223.5.5.5`
- `enable_ap_proxy="false"` 且开启 IPv6 时，热点接口的 IPv6 53 端口会被拒绝或丢弃

### 4.2 黑白名单的含义

由 `box.config` 控制：

```sh
# 代理模式
proxy_mode="blacklist"

# 应用列表
user_packages_list=("0:com.example.app" "999:com.example.dual")

# GID 列表
gid_list=()
```

`proxy_mode` 取值：

| `proxy_mode` | 含义 |
|---|---|
| `blacklist` | 列表内的应用绕过代理 |
| `whitelist` | 仅列表内的应用进入代理 |
| `core` | 使用 TUN 模式，不走防火墙黑白名单分流 |

列表元素格式：

```text
# 列表元素格式
用户ID:应用包名
```

例子：

```sh
# 黑名单或白名单列表示例
user_packages_list=("0:com.android.captiveportallogin" "10:com.tencent.mm")
```

### 4.3 黑白名单与 DNS 劫持的关系

需要特别注意：

- `CLASH_DNS_LOCAL` 只跳过代理内核自身的 UID/GID
- `CLASH_DNS_LOCAL` 不按 `user_packages_list` 或 `gid_list` 放行
- `CLASH_DNS_EXTERNAL` 不按热点客户端或设备做应用级过滤

因此：

- 黑名单中被绕过的应用，其 UDP/53 查询仍然会被 DNS 劫持到 Clash DNS
- 白名单中未被选中的应用，其 UDP/53 查询仍然会被 DNS 劫持到 Clash DNS
- `gid_list` 中被绕过或仅被纳入代理的应用，DNS 行为同样不随 `gid_list` 改变
- `ignore_out_list` 只处理代理流量接口豁免，不会放行 UDP/53
- 热点客户端的 DNS 由 `enable_ap_proxy` 和 `ap_bypass_dns` 控制

结论：

黑白名单只决定代理流量是否进入 Clash，并不决定应用是否使用 Clash DNS

### 4.4 fake-ip 与 redir-host

Clash 配置中的 `enhanced-mode`：

| `enhanced-mode` | APP 显示 | DNS 返回结果 |
|---|---|---|
| `fake-ip` | 增强模式 | 返回 `198.18.0.0/16` 或 `fdfe:dcba:9876::/64` 内的假地址 |
| `redir-host` | 经典模式 | 返回解析后的真实 IP |

在黑白名单场景下：

```text
应用被绕过代理
  -> 应用流量直接连接
  -> 但 DNS 已被模块劫持到 Clash
  -> fake-ip 返回 198.18.x.x 假地址
  -> 应用直接连接假地址，无法访问目标
```

因此：

- `fake-ip` 适合流量全部进入 Clash 的全局代理场景
- `redir-host` 更适合存在应用旁路、黑白名单或 TUN 排除的场景

使用 `redir-host` 仍然会保留模块 DNS 劫持，只是 Clash 返回真实 IP
被绕过应用可以拿着真实 IP 直连，但 DNS 解析仍然由 Clash 配置控制
代价是无法使用 `fake-ip-filter` 的假地址过滤机制，部分场景下 DNS 延迟和分流行为会与 `fake-ip` 不同

### 4.5 APP 应用过滤与 DNS 模式切换

APP 应用过滤页包含三类功能：

| 页面 | 作用 | 修改位置 | 是否修改 DNS 模式 |
|---|---|---|---|
| BOX 黑白名单 | 决定哪些应用走防火墙代理 | `box.config` | 非空选择会切换为 `redir-host` |
| TUN 包含/排除 | 决定哪些应用被 TUN 网卡接管 | `config.yaml` 的 `tun` | 否 |
| UID 断网 | 让指定 UID 无法联网 | `/data/adb/box_bll/block.list` | 否 |

#### 4.5.1 BOX 黑白名单

保存非空有效选择时，APP 会执行以下动作：

- 写入 `box.config` 的 `proxy_mode`
- 写入 `box.config` 的 `user_packages_list`
- 将 `config.yaml` 的 `enhanced-mode` 切换为 `redir-host`
- 在配置覆写页同步显示经典模式

如果保存前 DNS 模式不是 `redir-host`，APP 会记住原来的 DNS 模式，便于清空选择时恢复

白名单模式的处理细节：

- APP 会自动把自己加入 `user_packages_list`
- 计算是否有有效选择时会忽略 APP 自己
- 只选择了 APP 自己时，按空选择处理

清空有效选择时，APP 会执行以下动作：

- 尝试恢复切换前的 DNS 模式
  - 能读取到已记录的原模式时，恢复 `config.yaml` 的 `enhanced-mode`
  - 同步更新配置覆写页的 DNS 模式显示
  - 没有可恢复的记录时，保持当前 `enhanced-mode` 不变

注意：

- APP 只修改 `config.yaml` 中的 `enhanced-mode`
- `nameserver`、`nameserver-policy`、`fake-ip-filter` 不会被应用过滤修改
- 保存 BOX 或 TUN 过滤后 APP 提示“需重启模块服务”，不会自动重启内核和规则
- 让 `box.config` 和 `config.yaml` 生效需要重启模块服务或重新构建规则

#### 4.5.2 TUN 包含/排除

保存时：

- 写入 `config.yaml` 的 `tun.exclude-package` 或 `tun.include-package`
- 不修改 `enhanced-mode`
- 需要重启模块服务

在 TUN 模式下，DNS 由 Clash TUN 的 `dns-hijack` 处理，防火墙的 UID 黑白名单不负责 TUN 内部的 DNS 分流

#### 4.5.3 UID 断网

保存时：

- 写入 `/data/adb/box_bll/block.list`
- 执行 `box.block reload`
- 立即生效
- 不修改 `proxy_mode` 和 `enhanced-mode`

### 4.6 排查与验证

```sh
# 查看当前代理模式和黑白名单
su -c 'grep -E "^(proxy_mode|user_packages_list|gid_list)=" /data/adb/box_bll/scripts/box.config'

# 查看 Clash DNS 监听和 enhanced-mode
su -c 'grep -E "enhanced-mode|listen" /data/adb/box_bll/clash/config.yaml'

# 完整检查防火墙规则
su -c '/data/adb/box_bll/scripts/box.iptables check'

# 快速检查防火墙规则
su -c '/data/adb/box_bll/scripts/box.iptables check-fast'
```

常见现象：

| 现象 | 原因 | 处理 |
|---|---|---|
| 被绕过代理的应用无法联网 | `fake-ip` 返回假地址，应用直接连接假地址 | 使用 APP 应用过滤自动切换或手动改为 `redir-host` |
| 被绕过代理的应用仍然使用 Clash DNS | 模块 DNS 链不按黑白名单放行 | 属于当前设计，必要时调整 DNS 配置或使用 DoH/DoT |
| 热点客户端没有可用 DNS | `enable_ap_proxy="false"` 且 `ap_bypass_dns` 不可用 | 设置有效的 `ap_bypass_dns` |
| mihomo 没有 DNS 劫持 | `mihomo_dns_forward="false"` | 改为 `true` 后重启规则 |
| IPv6 没有 DNS 劫持 | `ipv6="disable"` | 启用 IPv6 后重启规则 |
| 清空应用过滤后 DNS 模式没有恢复 | APP 没有可恢复的切换前模式记录 | 在配置覆写页手动选择 DNS 模式 |

---

## 5. 网络事件控制

### 5.1 `net.control`

```sh
# 普通网络或控制事件，2 秒防抖
su -c '/data/adb/box_bll/scripts/net.control w'

# 显式触发，跳过防抖
su -c '/data/adb/box_bll/scripts/net.control w force'
```

APP 保存网络过滤配置时使用 `net.control w force`

`enable_network_service_control` 控制 SSID/MAC 自动控制：

- `true`：启用自动网络控制
- `false`：不执行自动网络控制，恢复状态后退出

### 5.2 `net.event`

```sh
# 触发网络事件处理
su -c '/data/adb/box_bll/scripts/net.event w'
```

职责：

- 处理 `/data/misc/net` 和地址变化事件
- 计算地址指纹
- 地址未变化时跳过 `sync-local-ips`
- 地址变化时批量同步防回环地址
- 执行 `check-fast`，必要时 `repair`

### 5.3 `box.event`

处理来源：

```text
/data/adb/modules/Surfing          # 模块目录事件
/data/adb/box_bll/clash/etc        # hosts 目录事件
```

职责：

- `disable` 文件创建或删除 -> 总开关启停
- hosts 变化 -> 重新挂载 hosts

### 5.4 监控进程

```sh
# 启动全部监控进程
su -c '/data/adb/box_bll/scripts/box.watchers start'

# 停止全部监控进程
su -c '/data/adb/box_bll/scripts/box.watchers stop'

# 重启全部监控进程
su -c '/data/adb/box_bll/scripts/box.watchers restart'

# 查看监控进程状态
su -c '/data/adb/box_bll/scripts/box.watchers status'
```

职责：

| 进程 | 作用 |
|---|---|
| `box_monitor events` | 监听模块目录、hosts 目录、`/data/misc/net`、`/data/misc/net/rt_tables` 事件；`/data/misc/net` 变更由内置原生 C 同步引擎直接执行（不拉起 `/system/bin/sh`），未开启 `enable_network_service_control` 且无旁路残留时跳过 `net.control`，仅在 `disable`/`hosts` 变动或守护缺失时触发 `box.event`，并监听 `system_server` 和 `netd` 退出以触发 `box.recover` |
| `box_monitor addr` | 监听 netlink 地址变化，防抖后由内置原生 C 同步引擎直接完成地址签名、防回环 `iptables-restore`/`iptables` 同步、HTTP `DELETE /connections`、`ipv6-refresh` 与 `check-fast`（正常切网零 Shell 拉起）；仅在规则损坏需 `repair` 或启用 `enable_network_service_control` 时才调用脚本 |
| `box_monitor net-sync` | 手动触发一次原生 C 切网同步（支持 `--force` 参数跳过 2 秒节流） |
| `box_guard guard` | 监听内核异常退出，清理残留规则并自动拉起内核，连续异常时暂停自动重启 |

`system_server` 退出触发 `box.recover full`，`netd` 退出触发 `box.recover netd`

`box.watchers status` 只显示 `[running]` 或 `[stopped]` 和 PID，不修改进程状态

`box.event` 被触发时会检查并重建缺失的监控进程

`box_monitor thaw` 不在 `box.watchers` 列表中：

- 仅 ColorOS / Oplus 系且存在 `/sys/fs/cgroup/apps` 时启动
- 由 `box.service start` 启动，由 `box.service stop` 停止
- 监听 `/proc/net/tcp`、`/proc/net/tcp6`、`/proc/net/udp`、`/proc/net/udp6` 接收队列，发现冻结 UID 有排队数据时解冻对应 cgroup

---

## 6. box.block

```sh
# 启用断网规则
su -c '/data/adb/box_bll/scripts/box.block enable'

# 重新加载 block.list
su -c '/data/adb/box_bll/scripts/box.block reload'

# 关闭断网规则
su -c '/data/adb/box_bll/scripts/box.block disable'

# 添加断网应用
su -c '/data/adb/box_bll/scripts/box.block add <package>'

# 移除断网应用
su -c '/data/adb/box_bll/scripts/box.block del <package>'

# 查看断网列表和解析结果
su -c '/data/adb/box_bll/scripts/box.block list'

# 查看当前断网规则
su -c '/data/adb/box_bll/scripts/box.block status'
```

职责：

- 按 `block.list` 中的应用 UID 阻断 IPv4 和 IPv6 联网
- 应用过滤页修改 UID 断网列表后保存即生效
- 独立于代理模式，不修改 `proxy_mode` 和 DNS 模式
- `box.iptables enable` 会顺带启用，`box.iptables disable` 会清理

---

## 7. 启动和 APP

### 7.1 开机启动

```text
# 开机服务脚本
/data/adb/service.d/Surfing_service.sh

# 启动流程
BOX_BOOT=1 /data/adb/box_bll/scripts/box.boot
```

`box.boot` 只允许启动流程调用，存在 `manual` 或 `disable` 时不会启动

### 7.2 APP/磁贴

```text
# 关闭流程
touch disable -> 等待 API 下线 -> settings put global surfing 0

# 开启流程
rm disable -> 等待 API 上线 -> settings put global surfing 1
```

`settings global surfing` 只是状态标记：

- `1/on/true`：运行中
- `0/off/false`：已停止

真正的服务启停触发器仍然是 `disable` 文件

---

## 8. 状态文件

```text
/data/adb/modules/Surfing/disable          # 模块总开关
/data/adb/box_bll/manual                   # 禁止自动启停和自动修复
/dev/.surfing/iptables.phase               # 规则阶段
/dev/.surfing/iptables.gate                # 当前门控状态
/dev/.surfing/iptables.gates.4             # IPv4 门控链清单
/dev/.surfing/iptables.gates.6             # IPv6 门控链清单
/dev/.surfing/iptables_disabled            # 规则已完整关闭标记
/dev/.surfing/wifi_bypassed                # 当前处于网络旁路状态
/dev/.surfing/net.addr.sig                 # 本地地址指纹
/dev/.surfing/ipv6_disabled_ifaces         # 当前被禁用 IPv6 的接口列表
/dev/.surfing/iptables.repair_cnt          # 连续自动修复次数
/dev/.surfing/iptables.repair_ts           # 上次自动修复时间
```

> 以上内部状态文件不建议手动修改

---

## 9. 常见场景

### 9.1 彻底关闭

```sh
# 创建 disable 文件，完整清理规则
su -c 'touch /data/adb/modules/Surfing/disable'
```

### 9.2 彻底开启

```sh
# 删除 disable 文件，完整重建规则
su -c 'rm -f /data/adb/modules/Surfing/disable'
```

### 9.3 临时暂停代理

```sh
# 关闭门控，保留常驻规则链
su -c '/data/adb/box_bll/scripts/box.iptables disarm'
```

### 9.4 恢复代理

```sh
# 打开门控，不重建规则
su -c '/data/adb/box_bll/scripts/box.iptables arm'
```

### 9.5 完整重建

```sh
# 执行完整重建
su -c '/data/adb/box_bll/scripts/box.iptables renew'
```

### 9.6 检查清理结果

```sh
# 检查规则是否清理干净
su -c '/data/adb/box_bll/scripts/box.iptables check-clean'
```

### 9.7 APP 保存网络过滤

```sh
# 跳过防抖，立即重新评估网络规则
su -c '/data/adb/box_bll/scripts/net.control w force'
```

### 9.8 应用黑白名单切换 DNS 模式

- BOX 非空选择：APP 将 `config.yaml` 的 `enhanced-mode` 改为 `redir-host`
- 清空 BOX 选择：APP 尝试恢复切换前的 DNS 模式

---

## 10. 注意事项

### 10.1 服务控制

- `box.service stop` 只停内核，不清理规则
- `arm/disarm` 不是总开关，不清理常驻链
- `enable` 是完整重建，临时恢复应使用 `arm`
- `disable` 是完整卸载，临时暂停不要使用
- `disable` 文件是 APP/磁贴的总开关触发器
- `manual` 文件会阻止自动控制
- `settings global surfing` 只是状态标记，不是触发器
- APP 判断关闭成功主要看 API 下线，规则清理可能仍在后台收尾

### 10.2 自动恢复

- `box_guard guard` 在内核异常退出时清理防火墙规则并自动拉起内核，连续异常时暂停自动重启
- `box.recover` 完整恢复流程会先 `box.iptables disable`，内核启动失败时保持规则已清理

### 10.3 DNS 与应用过滤

- 黑白名单不会豁免 UDP/53 DNS 劫持，只决定代理流量是否进入 Clash
- APP 保存非空 BOX 黑白名单时会将 `enhanced-mode` 切换为 `redir-host`
- 清空 BOX 选择后 APP 会尝试恢复切换前的 DNS 模式
- 模块防火墙 DNS 劫持链只处理 UDP/53，TCP/53、DoT、DoH 不受 DNS 劫持链控制
- TUN 模式下的 DNS 由 Clash TUN 的 `dns-hijack` 处理，不由防火墙 DNS 链处理
