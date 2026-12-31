# Ath10kMac

[中文](#中文) | [English](#english)

## 中文

### QCA9377 性能、稳定性与安全审计计划

本轮审计的完整中文问题清单、源码定位、修复子任务和验收测试见 [ATH10K-QCA9377-完整问题清单与实施计划.md](ATH10K-QCA9377-完整问题清单与实施计划.md)。英文工作流摘要见 [ATH10K-QCA9377-PERFORMANCE-PLAN.md](ATH10K-QCA9377-PERFORMANCE-PLAN.md)。计划文档会记录实施状态。当前 P0-01 已加入默认禁用 Target Idle Sleep 的临时稳定性保护；P0-02 已完成（reserve pool、故障分级表、包级丢弃、受控重建预算）；P0-03 已默认启用栈保护并完成单机加载验证，但最低内核 11.0 仍只有源码级证据。P0 整体仍未完成，详情见中文主清单。

### 概述

高通Atheros QCA9377和QCA6174无线适配器的实验性本地macOS内核扩展（KEXT）。

Ath10kMac是一个实验性的macOS内核扩展（kext），面向 Intel x86_64 Mac 与黑苹果（Hackintosh）系统上的 Qualcomm Atheros Wi-Fi 网卡。它是 [jonasw8/Ath10kMac](https://github.com/jonasw8/Ath10kMac) 的社区分支。通过专用驱动程序和配套连接应用程序将不受支持的Qualcomm Atheros无线硬件引入macOS。

本分支在三星 NP800G5M-X06CN设备上对QCA9377网卡进行了充分的测试。构建成功只代表代码编译通过，并不证明 Wi-Fi 在其它网卡版本、笔记本、macOS 版本或路由器上可用。

### 构建输出

`make` / `./scripts/build-kext.sh` / `make app` 会生成本地构建输出（Intel x86_64，不提交到仓库）：

- **Kext**: `build/out/Ath10kMac.kext`
- **Release kext**: `build/release/Ath10kMac.kext`
- **Debug kext**: `build/debug/Ath10kMac.kext`
- **App**: `build/Ath10k Connectivity.app`

这些路径是本地构建结果，不是 GitHub 发行包。驱动仍属实验性，首次测试请先使用可恢复的 USB EFI，不要直接替换正在使用的内置 EFI。

### 本分支的改动

- 新增 QCA9377 subsystem **144d:4133**（三星 NP800G5M-X06CN）支持，并把固件准备改为构建期自动枚举 `board-2.bin` 的精确 API2 条目：QCA6174 hw3.2 65 个 key / 27 份唯一 payload，QCA9377 hw1.1 37 个 key / 7 份唯一 payload，共生成 102 个 profile、34 份唯一 board。目标机器报告 `hw1.1`，选择 `board-api2-exact`，可以扫描网络、连接 WPA2（包括 AES/TKIP 混合组播密钥的 AP）、获取 DHCP 并通过双向流量测试。
- 修复了主信道高于 14 的 AP 在 beacon 中携带 DS Parameter Set 时 5 GHz 网络无法被发现的问题。旧解析器会把整个 beacon 判为格式错误，导致受影响的 5 GHz 网络即使扫描访问了对应信道也从不出现。
- 新增启动时的快速首次扫描。驱动现在以 200 ms 驻留时间扫描最多 22 个可连接的非 DFS 信道（实际数量由监管策略决定，约 4–5 秒），而不是逐个扫描物理计划中的 38 个信道、每个 500 ms（约 19 秒）。手动 Scan 覆盖监管允许的全部信道（物理计划最多 38 个，包括 DFS）。配套应用也会复用驱动已完成的首次扫描，而不是立刻再发起一次完整扫描。
- 扩展了 WPA2-Personal 安全路径，支持 AES/CCMP pairwise 加密，组密钥可以是 AES/CCMP 或 TKIP。这使得已测试的混合 WPA2 配置可用：该 AP 同时宣告 TKIP 与 CCMP pairwise 套件，并使用 TKIP 组密钥。TKIP pairwise 加密仍不受支持。
- 修复了硬件卸载场景下 TKIP 组密钥的安装：RSN 密钥描述符中的两个 Michael MIC 密钥现在按固件期望的顺序交换，与 wpa_supplicant 一致。若不做这个交换，组播帧（DHCP 响应与 ARP）会 MIC 校验失败，应用可能显示 WPA2 已连接，但接口始终拿不到地址。
- 新增并扩展了针对 QCA9377 识别、WPA2 安全套件解析、密钥安装/更新处理和安全诊断的回归测试。
- 修复了 CE ring 的 DMA 映射：现在会遍历所有 `IODMACommand` 段，只有在这些段在网卡 32 位 DMA 地址范围内连续覆盖完整缓冲区时才接受该 ring。还新增了 ring 分配失败的诊断信息。这解决了测试系统恢复过程中观察到的 64 KiB ring 只得到 4 KiB 段结果的问题。
- 修复了无 IOMMU 机器上 HTT RX 初始化被 2 MiB 连续 DMA 分配卡死的问题：接收池改为 32 个 64 KiB 分块分配，常规分配失败时回退到 4 GiB 以下的物理地址，stage 4 失败会在运行时内重试 5 次再决定是否停止；新增 `Ath10kHTTRxAllocation*` 属性用于定位具体失败的 buffer、分块、IOKit 状态和物理地址。
- 改进了 Ath10k Connectivity 配套应用：菜单栏连接状态、带动画的连接中指示、成功连接后自动保存 Keychain 密码、已保存网络直连、初始化完成后自动重连首选已保存网络、登录时启动，以及一份不包含 Wi-Fi 密码的可复制 AP 安全报告。
- Ath10k Connectivity 界面支持英文和简体中文，并根据 macOS 系统语言自动选择；WPA2 握手错误和常见驱动错误也会显示为对应语言。
- 完善了 App 的密码管理：移除“使用 Keychain 中保存的密码”复选框；连接成功后自动保存密码，点击已保存网络时在内部自动读取并连接，密码不会回填到输入框；手动输入的新密码优先并于连接成功后更新 Keychain；口令在使用、待保存和切换路径中只保存在可擦除缓冲区并及时清零；扫描国家码改由驱动监管配置决定，不再从 `NSLocale` 推断；退出应用时直接清理并退出，不弹出确认框。

### 其他 QCA9377 板卡

`Info.plist` 的 `IOPCIMatch` 只按两个 PCI vendor/device 组合附着：QCA9377 `168c:0042`、QCA6174 `168c:003e`；它不是按 subsystem 匹配。subsystem 和芯片版本由 `selectProfile` 在驱动启动后精确匹配。生成器在**构建期**枚举 `board-2.bin` 中所有精确 base API2 key 并编译进 kext；运行时只查表，**不会解析 `board-2.bin`，也不会读取外部固件文件**。

- **subsystem 已在 37 个 QCA9377 key 中，且芯片版本/固件 target 匹配**：同一份构建产物即可使用，不需要为每块板卡单独构建；只有新增 key 后才需要重新构建。
- **subsystem 不在其中**：把经验证的 board data 加入 `QCA9377/hw1.0/board-2.bin`（或新的源容器），更新 `CHIPS` 中的 `board_container_sha256`，再重新构建。
- **chip revision 或 firmware target 不同**：在 `CHIPS` 中增加芯片配置，在 `Ath10kHw.hpp` 中增加硬件候选，并提供经验证的 firmware/OTP payload。
- 新增 board 只代表 payload 可用；在声称支持前，仍需在真实硬件上验证启动、扫描和连接。

一次构建会打包当前 `board-2.bin` 中所有匹配的 key，因此同一个 kext 可以覆盖多块板卡；运行时不会按板卡重新读取 `board-2.bin`。

如果修改生成器或 profile 匹配逻辑，应在 `tests/test_payload.py` 或 `tests/test_qca9377_flow.cpp` 中补充覆盖。

`variant=` 条目暂不纳入；未匹配的 subsystem 返回 `unavailable`，不会回退到 `board.bin` 或其它板卡的校准数据。

#### 社区其他对 QCA9377 板卡的支持

- [戴尔 Inspiron 15-3567](https://github.com/thekunalthakur/Ath10kMac)

### 硬件与软件验证

本分支仅在以下硬件组合上完成实际验证；其它已枚举 board 只表示 payload 可用，不代表已经过硬件验证。

| 项目 | 已验证信息 |
| --- | --- |
| 笔记本 | Samsung NP800G5M-X06CN |
| Wi-Fi 芯片 | Qualcomm Atheros QCA9377 |
| PCI 功能 | `03:00.0` |
| PCI vendor/device | `168c:0042` |
| PCI subsystem | `144d:4133` |
| ACPI 路径 | `PciRoot(0x0)/Pci(0x1D,0x4)/Pci(0x0,0x0)` |
| 芯片版本 | `1`（hw1.1） |
| 固件目录 | `QCA9377/hw1.0`（profile `QCA9377/hw1.1`） |
| 固件版本 | `WLAN.TF.2.1-00021-QCARMSWP-1` |
| 测试时 kext 版本 | `1.0.0` |
| 测试系统 | macOS Sequoia 15.7.5（build 24G624） |
| 验证范围 | 2.4/5 GHz 扫描、WPA2-Personal、DHCP、双向流量 |

精确 board 选择：

```text
key:       bus=pci,vendor=168c,device=0042,subsystem-vendor=144d,subsystem-device=4133
selection: board-api2-exact
sha256:    cb4aa4796ed742722925d82eab92a85d9c400dda05e6f878b492264454b1b81d
```

在该配置下，网络扫描、连接和互联网流量已在 2.4 GHz 与 5 GHz 网络上确认；一个使用 CCMP/AES pairwise 和 TKIP 组加密的 WPA2-Personal 混合加密网络成功连接。

未验证配置：QCA6174 hw3.2 + subsystem `1028:0310`、QCA9377 hw1.1 + subsystem `1028:1810` 等其它 board 条目只有 payload 和代码路径，尚未在本分支完成硬件验证。

### 驱动与应用的工作方式

Ath10kMac 负责网卡与 Wi-Fi 连接。macOS 通过一个以太网风格的网络接口看到该连接；驱动不会为该网卡添加 macOS 常规的 Wi-Fi 控制界面。

使用 **Ath10k Connectivity** 扫描、选择网络、输入密码、连接并查看连接状态。点击菜单栏 Wi-Fi 图标打开面板时会自动扫描附近网络；打开 Wi-Fi 设置窗口不会再次触发扫描，只显示最近一次扫描结果，可点“扫描”手动刷新。连接状态下自动扫描覆盖 2.4G + 5G 的非 DFS 快速信道集合，主动探测受监管条件限制，不满足时回退为被动扫描；手动扫描覆盖监管允许的全部信道，且对 DFS 保持被动扫描。扫描与监管国家码来自驱动配置：`Info.plist` 中的 `Ath10kCountryCode` 是实际使用的策略，可在构建前用 `scripts/configure-regulatory.py --country XX` 生成 `build/local/Info.plist` 覆盖层；默认值 `00` 表示不使用特定国家规则。DFS 默认关闭；只有在接受未验证风险时才显式添加 `--station-dfs`。应用不会把 macOS 区域或语言设置当作实际所在地，也不会随扫描请求发送 `NSLocale` 国家码。连接期间请保持应用运行。WPA2 连接成功后，应用会自动将密码保存到 macOS Keychain，并将该网络加入已保存网络列表；选择或点击已保存网络时，应用会在内部自动读取 Keychain 密码并连接，不会把密码回填到输入框。手动输入的新密码优先于已保存密码，并在连接成功后更新 Keychain。应用启动且驱动初始化完成后，会自动连接已保存网络中设为首选的网络；首选网络不在范围内或不可用时，按已保存顺序尝试下一个可用网络。可通过已保存网络的“Make Preferred”调整首选顺序。AP 主动踢掉设备且其他已保存网络可用时，会自动选择信号最好的其他已保存网络连接；没有其他可用网络时重试原网络。已保存网络在连接时发现密码不正确，会打开 Wi-Fi 设置、选中对应网络并清空密码框供重新输入。正在使用、待保存和切换中的口令保存在可擦除缓冲区，并用后及失败、断开、恢复、退出路径清零。退出应用时会直接清理当前连接并退出，不弹出确认框。登录时启动可在 Wi-Fi 设置窗口中勾选 `Launch at Login`；该功能需要 macOS 13 或更高版本。状态菜单中的附近网络最多显示信号最强的 10 条；已保存网络只在当前扫描范围内显示，密码和优先顺序仍会保留。菜单栏图标反映 Ath10k 无线电状态：启用时显示普通 Wi-Fi 图标（未关联时为空信号指示），关闭时显示 `wifi.slash`，驱动不可用时显示感叹号。

本 fork 使用独立的 bundle identifier：kext 为 `com.github.zjr-attention.Ath10kMac.ethernet`，App 为 `com.github.zjr-attention.Ath10kMacApp`。从使用旧标识（上游或上一版本 fork）的版本升级时，请**替换**旧 kext，不要让两个不同 bundle ID 的 kext 同时匹配同一 PCI 设备。App 只访问本仓库的 Keychain 服务 `com.github.zjr-attention.Ath10kMacApp`，不再读取上游命名空间的条目；Kext 标识变更不改变 App 的 Keychain 服务或登录项标识；已保存网络和 `Launch at Login` 设置会继续沿用。若本地仍有旧版 `build/local/Info.plist`，重新运行 `configure-open-network.py` 或 `configure-regulatory.py` 会同步新的标识与版本，同时保留原有 SSID 或监管配置。

### 应用多语言支持

Ath10k Connectivity 提供英文和简体中文界面，并根据 macOS 的“语言与地区”设置自动选择：

| 系统首选语言 | 应用显示 |
| --- | --- |
| 简体中文（`zh-Hans` / `zh-Hans-CN`） | 简体中文 |
| 英文（`en` / `en-US`） | 英文 |
| 其他语言 | 回退到英文 |

本地化资源位于：

- `app/en.lproj/Localizable.strings`
- `app/zh-Hans.lproj/Localizable.strings`

`make app` 会把这两个目录复制到 `build/Ath10k Connectivity.app/Contents/Resources/`，并在 app 的 `Info.plist` 中设置 `CFBundleDevelopmentRegion=en`。覆盖范围包括 Wi-Fi 设置窗口、菜单栏、按钮、状态消息、网络诊断报告，以及 WPA2 握手和常见驱动错误；未知的底层驱动错误仍保留原始错误码，便于诊断。

新增或修改文案时，请同时更新两份 `.strings` 文件，并保持 `%@`、`%u`、`%x` 等格式占位符一致。界面代码通过 `app/Main.mm` 中的 `L(@"...")` 读取文案，然后运行：

```sh
python3 -m unittest tests.test_app_localization -v
make app
```

当前未提供繁体中文 `zh-Hant`；繁体中文系统会回退到英文。

睡眠唤醒后，应用可以重新初始化网卡并重连。Wi-Fi 关联在睡眠期间不会保持（WoWLAN 未实现）。

### Wi-Fi 安全支持

| 网络/安全模式 | 状态 |
| --- | --- |
| 开放网络 | 支持 |
| WPA2-Personal / PSK | 支持 AES/CCMP pairwise 加密，以及 AES/CCMP 或 TKIP 组加密 |
| 混合 WPA2 宣告 | 当网卡能选择 CCMP pairwise 时支持；TKIP 组加密已测试 |
| WPA3-Personal / SAE | 不支持 |
| 强制 Protected Management Frames（PMF / 802.11w） | 不支持 |
| TKIP pairwise 加密 | 不支持 |
| WPA/WPA2 Enterprise / EAP | 不支持 |
| 隐藏 SSID（不广播网络名） | 不支持；当前缓存不保留隐藏 BSS，界面会明确提示该限制 |
| DFS 信道 | 由 `Ath10kStationDFS` 控制；默认关闭，需显式启用且 DFS 连接与雷达行为尚未在本分支验证 |
| 接入点/主机模式、AirDrop 与 AWDL | 不支持 |

安全支持是有意受限的。要求 WPA3、PMF、TKIP pairwise 或企业级认证的路由器将无法连接。可选 PMF 行为尚未广泛测试。驱动控制接口默认允许当前登录用户的本地进程访问，但每次请求都绑定到打开接口的同一个进程；这不是官方 App 签名白名单，同一用户权限下运行的其他程序仍属于信任边界。将 `Ath10kControlAdminOnly` 设为 `true` 可收窄为管理员，驱动会在接口打开及每次调用时复验该权限；普通权限运行的配套菜单栏 App 将无法使用该模式。

### 从源码构建

在 Intel Mac 上使用 macOS、Xcode 及其命令行工具、Python 3 进行构建；仓库已直接包含 MacKernelSDK，无需初始化子模块。

克隆仓库：

```sh
git clone https://github.com/zjr-fork/Ath10kMac.git
cd Ath10kMac
```

构建 kext 与配套应用：

```sh
make clean
./scripts/build-kext.sh            # 同时构建 release 和 debug kext
./scripts/build-kext.sh release    # 只构建 release kext
./scripts/build-kext.sh debug      # 只构建 debug kext
make                               # 等同无参数构建 release 和 debug
make app
```

`make` 会调用无参数的 `./scripts/build-kext.sh`，同时构建两种版本。构建脚本会执行固件准备与 kext 符号检查；`make app` 只构建配套应用。输出：

- Kext: `build/out/Ath10kMac.kext`
- Release kext: `build/release/Ath10kMac.kext`（`DEBUG_LOG=1 DEBUG_LEVEL=1 LIFECYCLE_LOG=1`，记录生命周期关键节点以及 Error/Warn；IORegistry 只发布 App 读取的开关状态与流量字节）
- Debug kext: `build/debug/Ath10kMac.kext`（`DEBUG_LOG=1 DEBUG_LEVEL=3 LIFECYCLE_LOG=1`，记录全部 Error/Warn/Info/Verbose 日志，并发布计数、阶段快照与 PM 追踪等完整诊断属性，用于排查问题）
- App: `build/Ath10k Connectivity.app`

kext 的 `Info.plist` 模板位于 `templates/Ath10kMac.kext/Contents/Info.plist`；构建时会把本地覆盖层或模板复制到 kext 产物。debug 版本额外包含每 30 秒一条 `[health]` 运行快照（阶段、速率、收发计数、错误/丢包、WMI credit 等）、逐条 WMI 命令历史以及 `[wmi]`、`[conn]`、`[tx]`、`[rx]`、`[power]` 等排查日志。release 版本只保留启动、固件、运行时、连接、电源和 teardown 等生命周期关键节点，以及异常与警告日志。日志只记录状态、计数、索引和错误码，不输出 SSID、BSSID、MAC、IP 或密钥。查看近期日志：

```sh
sudo dmesg | grep -i 'Ath10kMac' | tail -100
```

部分系统不会把第三方 kext 的 `IOLog` 写入统一日志；如果 `dmesg` 有输出而 `log show` 没有，直接以 `dmesg` 为准。

GitHub Actions 会在 PR、分支 push（包括 PR 合并后的 main）和手动运行时同时构建 kext 与 app，并上传包含两者的 zip；发布流程带宿主回归门禁（`scripts/run-tests.sh` 与 `scripts/run-maintenance-tests.sh` 未通过时 workflow 直接失败）。

固件源目录按芯片/硬件版本组织：

```text
firmware/
├── QCA6174/hw3.0/                 # 上游固件容器与 notice
└── QCA9377/hw1.0/
```

构建生成的文件（不要手改）：

- `build/Ath10kPayload.hpp`：构建期生成，不提交
- `build/firmware-report.json`：不提交，仅本地生成

`QCA6174/hw3.0` 与 `QCA9377/hw1.0` 对应 Linux `firmwareDirectory`。生成器枚举所有精确 base API2 条目，把相同 board payload 去重，并让每个芯片只保留一份 firmware/OTP；构建不再需要 `prepared/` 中间目录。来源与哈希见各芯片目录的 `PROVENANCE.json`，生成统计见 `build/firmware-report.json`。

### 使用 OpenCore 测试

**首次测试不要替换可用的内置 EFI。** 请保留可恢复的备份，并先通过独立的 USB EFI 启动。

1. 构建 kext，日常使用复制 `build/release/Ath10kMac.kext`（排查问题用 `build/debug/Ath10kMac.kext`）到 USB EFI 的 `EFI/OC/Kexts/`。替换旧注入时，请退出 Ath10k Connectivity 并替换整个 kext bundle；不要合并两个 `Contents` 目录。
2. 在 OpenCore 的 `Kernel -> Add` 中为 `Ath10kMac.kext` 添加条目：
   - Arch: `x86_64`
   - BundlePath: `Ath10kMac.kext`
   - ExecutablePath: `Contents/MacOS/Ath10kMac`
   - PlistPath: `Contents/Info.plist`
   - Enabled: `True`
3. 使用与你的 OpenCore 版本匹配的工具校验 `config.plist`，并通过 USB 的 OpenCore 条目启动。
4. 确认 kext 已加载，使用 Ath10k Connectivity 扫描并连接，并在考虑修改内置 EFI 前验证实际流量。

OpenCore 配置因系统而异。请保留现有 kext 顺序、现有 `Kernel -> Add` bundle 路径及其他必需的 kext；本 README 不提供通用 EFI 或 config.plist。

### 报告测试或问题

欢迎来自其他机器——尤其是 QCA9377 系统——的报告。请包含：

- 笔记本与网卡型号、已知的网卡版本、PCI vendor/device 与 subsystem ID。
- macOS 版本/build、Ath10kMac 版本与 Ath10k Connectivity 版本。
- Wi-Fi 频段、信道与安全模式（例如 WPA2-PSK 使用 CCMP pairwise 与 TKIP 组密钥）。
- 发生了什么、你期望什么，以及复现步骤。
- 问题发生在启动、扫描、认证/协商、流量、断开还是唤醒阶段。
- 对于启动/重连延迟，请说明是否启用了 verbose 或 debug 启动参数。

在项目目录中收集诊断信息：

```sh
sudo sh scripts/test-runtime.sh > ~/Desktop/ath10k-runtime.txt
```

该脚本会采样 Ath10kMac 运行时状态、读取近期内核日志，并记录网络接口/DHCP 详情。报告写入桌面；不会上传。附加前请检查并隐去 SSID、BSSID、MAC 地址、IP 地址、序列号及其他隐私信息。不要包含 Wi-Fi 密码或未经脱敏的 EFI/config.plist。

### 许可证

本仓库中的 Ath10kMac 项目代码以 **GNU General Public License v3.0（GPL-3.0）** 发布。见仓库根目录的 [LICENSE](LICENSE)。第三方文件与捆绑资源可能有单独的条款。

QCA6174 与 QCA9377 固件按 Qualcomm Atheros 的独立条款分发，并包含附加声明。再分发固件前，请阅读 [固件许可证](firmware/LICENSE.QualcommAtheros_ath10k)、[QCA6174 固件声明](firmware/QCA6174/hw3.0/notice_ath10k_firmware-6.txt)、[QCA6174 来源记录](firmware/QCA6174/hw3.0/PROVENANCE.json)、[QCA9377 固件声明](firmware/QCA9377/hw1.0/notice_ath10k_firmware-6.txt) 与 [QCA9377 来源记录](firmware/QCA9377/hw1.0/PROVENANCE.json)。内嵌的固件 payload 源自这些文件；根目录的 GPL 许可不能替代它们的条款。

MacKernelSDK 随仓库以文件形式直接包含（vendored），并保留其上游项目提供的许可。条款见 [Acidanthera/MacKernelSDK](https://github.com/acidanthera/MacKernelSDK)。

### 致谢

本分支基于 [jonasw8/Ath10kMac](https://github.com/jonasw8/Ath10kMac) 以及项目已致谢的更广泛社区工作。组件许可、来源与详细致谢见源码文件与 firmware 目录。

## English

### Overview

Experimental Local macOS Kernel Extension (KEXT) for Qualcomm Atheros QCA9377 and QCA6174 Wireless Adapters

Ath10kMac is an experimental macOS kernel extension (kext) targeting Qualcomm Atheros Wi-Fi network cards on Intel x86_64 Macs and Hackintosh systems. It is a community fork of jonasw8/Ath10kMac, which brings unsupported Qualcomm Atheros wireless hardware to macOS through dedicated drivers and a supporting connectivity application.

This fork has been fully tested on the QCA9377 network card installed in the Samsung NP800G5M-X06CN device. A successful build only indicates that the code has been compiled properly, and does not prove that Wi-Fi will work on other network card versions, laptops, macOS releases or routers.

### Build Outputs

`make` / `./scripts/build-kext.sh` / `make app` produce local build outputs (Intel x86_64, not committed):

- **Kext**: `build/out/Ath10kMac.kext`
- **Release kext**: `build/release/Ath10kMac.kext`
- **Debug kext**: `build/debug/Ath10kMac.kext`
- **App**: `build/Ath10k Connectivity.app`

These paths are local build results, not GitHub release packages. The driver is still experimental. For first-time testing, use a recoverable USB EFI; do not replace a working built-in EFI directly.

### Changes in This Branch

- Added QCA9377 subsystem **144d:4133** (Samsung NP800G5M-X06CN) support and replaced per-profile firmware packaging with build-time enumeration of exact API2 board entries: 65 QCA6174 hw3.2 keys / 27 unique payloads and 37 QCA9377 hw1.1 keys / 7 unique payloads, for 102 generated profiles and 34 unique boards. The target machine reports `hw1.1`, selects `board-api2-exact`, and can scan networks, connect to WPA2 (including APs with AES/TKIP mixed group ciphers), obtain DHCP, and pass bidirectional traffic tests.
- Fixed 5 GHz networks not being discovered when an AP on a primary channel above 14 carried a DS Parameter Set in its beacon. The old parser rejected the entire beacon as malformed, so affected 5 GHz networks never appeared even if the corresponding channel was scanned.
- Added a fast initial scan at startup. The driver now scans up to 22 connectable non-DFS channels with a 200 ms dwell time (the exact count depends on the regulatory policy, about 4–5 seconds) instead of scanning the 38 channels in the physical plan at 500 ms each (about 19 seconds). A manual Scan covers every channel allowed by the regulatory policy (the physical plan has at most 38, including DFS). The companion app also reuses the driver's completed initial scan instead of immediately starting another full scan.
- Extended the WPA2-Personal security path to support AES/CCMP pairwise encryption with either AES/CCMP or TKIP group ciphers. This makes the tested mixed WPA2 configuration work: the AP advertises both TKIP and CCMP pairwise suites and uses a TKIP group key. TKIP pairwise encryption remains unsupported.
- Fixed installation of TKIP group keys in the hardware-offload scenario: the two Michael MIC keys in the RSN key descriptor are now swapped in the order the firmware expects, matching wpa_supplicant. Without this swap, multicast frames (DHCP responses and ARP) fail the MIC check; the app may show WPA2 as connected, but the interface never obtains an address.
- Added and extended regression tests covering QCA9377 identification, WPA2 security suite parsing, key installation/update handling, and security diagnostics.
- Fixed DMA mapping for CE rings: all `IODMACommand` segments are now walked, and a ring is accepted only when those segments contiguously cover the full buffer within the card's 32-bit DMA address range. Also added diagnostics for ring allocation failures. This resolves an issue seen during system restore on the test machine, where a 64 KiB ring received only a 4 KiB segment result.
- Improved the Ath10k Connectivity companion app: menu bar connection status, an animated connecting indicator, automatic Keychain password saving after a successful connection, one-click connection to saved networks, automatic reconnection to the preferred saved network after initialization, launch at login, and a copyable AP security report that excludes Wi-Fi passwords.
- The Ath10k Connectivity UI is available in English and Simplified Chinese and follows the macOS system language; WPA2 handshake failures and common driver errors are localized as well.
- Improved App password handling: removed the `Use saved password from Keychain` checkbox; successful connections save the password automatically, clicking a saved network reads its Keychain password internally and connects without pre-filling the field, and a newly entered password takes precedence and updates Keychain after success; passwords in active, pending-save and switch flows stay in wipeable buffers and are cleared promptly; scan country comes from the driver regulatory configuration rather than `NSLocale`; quitting exits immediately without a confirmation dialog and cleans up any active connection during termination.

### Other QCA9377 Boards

The `IOPCIMatch` entries in `Info.plist` attach only to two PCI vendor/device pairs: QCA9377 `168c:0042` and QCA6174 `168c:003e`; they do not match by subsystem. After reset, `selectProfile` matches subsystem and chip revision exactly. The generator enumerates every exact base API2 key in `board-2.bin` at **build time** and compiles the table into the kext. At runtime the driver only performs a table lookup; it does **not** parse `board-2.bin` or read external firmware files.

- **Subsystem already among the 37 QCA9377 keys, with matching chip revision and firmware target**: the same build artifact works; no per-board build is required. Rebuild only after adding a new key.
- **Subsystem missing**: add verified board data to `QCA9377/hw1.0/board-2.bin` (or a new source container), update `board_container_sha256` in `CHIPS`, and rebuild.
- **Different chip revision or firmware target**: add a chip configuration in `CHIPS`, a hardware candidate in `Ath10kHw.hpp`, and verified firmware/OTP payloads.
- A new board only means the payload is available; validate boot, scan, and connection on real hardware before claiming support.

One build embeds every matching key from the current `board-2.bin`, so a single kext covers multiple boards; runtime does not re-read `board-2.bin` per board.

If the generator or profile matching logic changes, add coverage in `tests/test_payload.py` or `tests/test_qca9377_flow.cpp`.

`variant=` entries are not included; unmatched subsystems return `unavailable` and never fall back to `board.bin` or another board's calibration data.

#### Other Community Support for QCA9377 Boards

- [Dell Inspiron 15-3567](https://github.com/thekunalthakur/Ath10kMac)

### Hardware and Software Validation

This branch has been hardware-validated only on the following configuration; other enumerated boards only mean the payload is available, not that they have been validated.

| Item | Verified information |
| --- | --- |
| Laptop | Samsung NP800G5M-X06CN |
| Wi-Fi chip | Qualcomm Atheros QCA9377 |
| PCI function | `03:00.0` |
| PCI vendor/device | `168c:0042` |
| PCI subsystem | `144d:4133` |
| ACPI path | `PciRoot(0x0)/Pci(0x1D,0x4)/Pci(0x0,0x0)` |
| Chip revision | `1` (hw1.1) |
| Firmware directory | `QCA9377/hw1.0` (profile `QCA9377/hw1.1`) |
| Firmware version | `WLAN.TF.2.1-00021-QCARMSWP-1` |
| Kext version at test time | `1.0.0` |
| Tested system | macOS Sequoia 15.7.5 (build 24G624) |
| Validation scope | 2.4/5 GHz scan, WPA2-Personal, DHCP, bidirectional traffic |

Exact board selection:

```text
key:       bus=pci,vendor=168c,device=0042,subsystem-vendor=144d,subsystem-device=4133
selection: board-api2-exact
sha256:    cb4aa4796ed742722925d82eab92a85d9c400dda05e6f878b492264454b1b81d
```

For this configuration, scanning, connection, and internet traffic were confirmed on 2.4 GHz and 5 GHz networks; a WPA2-Personal mixed-security network using CCMP/AES pairwise and TKIP group encryption connected successfully.

Not validated: other board entries such as QCA6174 hw3.2 + subsystem `1028:0310` and QCA9377 hw1.1 + subsystem `1028:1810` have payloads and code paths but have not been hardware-validated in this branch.

### How the Driver and App Work

Ath10kMac handles the card and the Wi-Fi connection. macOS sees that connection as an Ethernet-style network interface; the driver does not add macOS's usual Wi-Fi control interface for the card.

Use **Ath10k Connectivity** to scan, choose a network, enter a password, connect, and view connection status. Clicking the menu bar Wi-Fi icon and opening its panel starts a nearby-network scan; opening the Wi-Fi settings window does not trigger another scan and shows the latest results, with a Scan button for a manual refresh. While connected, the automatic scan covers the fast non-DFS channel set across both 2.4 and 5 GHz; active probing is subject to regulatory constraints and falls back to passive scanning; a manual scan covers every channel allowed by the regulatory policy and remains passive on DFS. Scanning and regulatory country selection come from the driver configuration: `Ath10kCountryCode` in `Info.plist` is authoritative and can be set before building with `scripts/configure-regulatory.py --country XX`, which writes the `build/local/Info.plist` overlay; the default `00` uses no country-specific rules. Station DFS is disabled by default; add `--station-dfs` only when accepting the unvalidated DFS behavior. The app never treats the macOS region or language preference as the user's physical location and does not send an `NSLocale` country code with scans. Keep the app running while connecting. After a successful WPA2 connection, the app automatically saves the password in the macOS Keychain and adds the network to Saved Networks; selecting or clicking a saved network fetches its Keychain password internally and connects without pre-filling the password field. A newly entered password takes precedence over the saved one and updates Keychain after a successful connection. After app startup and driver initialization complete, the app automatically connects to the preferred saved network; if it is out of range or unavailable, it tries the next usable saved network in priority order. Use `Make Preferred` from a saved network's menu to change that preference. When an AP actively kicks the device and another saved network is available, the app automatically connects to the strongest-signal alternative; if no alternative is usable, it retries the kicked network. If a saved network rejects its stored password, Wi-Fi Settings opens with that exact network selected and an empty password field for re-entry. Active, pending-save and switch passwords live in wipeable buffers and are cleared after use and on failure, disconnect, recovery and termination paths. Quitting exits immediately without a confirmation dialog and cleans up any active connection during termination. Launch at Login can be enabled with the `Launch at Login` checkbox in the Wi-Fi settings window; it requires macOS 13 or later. The status menu shows at most the 10 strongest nearby networks; saved networks appear only while in range, while their passwords and priority are retained. The status icon reflects the Ath10k radio state: normal Wi-Fi when enabled (with an empty signal indicator when not associated), `wifi.slash` when Ath10k Wi-Fi is off, and an exclamation mark when the driver is unavailable.

This fork uses independent bundle identifiers: `com.github.zjr-attention.Ath10kMac.ethernet` for the kext and `com.github.zjr-attention.Ath10kMacApp` for the app. When upgrading from a build that used the upstream or previous fork identifiers, **replace** the old kext instead of keeping both: two kexts with different bundle IDs must not compete for the same PCI device. The app uses only its own `com.github.zjr-attention.Ath10kMacApp` Keychain service and no longer reads items under the upstream namespace. After upgrading from older identifiers, saved networks require re-entering the password once; subsequent saves go to the new service. Because the app identity changes, macOS treats Launch at Login as a new registration; re-check `Launch at Login` once after upgrading. If an older `build/local/Info.plist` is still present, rerunning `configure-open-network.py` or `configure-regulatory.py` syncs the new identifier and version while preserving the local SSID or regulatory settings.

### App Localization

Ath10k Connectivity ships with English and Simplified Chinese UI and follows the macOS Language & Region setting:

| System preference | App UI |
| --- | --- |
| Simplified Chinese (`zh-Hans` / `zh-Hans-CN`) | Simplified Chinese |
| English (`en` / `en-US`) | English |
| Any other language | English fallback |

Localization resources live at:

- `app/en.lproj/Localizable.strings`
- `app/zh-Hans.lproj/Localizable.strings`

`make app` copies both directories into `build/Ath10k Connectivity.app/Contents/Resources/` and sets `CFBundleDevelopmentRegion=en` in the app's `Info.plist`. Coverage includes the Wi-Fi settings window, menu bar, buttons, status messages, the network diagnostics report, WPA2 handshake failures, and common driver errors; unknown low-level driver errors keep their original codes for diagnostics.

When adding or changing UI text, update both `.strings` files and keep format placeholders such as `%@`, `%u`, and `%x` consistent. UI code reads strings through `L(@"...")` in `app/Main.mm`, then run:

```sh
python3 -m unittest tests.test_app_localization -v
make app
```

Traditional Chinese (`zh-Hant`) is not bundled and falls back to English.

After sleep and wake, the app can reinitialize the card and reconnect. Wi-Fi association is not maintained during sleep (WoWLAN is not implemented).

### Wi-Fi Security Support

| Network / security mode | Status |
| --- | --- |
| Open networks | Supported |
| WPA2-Personal / PSK | Supported with AES/CCMP pairwise encryption, and AES/CCMP or TKIP group encryption |
| Mixed WPA2 advertisements | Supported when the card can select CCMP pairwise; TKIP group encryption tested |
| WPA3-Personal / SAE | Not supported |
| Required Protected Management Frames (PMF / 802.11w) | Not supported |
| TKIP pairwise encryption | Not supported |
| WPA/WPA2 Enterprise / EAP | Not supported |
| Hidden SSID (non-broadcast network name) | Not supported; the current BSS cache drops hidden entries and the UI states this limitation |
| DFS channels | Controlled by `Ath10kStationDFS`; disabled by default. Explicit opt-in is available, but DFS connection and radar behavior have not been validated in this branch |
| Access point / host mode, AirDrop, and AWDL | Not supported |

Security support is intentionally limited. Routers requiring WPA3, PMF, TKIP pairwise, or enterprise authentication will not connect. Optional PMF behavior is not widely tested. The driver control interface defaults to the logged-in local-user privilege and pins every request to the exact task that opened it. This is not an official-App code-signing allowlist: other programs running with the same user's privileges remain inside the trust boundary. Setting `Ath10kControlAdminOnly` to `true` restricts access to administrators and is rechecked both when the client opens and on every call, but the unprivileged companion menu-bar App cannot use that mode.

### Building from Source

Build on an Intel Mac with macOS, Xcode and its command-line tools, plus Python 3. MacKernelSDK is vendored in the repository; no submodule initialization is required.

Clone the repository:

```sh
git clone https://github.com/zjr-fork/Ath10kMac.git
cd Ath10kMac
```

Build the kext and the companion app:

```sh
make clean
./scripts/build-kext.sh            # build release and debug kexts
./scripts/build-kext.sh release    # release only
./scripts/build-kext.sh debug      # debug only
make                               # same as no-argument script: both modes
make app
```

`./scripts/build-kext.sh [release|debug]` selects one mode; no argument (or plain `make`) builds both variants. The release kext (`DEBUG_LOG=1 DEBUG_LEVEL=1 LIFECYCLE_LOG=1`) logs lifecycle milestones plus errors and warnings, and publishes only the IORegistry properties the App reads (enable state and traffic bytes). The debug kext (`DEBUG_LOG=1 DEBUG_LEVEL=3 LIFECYCLE_LOG=1`) logs all Error/Warn/Info/Verbose diagnostics and publishes the full diagnostic property set (counters, stage snapshots, PM trace). The kext `Info.plist` template lives at `templates/Ath10kMac.kext/Contents/Info.plist`; the local overlay is preferred when present.

The debug build emits a `[health]` snapshot every 30 seconds and per-command WMI history, while the release build keeps startup, firmware, runtime, connection, power, and teardown milestones plus errors and warnings. Logs contain state, counters, indexes, and error codes only; SSID, BSSID, MAC, IP, and key material are not printed. To inspect recent records:

```sh
sudo dmesg | grep -i 'Ath10kMac' | tail -100
```

Some systems do not route third-party kext `IOLog` records into unified logging; if `dmesg` has output while `log show` does not, use `dmesg`.

GitHub Actions builds both the kext and app on pull requests, branch pushes (including merges to main), and manual runs, then uploads a zip containing both. Releases are gated by the host regression suites (`scripts/run-tests.sh` and `scripts/run-maintenance-tests.sh`): the workflow fails when either suite fails.

Firmware source directories are organized by chip/hardware revision:

```text
firmware/
├── QCA6174/hw3.0/                 # upstream containers and notice
└── QCA9377/hw1.0/
```

Generated files (never hand-edit):

- `build/Ath10kPayload.hpp`: generated at build time; not committed
- `build/firmware-report.json`: untracked; local only

`QCA6174/hw3.0` and `QCA9377/hw1.0` mirror the Linux `firmwareDirectory`. The generator enumerates every exact base API2 entry, stores identical board payloads once, and keeps one firmware/OTP copy per chip; the build no longer needs a `prepared/` intermediate directory. See each chip directory's `PROVENANCE.json` for source hashes and `build/firmware-report.json` for generated counts.

### Testing with OpenCore

**Do not replace a working built-in EFI for first-time testing.** Keep a recoverable backup and boot from a separate USB EFI first.

1. Build the kext and copy `build/release/Ath10kMac.kext` for normal use (or `build/debug/Ath10kMac.kext` for troubleshooting) to `EFI/OC/Kexts/` on the USB EFI. When replacing an older injection, quit Ath10k Connectivity and replace the whole kext bundle; do not merge two `Contents` directories.
2. Add an entry for `Ath10kMac.kext` under OpenCore's `Kernel -> Add`:
   - Arch: `x86_64`
   - BundlePath: `Ath10kMac.kext`
   - ExecutablePath: `Contents/MacOS/Ath10kMac`
   - PlistPath: `Contents/Info.plist`
   - Enabled: `True`
3. Validate `config.plist` with a tool matching your OpenCore version, and boot via the USB OpenCore entry.
4. Confirm the kext is loaded, use Ath10k Connectivity to scan and connect, and verify real traffic before considering changes to the built-in EFI.

OpenCore configurations vary by system. Keep your existing kext order, existing `Kernel -> Add` bundle paths, and other required kexts; this README does not provide a generic EFI or config.plist.

### Reporting Test Results or Issues

Reports from other machines — especially QCA9377 systems — are welcome. Please include:

- Laptop and card model, known card revision, PCI vendor/device and subsystem IDs.
- macOS version/build, Ath10kMac version, and Ath10k Connectivity version.
- Wi-Fi band, channel, and security mode (e.g. WPA2-PSK with CCMP pairwise and TKIP group keys).
- What happened, what you expected, and reproduction steps.
- Whether the issue occurs at startup, scanning, authentication/negotiation, traffic, disconnect, or wake.
- For startup/reconnection latency, state whether verbose or debug boot arguments are enabled.

Collect diagnostics from the project directory:

```sh
sudo sh scripts/test-runtime.sh > ~/Desktop/ath10k-runtime.txt
```

The script samples Ath10kMac runtime state, reads recent kernel logs, and records network interface/DHCP details. The report is written to the Desktop; nothing is uploaded. Review and redact SSIDs, BSSIDs, MAC addresses, IP addresses, serial numbers, and other private information before attaching. Do not include Wi-Fi passwords or unredacted EFI/config.plist files.

### License

The Ath10kMac project code in this repository is released under the **GNU General Public License v3.0 (GPL-3.0)**. See [LICENSE](LICENSE) at the repository root. Third-party files and bundled resources may carry separate terms.

The QCA6174 and QCA9377 firmware images are distributed under Qualcomm Atheros' own terms and include additional notices. Read the [firmware license](firmware/LICENSE.QualcommAtheros_ath10k), the [QCA6174 firmware notice](firmware/QCA6174/hw3.0/notice_ath10k_firmware-6.txt), the [QCA6174 provenance record](firmware/QCA6174/hw3.0/PROVENANCE.json), the [QCA9377 firmware notice](firmware/QCA9377/hw1.0/notice_ath10k_firmware-6.txt), and the [QCA9377 provenance record](firmware/QCA9377/hw1.0/PROVENANCE.json) before redistributing firmware. The embedded firmware payloads derive from these files; the GPL license at the root does not replace their terms.

MacKernelSDK is vendored directly in the repository and keeps the license provided by its upstream project. See [Acidanthera/MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) for terms.

### Acknowledgements

This fork is based on [jonasw8/Ath10kMac](https://github.com/jonasw8/Ath10kMac) and the broader community work the project already credits. See source files and the firmware directory for component licenses, provenance, and detailed acknowledgements.

## QCA9377 optimization status

- P0 remediation status: `P0-REMEDIATION-STATUS.md` (current completion state and blockers).
