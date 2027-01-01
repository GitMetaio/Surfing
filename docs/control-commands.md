# 操作文档

> 适用版本：包含 gate fast path 的 Surfing 开发版
> 命令目录：`/data/adb/box_bll/scripts`
> 最后更新：2026-12-06

本文说明 Surfing 的服务开关、规则控制、网络事件和状态文件

---

## 快速判断

| 我想做什么 | 使用方式 | 是否清理规则 |
|---|---|---|
| 彻底关闭 Surfing | 创建 `disable` 文件 | 是，完整清理 |
| 彻底开启 Surfing | 删除 `disable` 文件 | 否，完整重建 |
| 只停止核心 | `box.service stop` | 否，需再处理规则 |
| 临时暂停代理 | `box.iptables disarm` | 否，保留常驻链 |
| 恢复代理 | `box.iptables arm` | 否，只打开门控 |
| 完整重建规则 | `box.iptables enable` | 先清理再重建 |
| 完整清理规则 | `box.iptables disable` | 是 |
| 检查规则 | `box.iptables check` | 否 |
| 快速结构检查 | `box.iptables check-fast` | 否 |
| 自动修复 | `box.iptables repair` | 失败时可能重建 |

> 下文 `box.service`、`box.iptables`、`box.block` 均指 `/data/adb/box_bll/scripts/` 下的脚本

---

## 1. 模块总开关

### 1.1 关闭

```sh
su -c 'touch /data/adb/modules/Surfing/disable'
```

执行链路：

```text
box.event 收到 n（创建）事件
  -> box.service stop
  -> box.iptables disable
```

结果：

- clash/mihomo 核心停止
- IPv4/IPv6 规则完整清理
- gate 和状态文件清理
- TUN/AP 转发和 DNS 旁路清理
- `check-clean` 通过

### 1.2 开启

```sh
su -c 'rm -f /data/adb/modules/Surfing/disable'
```

执行链路：

```text
box.event 收到 d（删除）事件
  -> box.service start
  -> box.iptables enable
```

结果：

- 核心启动并等待 socket 就绪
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
su -c '/data/adb/box_bll/scripts/box.service start'
su -c '/data/adb/box_bll/scripts/box.service stop'
su -c '/data/adb/box_bll/scripts/box.service restart'
su -c '/data/adb/box_bll/scripts/box.service status'
```

| 命令 | 语义 |
|---|---|
| `start` | 启动核心并等待 socket 就绪，不构建规则 |
| `stop` | 停止核心进程，不清理规则（写入受控停止标记） |
| `restart` | 停止后重新启动核心，启动失败时自动清理防火墙规则 |
| `status` | 输出 PID、UID/GID、内存、CPU、运行时间 |

> **注意**
> `box.service stop` 只停核心，不会自动清理 iptables
> 临时暂停代理配合 `box.iptables disarm`，彻底关闭配合 `box.iptables disable` 或总开关文件
>
> 核心异常退出（非受控停止）由 `box_guard guard` 监听，先执行 `box.iptables disable` 清理残留规则，再自动拉起核心并重建防火墙规则，连续异常退出时会暂停自动重启
> 模块禁用、manual 模式或受控停止时不会自动拉起核心，软重启恢复时也会先清理旧规则再启动核心

---

## 3. 规则控制

### 3.1 生命周期

| 命令 | 语义 |
|---|---|
| `box.iptables enable` | 完整构建规则并 arm，有残留时先清理 |
| `box.iptables disable` | 完整清理规则、gate、状态和 conntrack |
| `box.iptables renew` | 强制执行一次完整 `enable` |
| `box.iptables arm` | 只打开门控，规则保留 |
| `box.iptables disarm` | 只关闭门控，规则保留 |

```sh
su -c '/data/adb/box_bll/scripts/box.iptables enable'
su -c '/data/adb/box_bll/scripts/box.iptables disable'
su -c '/data/adb/box_bll/scripts/box.iptables renew'

su -c '/data/adb/box_bll/scripts/box.iptables arm'
su -c '/data/adb/box_bll/scripts/box.iptables disarm'
```

区别：

```text
enable/disable = 完整构建/完整清理
arm/disarm     = 只切换门控，保留常驻链
```

`arm`、`disarm` 在 gate 元数据缺失时会自动回退完整 `enable` 或 `disable`

### 3.2 自检与修复

| 命令 | 语义 |
|---|---|
| `box.iptables check` | 完整检查链、钩子、TPROXY、标记、DNS、INPUT |
| `box.iptables check-fast` | 检查 phase、gate，并执行完整钩子、ip rule 与路由结构检查 |
| `box.iptables check-clean` | 检查规则是否已经清理干净 |
| `box.iptables repair` | 完整检查失败后修复，带冷却和次数限制 |

```sh
su -c '/data/adb/box_bll/scripts/box.iptables check'
su -c '/data/adb/box_bll/scripts/box.iptables check-fast'
su -c '/data/adb/box_bll/scripts/box.iptables check-clean'
su -c '/data/adb/box_bll/scripts/box.iptables repair'
```

`repair` 不会在以下情况执行：

```text
iptables_disabled 存在
模块 disable 文件存在
manual 文件存在
核心进程不存在
phase 为 building/stopping/stopped
```

### 3.3 动态规则

| 命令 | 语义 |
|---|---|
| `box.iptables sync-local-ips` | 批量重建 `LOCAL_IP_V4/V6` 防回环地址链 |
| `box.iptables ipv6-refresh` | 检查并按当前网络重新应用接口 IPv6 禁用/恢复状态 |

### 3.4 临时旁路

| 命令 | 语义 |
|---|---|
| `box.iptables bypass-present` | 检查旁路规则是否存在 |
| `box.iptables bypass-enable` | 插入 `NET_BYPASS` 临时旁路 |
| `box.iptables bypass-disable` | 移除临时旁路 |

```text
bypass-* 是临时旁路，不是服务总开关
```

当 `bypass_via_iptables=true` 时，SSID/MAC 旁路使用 `bypass-enable/disable`，核心和常驻链保留
当 `bypass_via_iptables=false` 时，旁路会停止核心并调用 `box.iptables disarm`

### 3.5 IPv6 控制和 TUN

| 命令 | 语义 |
|---|---|
| `box.iptables enable_ipv6` | 恢复被禁用的接口 IPv6 |
| `box.iptables disable_ipv6` | 接口级禁用 IPv6（自动排除 IMS PDN 接口） |
| `box.iptables tun_forward_enable` | 开启 TUN 热点/转发规则 |
| `box.iptables tun_forward_disable` | 关闭 TUN 热点/转发规则 |

```text
ipv6="disable" 会禁用 rmnet*/ccmni*/seth*/wwan*/pdp* 及 ap_list 接口的 IPv6
通过 dumpsys connectivity 识别 Capabilities 包含 IMS 的接口并自动排除，保留 VoLTE/VoNR IPv6
ipv6_disable_exclude 可额外排除接口，支持通配符，多个接口用空格分隔，例如：ipv6_disable_exclude=("ccmni1" "ccmni2")
```


---

## 4. 网络事件控制

### 4.1 `net.control`

```sh
su -c '/data/adb/box_bll/scripts/net.control w'
su -c '/data/adb/box_bll/scripts/net.control w force'
```

| 参数 | 语义 |
|---|---|
| `w` | 普通网络/控制事件，2 秒防抖 |
| `w force` | 显式触发，跳过防抖 |

APP 保存网络过滤配置时使用 `net.control w force`

`enable_network_service_control` 控制 SSID/MAC 自动控制：

```text
true  -> 启用
false -> 不执行自动网络控制，恢复状态后退出
```

### 4.2 `net.event`

```sh
su -c '/data/adb/box_bll/scripts/net.event w'
```

职责：

- 处理 `/data/misc/net` 和地址变化事件
- 计算地址指纹
- 地址未变化时跳过 `sync-local-ips`
- 地址变化时批量同步防回环地址
- 执行 `check-fast`，必要时 `repair`

### 4.3 `box.event`

处理来源：

```text
/data/adb/modules/Surfing
/data/adb/box_bll/clash/etc
```

职责：

- `disable` 文件创建/删除 -> 总开关启停
- hosts 变化 -> 重新挂载 hosts

---

## 5. 启动和 APP

### 5.1 开机启动

```text
/data/adb/service.d/Surfing_service.sh
  -> BOX_BOOT=1 /data/adb/box_bll/scripts/box.boot
```

`box.boot` 只允许启动流程调用，存在 `manual` 或 `disable` 时不会启动

### 5.2 APP/磁贴

```text
关闭：touch disable -> 等待 API 下线 -> settings put global surfing 0
开启：rm disable -> 等待 API 上线 -> settings put global surfing 1
```

`settings global surfing` 只是状态标记：

```text
1/on/true   运行中
0/off/false 已停止
```

真正的服务启停触发器仍然是 `disable` 文件

---

## 6. 状态文件

| 路径 | 作用 |
|---|---|
| `/data/adb/modules/Surfing/disable` | 模块总开关 |
| `/data/adb/box_bll/manual` | 禁止自动启停和自动修复 |
| `/dev/.surfing/iptables.phase` | 规则阶段 |
| `/dev/.surfing/iptables.gate` | 当前门控状态 |
| `/dev/.surfing/iptables.gates.4` | IPv4 门控链清单 |
| `/dev/.surfing/iptables.gates.6` | IPv6 门控链清单 |
| `/dev/.surfing/iptables_disabled` | 规则已完整关闭标记 |
| `/dev/.surfing/wifi_bypassed` | 当前处于网络旁路状态 |
| `/dev/.surfing/net.addr.sig` | 本地地址指纹 |
| `/dev/.surfing/ipv6_disabled_ifaces` | 当前被禁用 IPv6 的接口列表 |
| `/dev/.surfing/iptables.repair_cnt` | 连续自动修复次数 |
| `/dev/.surfing/iptables.repair_ts` | 上次自动修复时间 |

内部状态文件不建议手动修改，尤其是：

```text
iptables.phase
iptables.gate
iptables.gates.4
iptables.gates.6
iptables_disabled
```

---

## 7. 常见场景

### 彻底关闭

```sh
su -c 'touch /data/adb/modules/Surfing/disable'
```

### 彻底开启

```sh
su -c 'rm -f /data/adb/modules/Surfing/disable'
```

### 临时暂停代理

```sh
su -c '/data/adb/box_bll/scripts/box.iptables disarm'
```

### 恢复代理

```sh
su -c '/data/adb/box_bll/scripts/box.iptables arm'
```

### 完整重建

```sh
su -c '/data/adb/box_bll/scripts/box.iptables renew'
```

### 检查清理结果

```sh
su -c '/data/adb/box_bll/scripts/box.iptables check-clean'
```

### APP 保存网络过滤

```sh
su -c '/data/adb/box_bll/scripts/net.control w force'
```

---

## 8. 注意事项

1. `box.service stop` 只停核心，不清理规则
2. `arm/disarm` 不是总开关，不清理常驻链
3. `enable` 是完整重建，临时恢复应使用 `arm`
4. `disable` 是完整卸载，临时暂停不要使用
5. `disable` 文件是 APP/磁贴的总开关触发器
6. `manual` 文件会阻止自动控制
7. `settings global surfing` 只是状态标记，不是触发器
8. APP 判断关闭成功主要看 API 下线，规则清理可能仍在后台收尾
9. `box_guard guard` 在核心异常退出时清理防火墙规则并自动拉起核心，连续异常时暂停自动重启
10. `box.recover` 完整恢复流程会先 `box.iptables disable`，核心启动失败时保持规则已清理

---

## 附：`box.block`（UID 断网）

```sh
box.block enable
box.block reload
box.block disable
box.block add <package>
box.block del <package>
box.block list
box.block status
```

`box.block` 控制指定 UID 断网，不是服务总开关
`box.iptables enable` 会顺带启用它，`box.iptables disable` 会清理它
