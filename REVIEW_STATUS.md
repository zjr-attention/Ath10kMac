# Ath10kMac 代码审查与修复台账

基线：V3（2026-12-10）。本台账记录审查编号、代码修复及验证状态；代码修复不等于全部硬件验收。当前 App 候选版已推进至 V8.5。

## V8.5 开发（App only；按用户截图改为原生开关组件）

- 将 V8.4 的文本状态/操作行替换为 AppKit `NSSwitch` 自定义菜单行：左侧 `Wi-Fi` 标签，右侧原生滑动开关；用户反馈内间距偏大后，行高从 44 pt 收紧至 33 pt（垂直余量约减半），左右边距及标签/开关间距由 14 pt 减半为 7 pt；使用系统 accent color 与原生 knob/track 外观。
- 开关状态由匹配设备 Registry ID 的 `Ath10kWiFiEnabled` 属性初始化和刷新；点击仍调用 `AthControl::WiFiEnabled`，不操作 macOS 网络接口或其他 Wi-Fi 服务。
- 切换前先关闭自定义菜单的 tracking，再执行现有控制请求并重建菜单，避免正在派发鼠标事件时移除承载 NSSwitch 的 NSMenuItem。禁用条件保留：驱动不可用、状态未知或唤醒恢复期间不能切换。
- 为开关补充 VoiceOver label/value/help；关闭图标、缓存网络清理、扫描可用性、下行速度隐藏逻辑沿用 V8.4。
- 根据用户的实际菜单截图，移除“已连接到 …”独立状态展示行；撤销自绘的专用分割线，保留“已保存网络”上方原有 `NSMenuItem.separatorItem` 完全不变；Wi-Fi 行标签左边缘与 NSSwitch 右边缘按该既有分割线端点对齐（历史初版使用 7 pt，后续先调整为 14 pt；当前最终左右 inset 为 12 pt）。
- 根据后续截图与尺寸反馈，开关行左右 inset 最终调整为 12 pt（不改变既有原生分割线）；状态栏 Wi-Fi 图标由 16 pt 调回 14 pt，实时下行速度仍为 12 pt 等宽数字且无向下箭头；单位由 `KB/s`、`MB/s`、`GB/s` 缩写为 `K/s`、`M/s`、`G/s`，只改变显示文本，不改变十进制阈值和 RX 采样计算。
- 根据用户首次扫描截图，修正“附近网络”标题可见字形的左边缘对齐：只将 `headingLabel` frame x 从 14 pt 微调到 11 pt，以抵消 NSTextField 标签约 3 pt 的字形左侧留白；保留现有原生 `NSMenuItem.separatorItem` 原样，不新增或移动分割线。新增对应 App 契约测试。
- 按用户最新要求，状态栏 Wi-Fi SF Symbol 配置尺寸最终调整为 14 pt；显示实时下行速度时，文字使用 12 pt 等宽数字字体，并移除前置向下箭头。组合图像直接使用当前 Wi-Fi 图标的 NSImage 尺寸，20 pt 画布中垂直居中；单位缩写为 K/s、M/s、G/s，RX 采样和十进制阈值不变。
- App BuildTag 更新为 `V8.5-app`；Kext、Firmware、SDK、Control ABI 1、产品版本 1.0.0 均不变。App 本地化 4/4、V8 App 契约 13/13、版本同步 3/3、启动权限 1/1 通过；本轮 21 项定向回归全部通过。macOS AppKit 原生构建及真实菜单像素对齐已由用户于 2026-12-12 验收通过。详见 `REVIEW_V8_5_APP.md`。

- 最新 V8.5 视觉修订：开关行左右 inset 12 pt；状态栏 Wi-Fi 图标 14 pt；下行速度文字 12 pt 等宽字体、无箭头；单位显示 K/s、M/s、G/s。只调整显示标签和图标字号，不改变 RX 计数、采样周期或十进制阈值。

## V8.4 开发（App only；按用户要求对齐 macOS 原生 Wi-Fi 状态菜单）

- 将 V8.3 设置窗口内的“启用 Ath10k Wi-Fi”复选框迁移至状态栏下拉菜单，采用原生 Wi-Fi 状态菜单模式：禁用状态行 `Wi-Fi: On/Off`、操作行 `Turn Wi-Fi Off/On`。
- 状态栏图标在 Ath10k Wi-Fi 关闭时切换为 `wifi.slash`；未连接但 Wi-Fi 已打开时仍显示正常 Wi-Fi 图标。关闭时清除旧扫描列表，不显示陈旧网络供选择。
- 仍使用现有 `AthControl::WiFiEnabled` ABI 与 `Ath10kWiFiEnabled` IORegistry 状态，不调用 CoreWLAN `setPower:`，不改变 macOS 网络接口或其他 Wi-Fi 服务。Kext、Firmware、SDK 与 ABI 不变。
- 双语菜单文案和 App 契约测试已更新；BuildTag 为 `V8.4-app`。原生 macOS/Xcode 构建、菜单点击、图标切换与状态交叉验证待用户机器验收。详见 `REVIEW_V8_4_APP.md`。

## V8.3 开发（App only；基于用户确认 V8.2 已构建并运行）

- 新增独立“启用 Ath10k Wi-Fi”设置开关，使用已有 ABI 1 `WiFiEnabled` 操作；按设备 Registry ID 读取 `Ath10kWiFiEnabled` 属性显示驱动状态，不把 `NetworkEnabled` 的 macOS 接口状态误当作 Wi-Fi 用户开关。
- 关闭时由 Kext 既有 `setNetworkEnabled(false,true)` 路径请求安全断开并取消扫描；打开时恢复用户意图，只有 macOS 网络接口也有效后 App 才继续扫描。没有改 Kext、Firmware 或 Control ABI。
- 此开关反映当前 Kext 实例状态，不写入 App 偏好；Kext 实例重建后 `_wifiEnabled` 按现有代码默认启用。（V8.3 历史状态）该设置窗口复选框已在 V8.4 迁移为状态栏原生风格菜单操作。
- App BuildTag 更新为 `V8.3-app`；详情见 `REVIEW_V8_3_APP.md`。

## V8.2 修正（App only）

- 按用户要求移除状态栏上传速度，只显示 Wi-Fi 图标旁单行实时下行速度；设置文案同步为“显示 Wi-Fi 实时下行速度”。
- V8.2 历史实现当时只采样 `Ath10kDataRxBytes`，最小单位为 KB/s；当前 V8.5 显示层已将单位缩写为 K/s、M/s、G/s，底层 RX 采样不变。
- 沿用原 `Ath10kShowTrafficRate` 偏好键，不改变用户原有开关状态；App BuildTag 更新为 V8.2-app。Kext、Firmware、Control ABI 不变。
- 用户已确认 V8.2 App 构建并运行成功；状态栏下行速度的具体刷新、偏好持久化和跨驱动实例行为仍需功能验收。见 [V8.2 App 修正记录](REVIEW_V8_2_APP.md)。

## V8.1 修正（App only）

- 用户已确认 V8-app 部署，网速显示异常；V8.1 改为 Wi-Fi 图标右侧双行（上行在上、下行在下），从实际驱动 Status 控制采样，按打开 UserClient 时记录的设备 Registry ID 获取计数；增加 `[traffic]` 诊断。具体真机根因及显示验收仍待确认。
- 不更改 Kext、Firmware 或 Control ABI；其他剩余任务及不再安排性能测试的决定保持不变。见 [V8.1 修正记录](REVIEW_V8_1_APP.md)。

## 当前进度快照（2026-12-12，V8.5 App / V7 Kext）

- 用户明确取消后续网络性能测试；不再安排 iperf3、CDN 下载速度、VHT 对照、TX Ring/HTT Completion 或 RX Reorder 性能优化。11 已于 2026-12-13 关闭（专项测试锚定预算行为，不做优化改动）。历史测试结果保留。30 分钟以上睡眠及后续重复睡眠暂缓。
- V7 真机功能验收 15/34（44.1%，沿用历史口径）；正式代码审查修复仍 21/23（91.3%）。三种扫描模式、DFS 部分被动扫描、en2 down/up、手动断开重连及首次短睡眠功能通过；第二轮恢复亦成功。原有未验证边界保留。
- V8/V8.1/V8.2/V8.3/V8.4/V8.5 App 源码：网络列表取消加密类型后缀、实时下行速度单行显示（只采样 RX，当前单位 K/s、M/s、G/s）、扫描取消入口、连接/Restart/Keychain 诊断，以及 Ath10k Wi-Fi 原生风格状态菜单开关；V8.5 已将文本操作行替换为 `NSSwitch` 开关组件，移除连接状态展示行，并完成 Wi-Fi 行与“已保存网络”上方既有原生分割线的对齐；最新左右 inset 为 12 pt，状态栏图标 14 pt、下行文字 12 pt，单位使用 K/s、M/s、G/s。V8.5 最新 UI 修订的 macOS 原生构建与实际显示验收已由用户确认通过（2026-12-12）。
- V8 Host：10 个 C++ ASan/UBSan 目标均有独立通过记录；本轮重跑 `control`、`wmi_scan`、`recovery`、`fix085`、`regulatory` 通过。`run-review-fixes.sh` 单次完整回归受执行时间限制未完成。此前 Python 全量 69 项中 68 项通过，唯一错误是源码包缺失 `.github/workflows/ath10kmac-release.yml`；本轮新增分割线对齐契约后未重跑全量套件，未伪造 Workflow。App 本地化 4/4、V8.5 App 契约 15/15、版本同步 3/3、启动脚本权限 1/1 通过；流量采样 C++ ASan/UBSan 专项通过。V8.2 与 V8.5 原生构建及菜单像素对齐均已由用户确认验收通过；Keychain 真实返回码已于 2026-12-12 在目标 Mac 取证：写入 `keychain-update status=0` 稳定，读取仅出现用户手动拒绝授权导致的 `-128`（预期行为，无需修复），当前 V8.5 构建读取成功；历史 secd -34018 为 secd 内部噪音而非 SecItem API 返回值，问题 28 标记解决。详见 REVIEW_V8_APP.md、REVIEW_V8_3_APP.md、REVIEW_V8_4_APP.md、REVIEW_V8_5_APP.md 和 REVIEW_V8_TEST_RESULTS.txt。
- V8 保持 Kext、Firmware、SDK、ABI 1、版本及 BootFix-B.3b 不变；源码包不包含旧 build 产物。

## 历史进度快照（2026-12-11，V7）

- **正式代码审查修复：21/23（91.3%）**。已修编号：01、02、03、04、05、06、07、08、09、10、12、13、14、15、16、17、19、20、21、22、23。此数字只统计正式审查问题的代码修复，不代表真机验收完成率。
- **剩余 2 项**：11（P3，按用户确认继续暂缓）、18（P3，等待原始仓库提供/确认 Release Workflow 来源）。
- **V7 Host 专项验证**：`tests/run-review-fixes.sh` 在 Clang `-O0` 下通过 9 个 C++ ASan/UBSan 专项目标；App 本地化 4/4、Makefile 依赖测试 2/2、日志契约测试 2/2、扫描覆盖契约测试 3/3、日志开关四配置矩阵通过。macOS Foundation/Security `app_ssid` 在 Linux 环境跳过。
- **Python 验证**：全量发现 56 项，55 项通过；唯一错误仍是问题 18 对应的原始 `.github/workflows/ath10kmac-release.yml` 缺失。未新增伪造 Workflow，也未跳过该测试。V7 版本同步测试全部通过。
- **维护回归**：`run-maintenance-tests.sh` 已观察到 PM trace、station maintenance、CSA 三项通过；整套命令在 300 秒执行上限处被终止，不能记为完整通过。
- **原生构建证据**：V5 的 `make clean; make kext; make app`、Kext 符号检查和相关 macOS 专项结果仍只属于 V5。V6/V7 macOS 原生构建、加载 UUID/BuildTag 对应关系仍待用户本机验收。
- **真机网络证据**：沿用 V6 阶段性结果：WPA2 connected、Port Authorized、WMI MSI worker active、DMA quarantine No；百度 DNS、百度 HTTPS HTTP 200、中国大陆 CDN 50 MiB 下载成功；223 秒窗口内 TX/RX 增长且所列 RX drop 分类未增加。V7 尚无新的真机构建或硬件测试结果。
- **当前工程策略**：V7 只修改 Makefile 依赖、日志门控/命名、扫描覆盖诊断；未修改 Firmware、MacKernelSDK、Control ABI、版本、BuildTag、CCMP Replay Protection 或 TX/RX 数据路径。~~继续先确认 en1/en2 与 Ath10k 的真实映射~~（已于 2026-12-12 确认 en2 为 Ath10k 接口），再做局域网双向吞吐测试；公网基准使用中国大陆地址，不使用 Cloudflare。

### 剩余正式审查项

| 编号 | 内容 | 优先级 | 当前安排 |
|---|---|---|---|
|11|RX Reorder 预算|P3|**已关闭（2026-12-13）**：按用户决定不做预算优化改动；专项测试 `tests/test_reorder_011.cpp`（8 项断言块，ASan/UBSan）锚定预算行为作为回归基线，详见 V8.33 章节|
|18|Release Workflow|P3|**已解决（2026-12-12）**：原仓库真实 Workflow 已在 `.github/workflows/ath10kmac-release.yml`（build/release 双作业、版本校验、打包与 checksum）；按契约测试要求新增 `host-regression` 门禁作业（ubuntu + clang++ 跑 `run-tests.sh` 与 `run-maintenance-tests.sh`），`build` 依赖该作业、`release` 依赖 `build`，发布被宿主回归套件门禁；YAML 校验通过|


V3 已部署；加载 UUID 633F5ED9-A7B0-3F88-82F3-6461F05902ED 与构建一致；专项测试全部通过（含 macOS Foundation/模拟 Keychain）。4 次手动扫描、断开后重新连接正常，未观察到扫描 DMA 残留或 Credit 泄漏；真实 STOP_SCAN、异常扫描恢复和休眠唤醒尚未覆盖。

| 编号 | 内容 | V3 状态 | 优先级 |
|---|---|---|---|
|01|自动重连认证绑定|待修|P1|
|02|RX 边界|已修，专项及正常 RX 通过|P1|
|03|CE3 Ring 边界|已修，专项通过|P0|
|04|Rekey RX 授权与代际|待修，条件性风险|P1|
|05|Wi-Fi 开关与接口状态|待修|P2|
|06|扫描监管策略|待修|P1|
|07|扫描错误分级|V3 已修，异常真机待验|P1|
|08|跨连接功率继承|待修|P2|
|09|BSS 选择事务性|待修|P2|
|10|Restart 失败|待修|P2|
|11|RX Reorder 预算|已关闭（专项测试通过，2026-12-13）|P3|
|12|DFS App 支持|已修，专项通过，DFS AP 待验|P2|
|13|同名网络安全分类|待修|P1|
|14|原始 SSID|已修，原生测试通过，特殊 AP 待验|P2|
|15|BSS ABI|已修，专项及扫描通过|P2|
|16|Keychain 删除|已修；**2026-12-12 真机全生命周期验证**：手动忘记网络两次 `keychain-delete status=0`，后续 `keychain-read status=-25300`（条目已删）、重新连接 `keychain-add status=0`、再次保存 `keychain-update status=0`|P2|
|17|Makefile 依赖|待修|P2|
|18|Release Workflow 缺失|待确认原仓库|P3|
|19|日志开关|待修|P3|
|20|STOP_SCAN 所有权|V3 已修；**真机全链路已验证**：STOP 提交/消费/credit 归还完成，且 2026-12-12 21:27 用户手动 Scan→Cancel 两次闭环（cancel-request 0x0 → 330/480 ms 后 cancel-terminal driver-cancelled=1）|P1|
|21|STOP_SCAN 超时|V3 已修；真机取消耗时 1 ms，未触发 5000 ms 超时分支，超时路径仍待异常场景|P1|
|22|连接日志名称|待修|P3|
|23|扫描完成度统计|待修|P3|

V3：9/23 已修，14 项未修。R01 UserClient/WorkLoop、R02 Deferred Probe 休眠、R03 PM teardown、R04 quarantine（保留保护）、R05 rekey 交叉、R06 BSS generation、R07 MSI/INTx 为待验证风险，不计入正式问题。VHT 降级、RX discard、TX stall 为性能观察项，不放宽安全约束。

## V4 更新（第六批、第八批）

| 编号 | 当前代码状态 | 验证 |
|---|---|---|
|01|已修：版本化认证配置、严格匹配、旧配置人工确认|C++ 认证分类通过；**2026-12-12 目标 Mac 补充验证见“01 认证绑定本机验证”章节**；同名不同认证类型并存 AP、旧 Unknown 配置手动确认后的类型替换仍待特定 AP 场景|
|04|已修：交付前授权及缓存代际检查|Host RX/控制/连接/分片回归通过；真实 pair/group rekey 待验|
|08|已修：独立配置功率与每次连接计算|Host 低功率 AP → 新 AP、断开恢复通过；实际 AP 待验|
|09|已修：候选 BSS 校验后提交|Host 拒绝后状态保持、正常连接通过；原生编译待验|
|13|已修：SSID 原始字节与认证类型分组、菜单与切换一致|C++ 认证分类通过；macOS App 原生与列表操作待验|

V4 代码进度 **14/23（60.9%）**；V4 新增五项尚未完成 macOS 原生构建与真机验收。未修 9 项：05、06、10、11、17、18、19、22、23；其中 06 为 P1，05/10/17 为 P2，11/18/19/22/23 为 P3。V3 异常扫描、真实 STOP_SCAN、休眠唤醒等未验证项目继续保留。

计划：下一批 05、06；独立处理 10；随后 17、19、22、23；11 暂缓，18 待确认原仓库。不涉及 firmware 或 MacKernelSDK 修改。

## V5 更新（05、06）

| 编号 | 当前代码状态 | 验证 |
|---|---|---|
|05|已修：系统接口状态与用户 Wi-Fi 意图分离；统一有效状态，停用时取消扫描/关联并撤销授权，App 停止自动扫描、认证与错误恢复重试|Host 真实 controlAction/状态转换、RX、connection、扫描 worker 回归通过；原生接口回调、休眠及真机待验|
|06|已修：App 地区与原监管取交集；主动探测检查 DFS、NO-IR、环境及已编程功率；混合快速计划保留全覆盖并被动回退|Host regulatory、START_SCAN 报文与实际 worker 模拟回归通过；固件实际扫描行为待验|

V5 代码进度 **16/23（69.6%）**，P0/P1 正式问题代码修复完成。剩余 7 项：10、11、17、18、19、22、23。下一步独立处理 10；随后 17、19、22、23；11 暂缓，18 仍待确认原仓库。V4/V5 尚未 macOS 原生构建或真机验收，V3 未验证风险及 R01–R07 保留。详见 `REVIEW_BATCH9.md`（V5）。

## V5 原生及真机阶段性验收（用户提供日志）

- macOS 专项 8/8（ASan/UBSan）、App 本地化 4/4、Foundation/模拟 Keychain 通过；`make clean; make kext; make app` 原生构建通过，Kext `-O2`、4096 字节单函数栈帧限制及符号检查通过。malloc nano zone 提示未导致失败。
- 真机 IORegistry：`Ath10kInterfaceEnabled=Yes`、`Ath10kWiFiEnabled=Yes`、`Ath10kNetworkEnabled=Yes`、`Ath10kWMIScanPassive=Yes`、`Ath10kWMIScanQuickChannelCount=0`。仅确认新增属性及初始有效状态一致；尚不能证明连接态快速扫描、真实开关交叉、连接流量、休眠唤醒或 UUID 一致性。V4 修复已包含在该 V5 构建中，并非独立的 V4 原生构建验收。

## V6 更新（10，独立批次）

| 编号 | 当前代码状态 | 验证 |
|---|---|---|
|10|已修：终止失败返回原硬件 gate 处理，保留旧 runtime 停止状态与 DMA/PM 安全边界；记录失败诊断，允许受保护的再次终止，不重新初始化旧 runtime|Host recovery 实际方法失败注入（-O1/-O2 ASan/UBSan）、control、power、pm_registration、wmi_runtime 与 V5 专项回归通过；V6 macOS 原生构建及真实终止/rematch 待验|

V6 代码进度 **17/23（73.9%）**；剩余 6 项：11、17、18、19、22、23。下一批 17、19、22、23；11 暂缓，18 待确认原仓库。R01–R07 及此前未验收的硬件场景继续保留。详见 `REVIEW_BATCH10.md` 和 `REVIEW_V6_TEST_RESULTS.txt`。

## V6 真机网络与持续数据活动阶段性验收（用户提供日志，2026-12-11）

> 本节记录用户终端实测观察，不替代可复现的 V6 原生构建记录、加载二进制 UUID/BuildTag 核验或完整硬件压力测试。不同时间点的累计计数器只有在驱动实例未重启、计数器未清零时才可直接相减。

### 连接与 Runtime 状态

| 属性/状态 | 用户提供结果 | 结论边界 |
|---|---|---|
| `Ath10kRecoveryPhase` | `ready` | Runtime 初始化阶段报告 ready |
| `Ath10kConnectionState` | `connected-wpa2` | 驱动报告 WPA2 已连接 |
| `Ath10kPortAuthorized` | `Yes` | 数据端口授权已打开 |
| `Ath10kWMIRuntimeActive` | `Yes` | WMI Runtime 活动 |
| `Ath10kWMIRuntimeStatus` | `active-msi-worker` | MSI worker 状态活动 |
| `Ath10kDMAQuarantine` | `No` | 该次采样未处于 DMA quarantine |
| `Ath10kRecoveryDetail` | `Firmware runtime is active; waiting for app scan/connect` | 连接后仍显示等待 App scan/connect，诊断文案未随连接态刷新；不据此判定连接失败 |

Restart 专用属性 `Ath10kRestartTerminationFailed`、`Ath10kRestartTerminationFailures` 在用户 grep 输出中未出现。它们属于按需发布的诊断属性；未出现不能证明失败注入路径已在真机触发或验证。`Ath10kPMTeardownSafe` 也未提供可判读值。

### DNS、IP 与 HTTPS

- `dig baidu.com`：`NOERROR`，返回 4 条 A 记录，查询耗时 7 ms；DNS 服务器显示为 `fe80::1%9#53`。域名解析已成功。
- 指定源地址 `192.168.1.8` 的 `curl -I https://www.baidu.com` 返回 `HTTP/1.1 200 OK`。这是成功的 HTTPS HEAD 请求；`Content-Length: 0` 与 HEAD 响应相符，不表示下载内容为空。
- 网关 `192.168.1.1` ping 观察到 3/3 响应；公网 IP `1.1.1.1` 观察到 2/2 响应。两次均由用户提前中断，样本较小，不作为长时丢包率结论。
- `ping google.com` 的 ICMP 请求超时，但此前已解析出域名 IP；这不构成 DNS 失败证据，也不能单凭 ICMP 超时认定 HTTPS 不通。

### 中国大陆 CDN 下载基线

用户明确要求后续测速不使用 Cloudflare，改用中国大陆地址。已记录一次学习强国下载 CDN 测试：

| 指标 | 结果 |
|---|---|
| URL 主机 | `wirelesscdn-download.xuexi.cn` |
| Remote IP | `111.123.54.61` |
| HTTP | `206 Partial Content` |
| 下载字节 | `52,428,800`（50 MiB） |
| 用时 | `168.466766 s` |
| 平均速度 | `311,211 B/s`（约 304 KiB/s，约 2.49 Mbps） |
| 结果 | 完整下载，无本次 curl 超时 |

这是单次 CDN 路径测速，不等于无线链路最大吞吐，也不能单独定位驱动、AP、运营商或 CDN 哪一段是瓶颈。之前 Cloudflare 的超时记录仅作历史背景，不纳入后续大陆网络性能基准。

### 驱动数据计数器：223 秒观察窗口

用户在 21:29:28 和 21:33:11（CST）提供两次 IORegistry 采样，间隔 223 秒。若期间驱动实例及计数器未重置，累计增量如下：

| 指标 | 21:29:28 | 21:33:11 | 增量 |
|---|---:|---:|---:|
| `Ath10kDataTxPackets` | 129,553 | 151,398 | +21,845 |
| `Ath10kDataTxBytes` | 19,654,648 | 21,179,910 | +1,525,262 |
| `Ath10kDataRxPackets` | 143,195 | 182,657 | +39,462 |
| `Ath10kDataRxBytes` | 134,013,420 | 188,982,543 | +54,969,123 |
| `Ath10kDataRxDropped` | 364 | 364 | 0 |
| `Ath10kRxDropReplay` | 244 | 244 | 0 |
| `Ath10kRxDropFirmwareDiscard` | 98 | 98 | 0 |
| `Ath10kRxDropPort` | 4 | 4 | 0 |
| `Ath10kDataTxErrors` | 0 | 0 | 0 |
| `Ath10kDataTxPending` | 0 | 0 | 0 |

该窗口内 TX/RX 计数持续增长，所列 RX 丢弃计数没有增加，TX Errors/Pending 保持 0。这是积极的运行证据，但采样不是严格隔离的单次下载前后实验；不能将全部 RX 字节归因于该 CDN 下载，也不能据此宣称长期压力测试通过。此前监控曾观察到 Replay 计数增长；本窗口内 Replay 增量为 0，故当前应继续观察而不是关闭或放宽 CCMP Replay Protection。

当前累计 RX Dropped=364，其中已列分类 Replay=244、FirmwareDiscard=98、Port=4，三项合计 346；尚有 18 次未由这三项分类解释，需在后续完整诊断中核对统计口径。

### 网络接口归属与统计待确认

`networksetup -listallhardwareports` 显示：`en1` 名称为 `802.11ac NIC`、MAC `20:0d:b0:34:69:d3`；`en2` 名称为 `Ethernet`、MAC `3c:a0:67:c7:91:1f`。此前 `ifconfig` 显示 `en2` 配有 `192.168.1.8`，默认路由也指向 `en2`。这些信息尚不足以证明 `en2` 就是 Ath10k 接口，必须通过 IORegistry 服务树及 MAC/BSD Name 对应关系确认。此前 `netstat -ibn` 的 en2 包计数与字节统计也存在不一致现象，暂不据此判断驱动统计缺陷。

**已确认（2026-12-12，IORegistry 服务树）**：

- `en2` **就是 Ath10k 接口**。父链为 `IOPCI2PCIBridge → PXSX@0 (IOPCIDevice) → Qualcomm Atheros QCA9377 (class Ath10kPCIDevice)`，其下同级发布 `Ath10kUserClient` 与 `en2 (IOEthernetInterface)`；MAC `3c:a0:67:c7:91:1f`，当前 IP `192.168.1.8`，默认路由指向 `en2`。`networksetup` 把它显示为 "Ethernet" 是因为驱动以 `IOEthernetInterface` 发布，不带 Wi-Fi 媒体类型，并非有线网卡。
- `en1` **与 Ath10k 无关**。父链为 `AppleUSBDevice "802.11ac NIC@14100000" → RtWlanU → en1`，是一个 Realtek USB Wi-Fi 网卡（RtWlanU 驱动）；MAC `20:0d:b0:34:69:d3`，当前 IP `192.168.1.9`，没有默认路由。
- 结论：此前"en2 名称为 Ethernet 故不能认定其为 Ath10k"的疑虑解除；默认路由与 `192.168.1.8` 源地址的下载测试确实经过 Ath10k（en2）。后续任何 Wi-Fi 吞吐或计数解读必须使用 `en2`，不能误用 `en1`。
- 仍待说明：`netstat -ibn` 中 en2 包/字节统计与驱动计数器口径差异未复核（用户已取消性能测试，此项不阻塞）。

### 当前真机验收状态

| 项目 | 状态 | 说明 |
|---|---|---|
| WPA2 连接与端口授权 | 已观察通过 | IORegistry 报告 `connected-wpa2` / `PortAuthorized=Yes` |
| WMI Runtime / MSI worker | 已观察通过 | Runtime Active，状态 `active-msi-worker` |
| DMA quarantine | 采样正常 | 该次为 `No`；不等于所有异常路径已验证 |
| DNS 解析 | 已观察通过 | 百度 DNS `NOERROR` |
| HTTPS | 已观察通过 | 百度 HEAD 请求 HTTP 200 |
| 中国大陆 CDN 下载 | 单次通过 | 50 MiB 完整，约 2.49 Mbps |
| TX/RX 持续活动 | 已观察 | 223 秒窗口计数增长，所列丢弃计数未增长 |
| en1/en2 与 Ath10k 映射 | **已确认** | en2（MAC 3c:a0:67:c7:91:1f）为 Ath10kPCIDevice QCA9377 发布的接口，默认路由所在；en1 为 Realtek USB 网卡 RtWlanU，与 Ath10k 无关 |
| 局域网双向吞吐 | 待测试 | 需先确认正确接口，再运行 iperf3 |
| 长时压力、上传、休眠唤醒 | 待测试 | 目前没有充分真机证据 |
| V6 原生构建/加载 UUID 对应 | 待确认 | V5 原生构建通过记录不能替代 V6 构建证明 |
| Restart 真实 terminate/rematch | 待测试 | Host 失败注入不等于真实 XNU/PCI 生命周期验证 |

### 下一步行动

1. 用 IORegistry 服务树和 MAC 地址确认 Ath10k 对应的 BSD 接口，解决 en1/en2 归属问题。
2. 在确认的 Ath10k 接口上运行中国大陆节点的可重复下载测试，并在严格隔离的窗口记录前后计数器；不再使用 Cloudflare 作为测速目标。
3. 在同一 LAN 的另一台设备运行 iperf3，分别测 TX 与反向 RX，分离无线链路和公网/CDN 路径。
4. 继续观察 Replay 与所有 RX drop 子分类增量；保持 CCMP Replay Protection，不因累计计数直接放宽安全检查。
5. 完成上述基线后再评估 AMPDU/AMSDU、RX batch 等性能参数；当前不改动已工作的连接、CCMP、TX/RX 核心路径。
6. 代码任务继续按 17、19、22、23 推进；18 先确认原仓库 CI 文件来源；11 维持暂缓。



## V7 更新（17、19、22、23）

基线：`Ath10kMac_review_fixed_v6_progress_updated.zip`。按用户确认，仅推进正式审查项 17、19、22、23。问题 18 等待原始仓库 Workflow；问题 11 继续暂缓。未修改 firmware、MacKernelSDK、监管数据库、Control ABI、驱动版本、BuildTag 或默认构建参数；未修改 CCMP Replay、WPA2、TX/RX 核心数据路径。

| 编号 | 当前代码状态 | 实施内容 | 验证边界 |
|---|---|---|---|
|17|已修|Makefile 增加 `-MMD -MP`；C/C++ 编译规则生成与对象对应的 `.d` 文件；`DEPS := $(OBJS:.o=.d)` 并 `-include $(DEPS)`。保留现有显式依赖和 firmware header 生成顺序；自动依赖覆盖新增/传递头文件，`-MP` 避免被删除头文件使 make 在依赖解析阶段立即失败。|静态检查和独立 make/clang++ fixture 通过：首次构建生成 depfile、修改头文件触发对象重编译、缺失头文件不会报 `No rule to make target`。Linux 环境未执行 macOS Kext 构建。|
|19|已修|新增 `ATH10K_LOG_RAW_AT(level, fmt, ...)`，保留原始格式字符串，同时统一经过 `ATH10K_DEBUG_LOG` 编译开关和 `ATH10K_DEBUG_LEVEL` 过滤。将 425 处直接内核 `IOLog` 调用迁移到该宏：Error 170、Warn 27、Info 162、Verbose 66；`src/kext/Ath10kDebug.hpp` 是唯一保留实际 `IOLog` 的封装位置。|日志开关测试覆盖 `DEBUG_LOG=0` 及 `DEBUG_LOG=1` 下 level 1/2/3，输出次数符合级别门控；静态检查确认无绕过封装的直接 `IOLog`。App 的 `NSLog` 不属于 Kext `DEBUG_LOG` 开关。|
|22|已修|Kext 连接生命周期事件统一使用 `Ath10kMac: [connection] <event>` 分类；App 唤醒连接相关日志使用 `Ath10kConnectivity: [connection] <event>`。覆盖 association、WPA2 port authorization、EAPOL、rollback、disconnect、CSA、peer/security indication、TX watchdog 和 wake scan。只规范事件标签，不改变状态机或日志字段语义。|新增日志命名契约测试检查所有关键事件标签；未执行 macOS unified log/真机采集验收。|
|23|已修|`Ath10kScanPlan.hpp` 新增基于相同 regulatory/mode/band/active 条件生成 planned mask、mask popcount、planned/visited 交集、coverage percent 和 complete helper。`WMIScanState` 保存本次 `plannedMask`；WMI channel-visit event 更新 `visitedMask`。新增 IORegistry：`Ath10kWMIScanPlannedMask`、`Ath10kWMIScanObservedPlannedMask`、`Ath10kWMIScanPlannedChannelCount`、`Ath10kWMIScanVisitedPlannedCount`、`Ath10kWMIScanCoveragePercent`、`Ath10kWMIScanCoverageComplete`、`Ath10kWMIScanCoverageStatus`。覆盖状态区分 not-started、pending、in-progress、complete、partial、failed、cancelled、no-legal-channels、not-planned。|WMI scan ASan/UBSan 测试覆盖 full/quick、2.4/5 GHz、active/passive mask 与现有 channel count 一致、越界/非计划 visited 不计入覆盖、部分/完整/失败/取消/无合法信道状态。`Ath10kWMIScanSucceeded` 与 coverage complete 保持独立；旧 `Ath10kWMIScanAllChannelsObserved` 仍表示固定物理信道表全覆盖，未改变旧语义。真实固件 channel event 行为仍需 macOS 真机确认。|

### V7 自动化验证结果

- `CXX=clang++ ATH10K_HOST_TEST_OPT=-O0 sh tests/run-review-fixes.sh`：PASS。9 个 C++ 专项目标 `app_wire`、`rx_pipeline`、`wmi_scan`、`network_rx`、`control`、`connection`、`fix085`、`regulatory`、`recovery` 全部通过 ASan/UBSan；App localization 4/4；Makefile dependencies 2/2；logging contract 2/2；scan coverage contract 3/3；DEBUG_LOG 四配置矩阵通过。Linux 跳过 macOS Foundation/Security `app_ssid`。
- `python3 -m unittest discover -s tests -p 'test_*.py' -v`：56 项中 55 项通过，1 项错误为原始 `.github/workflows/ath10kmac-release.yml` 不存在（问题 18）；未修改该测试、未创建伪造 workflow。`test_version_sync` 3/3 通过；版本检查改为识别新的日志封装调用，不改变产品版本。
- `CXX=clang++ sh tests/run-maintenance-tests.sh`：PM trace、station maintenance、CSA 三项通过；命令在 300 秒执行上限处被终止，后续目标未完成，故不宣称 maintenance suite 全部通过。
- 未运行完整 `tests/run-tests.sh` C++ 全套；未运行 V7 macOS Kext/App 原生构建、加载 UUID 校验或真机扫描覆盖属性检查。

### V7 文件范围

修改：`Makefile`、`src/kext/Ath10kDebug.hpp`、`src/kext/Ath10kPCIDevice.cpp`、`src/kext/Ath10kNetwork.cpp`、`src/kext/Ath10kUserClient.cpp`、`src/kext/Ath10kPower.cpp`、`src/kext/Ath10kScanPlan.hpp`、`src/kext/Ath10kWMI.hpp`、`app/Main.mm`、`tests/run-review-fixes.sh`、`tests/test_wmi_scan.cpp`、`tests/test_version_sync.py`。

新增：`tests/test_debug_log.cpp`、`tests/test_makefile_dependencies.py`、`tests/test_logging_contract.py`、`tests/test_scan_coverage_contract.py`、`REVIEW_V7_BATCH17_19_22_23.md`、`REVIEW_V7_TEST_RESULTS.txt`。

### 后续安排

1. 在 macOS 上运行 `make clean; make kext; make app`，检查 Kext 符号、加载 UUID/BuildTag，并确认 `DEBUG_LOG=0` 不输出 Kext 调试日志、`DEBUG_LOG=1` 与 `DEBUG_LEVEL` 行为符合预期。
2. 真机扫描后检查新增 `Ath10kWMIScan*Coverage*` 属性，分别验证 initial-fast、connected-fast、manual-full；覆盖率表示 firmware 上报的计划信道访问事件，不等同于发现 AP 数量。
3. ~~继续确认 en1/en2 与 Ath10k 的真实映射~~（2026-12-12 已确认：en2 为 Ath10k，en1 为 Realtek USB 网卡），完成 LAN 双向 iperf3 和中国大陆 CDN 重复测速。
4. 问题 18 等待真实原始 Workflow；问题 11 继续暂缓。V7 代码修复 21/23（91.3%），不代表最终发布验收完成。


Latest App layout follow-up: align Wi-Fi label leading edge and NSSwitch trailing edge to the existing native separator using a 12 pt horizontal inset. Separator item, row height, and switch size are unchanged. User confirmed macOS native build and visual acceptance on 2026-12-12.


## V8.5 状态栏点击区域收窄（最新）

- 针对实时下行速度开启时状态栏项目左右可点击空白过宽的问题，将 `_statusItem.length` 从 `display.size.width + 8` 调整为 `display.size.width`，取消额外 8 pt 的状态栏分配宽度。
- 该改动只收窄状态栏项目的分配/点击区域；不改变 14 pt Wi-Fi 图标、12 pt 速度文字、K/s/M/s/G/s 单位、组合图片内容及 RX 采样逻辑。
- 关闭速度显示时仍使用 `NSSquareStatusItemLength`，不改变纯 Wi-Fi 图标模式的方形 hit target。
- 定向回归：App 契约 16/16、本地化 4/4、版本同步 3/3、启动脚本权限 1/1，合计 24/24 通过。目标 macOS 原生构建及点击区域实测已由用户验收通过（2026-12-12）。

## 28 Keychain 真实返回码取证（2026-12-12，目标 Mac macOS 15.8.3 x86_64）

- 环境：已安装 App 为 `V8.5-app`、ad-hoc 签名、bundle ID `br.com.jonasw8.Ath10kConnectivity`；login keychain 中存在 `br.com.jonasw8.Ath10kConnectivity` 条目（acct `ace13`，2026-12-05 创建后修改）。
- App 自身诊断（统一日志 `process == "Ath10kConnectivity"`，5 天窗口）：
  - **写入路径稳定成功**：共 10 次 `keychain-update status=0`（17:56:54、18:02:36、18:13:26、18:26:02、18:38:02、18:46:14、18:51:19、18:57:51、20:16:50、20:29:18），从未出现非零返回。
  - **读取路径出现 `-128`，已确认为人工操作**：17:56、18:02、18:13、18:51、18:57 五个会话各出现 2 次 `keychain-read status=-128`（`errSecUserCanceled`）。用户已确认这是其**手动拒绝钥匙串读取授权弹窗**所致，属预期行为，不按缺陷处理，也不修改代码；随后手动输入密码并 `keychain-update status=0` 符合设计。
  - **当前 V8.5 构建读取成功**：20:16 与 20:29 两次启动无 read 错误日志，且 `auto-reconnect-start`（该分支要求读到非空密码）→ `connect-request result=0x0` → `link-authorized`，说明读取返回 `errSecSuccess`。
- 探针补充：同 bundle ID、同 ad-hoc 签名的诊断探针对同一 service 命名空间执行 SecItemAdd/SecItemUpdate/SecItemCopyMatching/SecItemDelete，返回码全部为 `errSecSuccess (0)`；对不存在的条目 delete 返回 `errSecItemNotFound (-25300)`，符合 `SSIDDeletionSucceeded` 既有判定。
- 根因结论：
  - V7 日志中的 secd `-34018` 为 secd 守护进程内部噪音，不是 App `SecItem*` API 的最终返回值，此点仍成立。
  - `-128` 是真实 API 返回码，语义为"钥匙串授权请求被取消"，来源已确认是用户手动拒绝弹窗；不是权限缺失（`errSecMissingEntitlement`），也不是条目不存在。
  - 用户拒绝读取时 App 回落手动输入密码、随后写入成功，这一降级路径工作正常，无需修复。
- 影响与结论：问题 28（凭据诊断）解决——诊断能区分 `0`、`-128`、`-25300` 等返回，且已验证各种返回下 App 行为符合设计；问题 16（删除路径）在探针下返回 `errSecSuccess`，`errSecItemNotFound` 亦被既有代码判为成功。自动重连免人工能力不受影响。
- 边界：真实"忘记网络"触发的 `keychain-delete` 未在日志中出现过（用户未执行该操作）；真实设备上未观察到 `-34018`。

## 01 自动重连认证绑定本机验证（2026-12-12，目标 Mac）

- 本机真实保存配置（`~/Library/Preferences/br.com.jonasw8.Ath10kConnectivity.plist`，最后写入 15:35:20）：3 条 version=1 记录，无旧 `Ath10kSavedNetworks` 数组，说明 V4 版本化迁移已在真机生效，旧字段已清除。
  - `铁塔之巅_5G`（15 字节，UTF-8）security=3（WPA2TKIPGroup），可用
  - `铁塔之巅`（12 字节，UTF-8）security=3，可用
  - `ace13`（5 字节，UTF-8）security=0（Unknown，旧配置无法证明认证类型），不可自动重连
- 用真实配置跑 01 的匹配逻辑（只读校验程序，不改动偏好）：两条 `铁塔之巅*` 仅在观测到 `WPA2TKIPGroup` 时匹配，观测到 Open 或 WPA2CCMP 时均不匹配；`ace13` 对任何观测类型都不匹配，自动重连直接跳过，符合"旧配置需人工确认"的设计。
- 真机运行证据：20:16 与 20:29 两次启动均出现 `auto-reconnect-start` → `connect-request result=0x0` → `link-authorized`；该分支要求 `matchesSavedSecurity` 精确相等才继续，因此实际 AP 的观测认证类型与保存值一致。驱动 `Ath10kConnectionCenterChannel=46`（5 GHz）与优先级第一的 `铁塔之巅_5G` 相符。
- 原生测试：本机 macOS 上 `app_wire`（5×5 认证组合矩阵、RSN 解析、strict match）与 `app_ssid`（版本化迁移、非法版本/类型降级为 Unknown、Keychain 查询）均以 ASan/UBSan 通过。
- 偏好文件未在 20:16/20:29 重写，是因为 `prioritizeSSID` 写入内容与既有首条记录相同，cfprefsd 未产生变更写盘，不表示未执行保存路径；同期 `keychain-update status=0` 证明保存路径已执行。
- 仍未覆盖的真实场景：同一 SSID 同时存在两种认证类型的 AP（需要可控 AP 或现有同名异构网络）；旧 Unknown 记录经用户手动连接后替换为具体类型的完整链路（需要实际连接 `ace13`）。

## 20/21 真机 STOP_SCAN 阶段性取证（2026-12-12，目标 Mac）

- 驱动 IORegistry 快照（最后一次 manual-full 扫描，generation=5）：`Ath10kWMIScanCancelRequested=Yes`、`StopSubmitted=Yes`、`StopConsumed=Yes`、`StopCreditReturned=Yes`、`CreditReturned=Yes`、`ChannelsCreditReturned=Yes`、`Terminal=Yes`、`Succeeded=No`、`Failed=No`、`CoverageStatus=cancelled`、`CoveragePercent=26`（planned 26 / visited 7）、`CancelElapsedMs=1`、`StopTimeoutMs=5000`、`TxDMAOwned=No`、`DMAQuarantine=No`。
- 结论一（20 所有权）：STOP 由扫描 worker 在自有 CE3 slot 上提交，`stopSubmitted → stopConsumed → stopCreditReturned` 全链路在真机完成；提交后 CE3 与 credit 归还，无 DMA quarantine，说明所有权隔离与释放路径有效。
- 结论二（21 超时）：`CancelElapsedMs=1` 远小于 `StopTimeoutMs=5000`，本次走的是正常 STOP 完成路径，**未触发超时分支**；超时路径需要固件异常行为才能构造，按既有约定不人为制造，仍保留为未验证。
- App 侧证据：2026-12-12 17:56–18:57 共 7 次 `[scan] cancel-terminal driver-cancelled=1 failed=0`。App 将该终态按"已取消"处理，清空勘测结果、不使用部分结果自动连接（`Main.mm` 2224–2244）。
- App 侧证据（两类）：
  - 2026-12-12 17:56–18:57 共 7 次 `[scan] cancel-terminal driver-cancelled=1 failed=0`（无 cancel-request，来源为 App 退出/UserClient 关闭时驱动取消未完成扫描，`Ath10kUserClient.cpp:148`）。
  - **2026-12-12 21:27 用户在设置页手动 Scan→Cancel 两次**：`cancel-request result=0x0` 后分别约 330 ms / 480 ms 出现 `cancel-terminal driver-cancelled=1 failed=0`。此为用户主动触发的完整 App→驱动→App 取消闭环，取消后驱动属性保持 `CoverageStatus=cancelled`、`Succeeded=No`、`TxDMAOwned=No`。
- 仍未验证：STOP 超时分支（本次 `CancelElapsedMs=1`，走正常完成路径；需固件异常场景，按约定不人为制造）；异常扫描恢复。

## V8.6-app：改密码后重连失败修复与测试重建基线（2026-12-12）

- **#16 真机收口**：用户手动忘记网络，日志 `keychain-delete status=0` 两次（21:38:40、21:40:54）；删除后 `keychain-read status=-25300` 符合预期；用新密码重连成功并 `keychain-add status=0`；随后 `keychain-update status=0`。CRUD 全生命周期在真实钥匙串闭环，问题 16 完全解决。
- **用户报告的缺陷**：AP 密码改变后，在连接界面输入新密码不能立即重连。日志取证：21:41:59、21:42:56 两次 `connect-request result=0xe00002c7`（kIOReturnBusy），第三次 21:43:13 成功。根因：旧链路 teardown 期间驱动对一切 Connect 返回 Busy（`Ath10kUserClient.cpp:196` "disconnect-active"），而 App 遇 Busy 即重置 supplicant、丢弃已备好的新密码连接状态，只能人工重试。
- **V8.6-app 修复（App only）**：`connect:` 遇 `kIOReturnBusy` 且 Status flag 64（disconnect 进行中）时，保留 supplicant 与 pending 状态，每 0.5 秒轮询（上限 60 次/30 秒），teardown 完成后自动重发 Connect 并进入正常连接流程；超时、驱动停止、Wi-Fi 关闭、wake 恢复、会话建立等分支均有明确退出与文案。新增 `[connection] connect-retry` 日志（不含秘密）。Kext、Firmware、SDK、ABI、版本不变；BuildTag `V8.6-app`。
- **#18 Release Workflow 解决（2026-12-12）**：确认 `.github/workflows/ath10kmac-release.yml` 已包含原仓库真实 Workflow（build/release、版本-标签校验、打包 checksum、SHA256、Release 发布），此前的"缺失"判断对应更早的源码包状态。按 `test_release_requires_host_regressions` 契约新增 `host-regression` 作业（ubuntu-24.04 + clang++，依次执行 `sh tests/run-tests.sh` 与 `sh tests/run-maintenance-tests.sh`），`build` 作业 `needs: host-regression`，`release` 保持 `needs: build` —— 发布经传递依赖被宿主回归门禁。YAML 语法校验通过；Python 全量 73/73 OK，历史上唯一失败的 release 门禁测试通过。正式代码审查修复计数更新为 **22/23（95.7%）**，唯一未修项为按用户决定暂缓的 #11。
- **测试基线重建**：提交 d6ca40a 将 Main.mm 重排为展开空格风格后，契约测试的紧凑锚点在 HEAD 上已全部失效（先于本次改动即失败）。已重建：`test_v8_app_contract.py` 与 `test_bootfix_b.py` 改为空格无关视图比较（字面量敏感断言保留原文），两处过期语义锚点同步到当前实现（标题 inset 12 pt、字号走 `kTextFontSize` 常量、零速率回退 `DownloadRateText(0.0)`）；`test_makefile_dependencies.py` 等待提高到 1 秒以适配粗时间戳文件系统。本机全量 Python 73 项 72 通过，唯一失败仍是 #18 缺失原始 Workflow。`app/Main.mm` 严格警告编译链接通过。
- **待验收**：V8.6-app 需 `make app` 原生构建（本工具环境 swift 图标步骤异常，不影响用户本机）并真机复测改密码场景：改密码 → 输入新密码点连接 → 应显示"正在完成上一次断开…"并自动连上。

## V8.7-app：扫描状态永久卡死修复（2026-12-12）

- **用户报告**：设置页扫描按钮一直显示"取消/转圈"超过 1 分钟，网络列表 loading 图标持续旋转，状态栏图标为 WiFi+感叹号；点连接提示"初始扫描尚未完成，请稍后再扫描"。
- **驱动侧取证（只读探针实测 Status/Info）**：`flags=0xe83` —— bit0 runtime=1、bit1 scan-done=**1**、bit10 network-enabled=1、`count=28`（28 个网络已扫完待读取）、无 disconnect 进行中、state=0x0；IORegistry `Ath10kWMIScanStatus="scan-completed"`、`Generation=21`、`Succeeded=Yes`、`CoveragePercent=100`，采样 6 秒无任何新扫描。**驱动 13 秒完成扫描后完全空闲，卡死纯粹在 App 侧。**
- **App 侧取证（`sample` 主线程 2 秒）**：5 次 tick 采样全部落在 `updateScanSpinner`→`updateStatusIcon` 组合（tick 早退分支），`animating` 块零命中 ⇒ `_failed=YES`；早退分支不调用 Status ⇒ `_scanInProgress` 的 60 秒兜底超时（tick L2790 区段）与 scan-done 消费永远不可达 ⇒ Cancel/转圈永续，唯一出路是重启 App。
- **根因**：tick 的 `if (!_driver || _failed)` 早退分支会冻结全部状态机兜底逻辑；而 `_failed=YES` 的三个直设点（`requestSafeAdapterRestartAt` 三次拒绝、`recoverAfterWake` 恢复超时、Info state 隔离区）都不清 `_scanInProgress`/`_scanCancelRequested`/`_waitingForInitialScan`（`fail:` L555 会清，这三处遗漏），且恢复超时与隔离区两条路径无日志，事前无法回溯。失败态与残留扫描态组合后形成永久卡死。
- **V8.7-app 修复（App only）**：(1) tick 早退分支在 `!_driver || _failed` 时一次性解除 `_scanInProgress/_scanCancelRequested/_waitingForInitialScan` 并把按钮复位为"Scan again"——无驱动或失败态下扫描永远不可能被消费，转圈没有意义；(2) `recoverAfterWake` 超时路径与隔离区路径补齐状态清理；(3) 三处关键路径补日志：`recovery-start heading=…`、`recovery-deadline restart-attempts=…`、`recovery-quarantine state=…`（均不含秘密），后续同类卡死可从统一日志直接定位入口。Kext、Firmware、SDK、ABI、版本不变；BuildTag `V8.7-app`。
- **测试**：新增契约 `test_tick_early_return_disarms_scan_states_and_failure_paths_log`（锚点唯一性已验证）；BuildTag 断言随升版更新；本机全量 Python **74/74 OK**；`app/Main.mm` 严格警告编译链接通过（仅既有废弃 API 告警）。
- **用户临时恢复方法（本次卡死会话）**：退出并重新启动 Ath10k Connectivity App 即可——驱动侧 28 个网络完好，重启后初始扫描立即消费 scan-done 标志并显示列表。
- **待验收**：V8.7-app 真机复测扫描流程；V8.6-app 改密码场景复测仍待做（可与本版本一并 `make app` 构建）。

## V8.8-app：保存网络连接失败自动引导重输密码（2026-12-12）

- **用户需求**：已保存网络的连接失败时，自动打开设置面板、选中该网络、让用户重新输入密码。
- **实现（App only）**：新增 `failConnection:ssid:security:`——先走 `fail:` 完成原有失败复位，随后仅当满足三个条件才引导重输：SS ID 非空、该网络在钥匙串有已保存密码（即"已保存网络"）、当前扫描列表里存在可选行。引导动作：通过现有 `selectNetworkForSSID:security:` 选中该网络行、清空密码框（不回填旧密码，避免用户误连旧口令）、`showWindow` 打开面板并聚焦密码框，状态文案"密码可能已更改 / 无法使用保存的密码连接 %@，请输入新密码后点击连接"。
- **接入点精确筛选**：仅 5 处连接域失败走 `failConnection:`——stage 0（WPA2 握手前被驱动终止）、stage 11（AP 拒绝/超时）、supplicant Fatal、EAPOL 15 秒超时、EAPOL 发送失败；驱动级失败（Lost communication、驱动停止、断开异常、密钥安装拒绝等 9 处）保持 `fail:`，避免误开面板。auto-reconnect 用保存密码连接时同样覆盖。
- **新增本地化 2 条**（en/zh-Hans）："Password may have changed"、"Could not connect to %@ with the saved password. Enter the new password, then click Connect."
- **测试**：新增契约 `test_saved_network_connect_failure_prompts_password_reentry`（含"驱动级失败不得路由到 failConnection"的反向断言与本地化覆盖检查）；BuildTag `V8.8-app`；全量 Python **75/75 OK**；严格警告编译 0 错误。
- **V8.8-app 真机验收（2026-12-12 用户实测）**：路由端改密码后 auto-reconnect 用旧密码失败 → 面板立即弹出（22:46:10 connect → 无 authorized → failConnection prompt）；用户输入新密码点连接 → **22:46:26 link-authorized + keychain-update status=0，连接成功**。V8.6 改密码重连与 V8.8 引导重输两项修复真机闭环。
- **V8.9-app 修正（用户反馈）**：输入新密码期间失败提示文案残留造成误解——该提示是失败时的静态文案，输入过程不会自动消失。修复：`_password.delegate = self` + `controlTextDidChange:`，开始输入时若标题为"Password may have changed"则清空提示正文（标题保留，其他状态文案不受影响）；`failConnection` 补 `connect-failed prompt=` 取证日志（此前无日志无法回溯）。Controller 声明补 `<NSTextFieldDelegate>`。BuildTag `V8.9-app`，Python 75/75 OK。
- **同时段旁证**：22:46:46、22:48:34 两次 connect-request 0x0 但无 link-authorized——路由器改密码期间 AP 继续踢客户端，属 AP 侧行为，非 App 缺陷。

## V8.10-app：AP 踢客户端场景不再误弹密码面板（2026-12-12）

- **用户复测反馈**：连接成功 → AP 改密码 → 设备被踢 → 面板弹出 → 输入新密码连接仍失败并再次弹密码面板。
- **日志取证（V8.9-app，PID 2276）**：22:55:22 auto-reconnect（旧密码）失败 → prompt=1；**22:55:37 用户输入新密码连接 → 22:55:40 link-authorized + keychain-update = 连接成功**（密码正确、V8.8 引导闭环再次验证）；**12 秒后 22:55:53 再次 connect-failed prompt=1**；22:56:08、22:56:26 两次重连均在约 1 秒内失败（prompt=1）。
- **驱动侧取证**：`LastDisconnectReason="management-tx-failed"`、`MLMESubtype=160`（Disassociation，AP 主动解除关联）、`MLMEReason=1`、`MLMEChannel=8`（2.4 GHz）、断开发生在 stage 4（auth）。结论：**AP 在改密码后于 2.4G 信道 8 反复踢客户端且随后不应答管理帧**——密码无误，属 AP/射频层问题（改密码触发无线状态不稳定是常见路由器行为）。
- **V8.10-app 修正（App only）**：stage 0 失败点区分错误类别——`management-tx-failed` / `management-response-timeout` / `ap-probe-timeout` 三类射频层错误改走普通 `fail:`（不弹密码面板，避免"密码明明是对的还被要求重输"的误导）；其余（authentication-rejected、association-rejected、EAPOL 超时等密码相关失败）保持 `failConnection:` 引导。BuildTag `V8.10-app`；新增契约 `test_stage0_rf_failures_do_not_open_password_prompt`；Python **76/76 OK**、编译 0 错误。
- **给用户的建议（AP 侧）**：重启路由器或其无线功能后再连 ace13（2.4G）；或先连 5GHz SSID（如铁塔之巅_5G）恢复网络。密码已确认正确且已写入钥匙串。

## V8.11-app：连接失败不再进入终态 + 授权判别密码提示（2026-12-12）

- **用户反馈**：AP 改密码踢客户端后，面板所有 WiFi 条目消失、启用开关被禁用——死 UI。
- **取证**：探针显示驱动完全健康（flags=0xe83、count=30、无断连），但 App 侧 23:05:40 最后一次 failConnection 后 UI 停在"Wi-Fi control unavailable"。根因：`failConnection` 走 `fail:` 置 `_failed=YES`（终态），tick 永久早退、菜单按不可用渲染（条目隐藏、开关禁用），只能手动 Retry Wi-Fi。**对驱动健康的连接域失败，终态设计错误。**
- **V8.11-app 修正（App only）**：
  1. `failConnection` 在 `fail:` 复位后置 `_failed=NO` 并重建菜单——连接域失败回到空闲态，条目与开关恢复，可直接重试；
  2. 密码提示判别改用 **`_authorized`**（读于 `fail:` 清除前）：曾到达 link-authorized 的会话被踢 = 密码曾正常工作，绝无密码问题 → 不弹重输面板；未授权过的关联失败（错误密码场景）→ 弹面板。替代 V8.10 的 error 字符串门控（该门控在 error="none" 的踢人场景失效，23:05:53/23:05:24 两次误弹 prompt=1 即证）；
  3. stage 0 统一走 `failConnection:`（移除 rf strcmp 分支）；日志升级为 `connect-failed prompt=%d authorized=%d`。
- **测试**：契约替换为 `test_connection_failure_is_not_terminal_and_prompt_respects_authorization`（终态反向断言 + 授权判别锚点）；BuildTag `V8.11-app`；Python **76/76 OK**、编译 0 错误。

## V8.12-app：被踢后自动重连信号最优已保存网络（2026-12-12）

- **用户需求**：AP 主动踢设备后，自动连接已保存网络中信号最好的一个；只有全部已保存网络不可用时才弹出设置面板。
- **实现（App only）**：
  1. `failConnection` 授权会话被踢分支（wasAuthorized）：复位 `_autoConnectAttempted`、置 `_kickRecoveryPending`、立即 `refresh:` 触发全新扫描——不弹密码面板（密码曾正常工作），不进终态；
  2. `loadNetworks` 自动重连改为**全量候选 + SNR 择优**（`BSSView.snr`，复用 networkData:isBetterThan: 的信号语义），取代原"按保存顺序取第一个"；状态文案改为"正在重新连接信号最好的已保存网络 %@…"；
  3. 全部不可用（`profiles.count` 且附近无任何已保存网络）且 `_kickRecoveryPending` 时：弹开设置面板交还用户控制，并停止本轮自动重连；找到候选或"需要人工确认"路径均清除 pending 标志。
- **注意**：自动重连受"记住密码并自动重连"开关与 `_manualDisconnect` 约束，手动断开不触发；被踢循环的节奏由扫描周期（约 13 秒）决定。
- **测试**：新增契约 `test_kick_recovery_reconnects_best_signal_before_panel`；BuildTag `V8.12-app`；Python **77/77 OK**、编译 0 错误。

## V8.13-app：已连接状态切换已保存网络失败修复（2026-12-12）

- **用户反馈**：已连接网络时，在已保存网络列表里手动连接另一个已保存 WiFi 不成功。
- **日志取证（V8.12-app）**：23:19:17 首次切换 disconnect-complete 后 23.6 秒才发出 connect（勉强成功）；23:21:48 第二次切换 disconnect-complete 后 **2.5 分钟无任何 connect-request**（驱动 stage=0 空闲）。根因：`disconnect:` 会取消在途扫描（cancel-terminal 日志），disconnect-complete 后的 `connect:` 撞上"初始扫描未完成"等 gate 静默返回，而 `_pendingSwitchSSID` 已被消费清除——切换意图永久丢失。
- **修复（App only）**：
  1. disconnect-complete 切换分支先查 Status 就绪性（bit2 扫描完成 + bit1024 网络可用）：就绪且目标在列表 → 直接连接；否则**保留切换意图**（重新写回 `_pendingSwitchSSID/Security/Password`）并触发 `refresh:` 新扫描；
  2. `loadNetworks` 新增挂起切换消费钩子（先于自动重连块，`!_disconnecting` 且 bit1024）：目标出现在新扫描列表后立即连接并置 `_autoConnectAttempted` 防止自动重连重复触发；目标不在列表则放弃意图落入正常自动重连。
- **顺带同步**：用户手动调整了速率文案（`"%.1fK/s"` 等去空格），契约字面量断言已跟随更新。
- **测试**：新增契约 `test_switch_intent_survives_cancelled_scan`；BuildTag `V8.13-app`；Python **78/78 OK**、编译 0 错误。

## V8.14-app：切换粘性优先（120 秒）（2026-12-12）

- **用户反馈**：wifi 切换已保存的网络还是不成功。
- **日志取证（V8.13-app，23:30 时间线）**：23:30:07 disconnect-request（切换）→ 23:30:08 disconnect-complete → 23:30:21 connect（V8.13 重 arm 生效）→ 23:30:24 authorized（**切换本身成功**）→ 23:30:27 link-down（3.5 秒后被 AP 踢）→ 23:30:45 auto-reconnect-start → 23:30:47 authorized。V8.12 的信号最优恢复把会话连回了**原网络**（切换目标被踢后信号未必最优），用户看到的是"切换失败"。与 ace13 AP 反复踢客户端的既有问题叠加。
- **修复（App only）**：新增 `_switchPreferredSSID` + `_switchPreferredUntil`（120 秒粘性）。两条切换连接路径（disconnect-complete 分支、loadNetworks 消费钩子）连接时置位；自动重连候选权重改为 `weight = preferredSSID 匹配 ? UINT32_MAX : snr`，粘性期间信号最优恢复优先落回用户指定的目标；消费后清除。日志增强 `auto-reconnect-start snr=%u switch=%d`。
- **测试**：契约 `test_kick_recovery_reconnects_best_signal_before_panel` 更新（权重锚点 + sticky ≥3）；BuildTag `V8.14-app`；Python **78/78 OK**、编译 0 错误。

## V8.15-app：切换快路径——断开即连、不等扫描（2026-12-12）

- **用户反馈**：wifi 切换速度为什么这么慢，断开重连不应该这么慢才对。
- **根因**：`disconnect:` 取消在途扫描（bit2 清零）→ disconnect-complete 切换分支必须等一轮**完整新扫描**（10 秒以上，V8.13 日志 13.6 秒）拿到目标 BSS 数据才能发起 connect。等待发生在扫描、而非连接本身。
- **修复（App only）**：
  1. 置切换意图时缓存目标 BSS 行数据 `_pendingSwitchRow`（断开前刚扫描的完整 wire 数据）；
  2. disconnect-complete 切换分支：扫描就绪且目标在列表 → 用最新数据连接；否则用缓存行直接连接（`connect:` 开头优先消费缓存行，跳过扫描列表依赖），新增 `switch-connect scan-ready=%d row-cached=%d` 日志；两者皆无才回写意图等扫描；
  3. loadNetworks 消费钩子同样加缓存行兜底（目标漏扫时仍可连接）；
  4. 驱动异常/重置两处清理点同步清缓存行，防止残留劫持后续手动连接。
- **测试**：新增契约 `test_switch_fast_path_skips_scan_after_disconnect`（缓存行置位/消费/兜底/清理 5 点断言）；`test_switch_intent_survives_cancelled_scan` 锚点更新；BuildTag `V8.15-app`；Python **79/79 OK**、编译 0 错误。

## V8.16-app：连接态手动扫描改用快速信道计划（2026-12-12）

- **用户提问**：wifi 扫描的时候会断网吗，能否实现不断网扫描。
- **取证结论**：驱动扫描设计本身不断网——UserClient scan 分支允许 Connected+portAuthorized 状态扫描并保留当前 BSS（`keepConnected`），固件 off-channel 扫描在 dwell 间隙回跳 home channel，链路保持关联；面板自动扫描连接态已走 connected-fast（`scan.index=2`，非 DFS 信道 + 150ms dwell）。**缺口**：手动点"Scan"（`refresh:`）无论连接与否都发 `index=0` 全信道 manual-full 扫描，连接态离线时长显著拉长，AP 丢 beacon 有踢人风险（ace13 类激进 AP 尤其可能）。
- **修复（App only）**：`refresh:` 按 Status bit4（link up）选择扫描模式——链路在则用 connected-fast 快速计划（DFS 信道本就不支持关联，覆盖不受损），链路不在才全信道扫描。
- **测试**：新增契约 `test_connected_refresh_scan_uses_fast_plan`；BuildTag `V8.16-app`；Python **80/80 OK**、编译 0 错误。

## V8.17-app：第二次切换失败——扫描取消残留标志阻塞连接（2026-12-12）

- **用户反馈**：第一次切换已保存网络成功，第二次切换失败。
- **根因（Kext）**：断开流程遇到在途扫描会取消它（`serviceDisconnect` L1199 置 `_wmiScan.cancelRequested` 并暂停断开直至取消完成），但 `serviceWMIScan` 的 transportComplete 分支**从不清除 `cancelRequested`**；UserClient Connect gate `connect-scan-not-ready` 拒绝任何带该残留标志的连接请求 → 被取消扫描后的断开一旦完成，后续 connect 永久被拒（直到某次新扫描重置状态）。第一次切换成功仅因当时恰无在途扫描（V8.16 后连接态自动/手动扫描更频繁，第二次点切换时扫描在途概率大增）。
- **修复（Kext）**：transportComplete 取消完成分支：`status` 如实置 `scan-cancelled` 后清除 `cancelRequested`。时序闭环：断开必等取消完成才推进 → disconnect-complete 时 completed=1、cancelRequested=0 → App 快路径与驱动 Connect gate 均通过。
- **测试**：`tests/test_wmi_scan.cpp` 取消完成断言追加 `!cancelRequested && status=="scan-cancelled"`，**通过**（沙箱内单测编译运行）；App 侧无改动，Python 80/80 OK。
- **真机验证方式**：连接态触发扫描后立即切换已保存网络两次以上；`Ath10kWMIScanStatus` 应为 `scan-cancelled` 而非残留取消标志，切换第二次也应成功。

## V8.18-app：切换连接 Busy 自愈 + 失败取证（2026-12-13）

- **用户反馈**：在已保存网络中切换其他网络不成功。真机日志（12:19 时间线）：第一次自动重连成功（snr=47 → authorized）→ 12:23:09 切换 disconnect → 12:23:10 disconnect-complete → `switch-connect scan-ready=1 row-cached=0`（快路径选中新数据）→ **`connect-request result=0xe00002c7`（kIOReturnBusy）**。App 端 Busy 重试条件（要求 Status flag 64 断开在途）不成立 → 直接失败。
- **取证受限**：内核驱动日志（IOLog）两次请求均为空，无法区分 L196 `disconnect-active` 拒绝与 work-loop 门控竞争；`reject`/`request-action-failed` 内核日志缺失。
- **修复（App only）**：
  1. **Busy 重试无条件化**：`connect:` 收到 `kIOReturnBusy` 一律进入 V8.6 重试路径（0.5 秒轮询上限 30 秒，flag64 清除后自动重发）——断开尾巴与瞬时门控竞争都能自愈；移除不再使用的 `driverDisconnectInProgress`；
  2. **失败取证下沉到 App 日志**：Busy 时记录 `connect-busy flags=0x%x disconnect=%d`；失败分支记录 `connect-failed result=0x%x flags=0x%x stage=%u`——不再依赖取不到的内核日志。
- **测试**：新增契约 `test_connect_busy_retry_covers_gate_contention`；BuildTag `V8.18-app`；Python **81/81 OK**、编译 0 错误。

## V8.19-app：configured-bss-not-found 根因取证 + 首版快照回滚（2026-12-13）

- **用户反馈**：V8.18 构建运行后，已保存网络中切换仍不成功。
- **取证**：IORegistry 残留 `Ath10kConnectionError="configured-bss-not-found"`（UserClient `validateBSSSelection` 在驱动 `_wmiBSS` 中找不到目标）+ App 日志 disconnect-complete 后快路径正常发起。根因链：切换 → disconnect 取消在途扫描 → **旧实现扫描发起时 `resetInPlace(_wmiBSS)` 清空缓存** → 取消的扫描永不产出条目 → 缓存空 → validateBSSSelection 找不到目标（V8.17 只修了标志残留，未修缓存被清）。本机即目标机：App `app-build=V8.18-app` 确认运行；kext 原安装路径不在 /Library/Extensions（mdfind 仅项目内副本），重载需 sudo。
- **修复（Kext，已被 V8.20 取代）**：首版采用扫描发起前备份/失败回滚 `_wmiBSS` 快照方案；单测通过后按用户提出的扫描生命周期规范重构为 V8.20 的 pending 列表方案，快照 ivar 已删除。
- **测试**：`test_wmi_scan.cpp`/`test_board_flow.cpp` 同步；Python 81/81 OK。

## V8.20-app：扫描生命周期改造——缓存列表跨扫描保留 + 渐进合并（2026-12-13）

- **用户规范（原文）**："在发起扫描时，不要清空已缓存的wifi列表，维护一个扫描中的wifi临时列表，网卡扫描到条目时，放入临时列表并按信号强度从高到低排序，同时检查缓存列表中是否存在扫描到的wifi条目，存在就更新，不存在就添加并按信号强度排序，在扫描完成时，将缓存列表清空后，将临时wifi列表覆盖到缓存列表并清理掉临时wifi列表"。
- **实现对照（Kext）**：
  1. 发起扫描不清缓存：UserClient scan 分支删除 `resetInPlace(_wmiBSS)`，改重置 `_wmiScanPending`（连接态 keepConnected 的当前 BSS 放入 pending 首位）；
  2. 扫到条目双写：`parseWMIInitResponse` 新增 `bssMerge` 参数，beacon 事件同时 `recordWMIBSS` 进 pending（本 sweep 收集）与 `_wmiBSS`（live cache）——record 既有语义即"按 BSSID 存在则更新 / 不存在则追加（满按 SNR 驱逐最弱）+ `sortBSSBySignal` 按信号强度降序"；
  3. 完成覆盖：transportComplete 正常完成 → `_wmiBSS=_wmiScanPending` 后清 pending；
  4. 取消/失败：只清 pending、保留 live cache（旧列表 ∪ 已收到的部分新条目）→ 根治 configured-bss-not-found。
- **实现对照（App）**：
  1. `refresh:` 发起扫描不再 `removeAllObjects/_networks removeAllItems/清密码`——缓存列表全程可见，输入不丢；
  2. tick 扫描中渐进刷新：`status.count > _lastScanResultCount` 时调 `loadNetworksProgressive:YES`（新增方法；扫描未完成时跳过 `!(st.flags&2)` bail 与 cancelled/failed 清空分支，菜单逐条出现）；
  3. 完成时仍由 `loadNetworks` 全量重建（临时列表覆盖语义一致）。
- **测试**：`test_wmi_scan.cpp` 重写为 pending 语义断言（取消保留 live cache、完成覆盖为新条目）通过；`test_kernel_stack.cpp` 断言改为"扫描发起只重置 pending、live cache 保留"；`test_control.cpp` mock 类补堆分配 `_wmiScanPending`；新增契约 `test_scan_keeps_cached_list_and_merges_progressively`；BuildTag `V8.19-app`；Python **82/82 OK**、编译 0 错误；`make kext` 符号检查通过、`make app` 构建运行确认 `app-build=V8.19-app`。
- **真机验收方式**：扫描进行中观察网络列表逐条出现且不清空；扫描取消（如切换断开）后列表保留旧条目；连续切换已保存网络 ≥2 次不再出现 configured-bss-not-found。

## V8.21-app：deauth 取证（AP reason=1）+ 授权前被踢不再弹密码面板（2026-12-13）

- **用户请求**：抓一次 deauth reason 确认踢人原因。
- **取证方法**：内核日志取不到，改用 IORegistry MLME 诊断（驱动 `receiveStationManagement` 收到 AP 发来的 Deauth/Disassoc 帧时记录）——后台每秒轮询 `Ath10kConnectionMLMEReason/Subtype/Channel/Count` + App 实时日志（`log stream`），用户复现两次。
- **取证结果**：两次事件指纹一致——**Deauthentication 帧（subtype 192）、Reason Code 1（Unspecified）、信道 8（2.4G）**，均在切换发起关联后 **<1 秒**到达、授权完成前打断 WPA 握手（`connect-failed prompt=1 authorized=0`，弹出了误导性密码面板）；下一轮连接（自动重连/手动）AP 即接受并稳定。Reason 1 + 快速重关联被踢 = AP 客户端表旧条目残留的典型行为（与 V8.10 取证的 reason=1/信道 8 吻合），AP 侧问题，App/驱动无法根治（路由器重启建议维持）。同一窗口内 6 次 connect 全部 `result=0x0`，无 Busy、无 configured-bss-not-found——V8.17–V8.20 切换连接修复真机生效确认。
- **修复（App only）**：授权前 AP 侧失败不再弹密码面板，直接进自愈重连：
  1. 新增 `IsAPKickError()`：识别驱动 AP 侧错误串（`ap-disconnected`、`authentication-rejected`、`association-rejected`、`peer-unmapped`、`vdev-start-rejected`、`management-tx-failed`、`management-response-timeout`、`ap-probe-timeout`）；
  2. `failConnection:` 增加 `apKick:` 参数：`apKick || wasAuthorized` 一律走 V8.12 踢人恢复（自动扫描 + 全量保存网络按 SNR 择优，切换粘性 120 秒保留 → 落回切换目标）；仅非 AP 错误且未授权才弹密码面板；
  3. tick stage 0/stage 11 失败路径按 `IsAPKickError(status.error)` 分类；supplicant/EAPOL 内部错误保持 `apKick:NO`（密码提示路径不变）；
  4. 失败日志扩展为 `connect-failed prompt=%d authorized=%d ap-kick=%d`。
- **测试**：新增契约 `test_ap_side_pre_auth_failure_retries_instead_of_password_panel`（8 错误串 + 参数门控 + 2 处分类调用点 + 恢复路径）；更新 `test_kick_recovery…`/`test_connection_failure…`/`test_saved_network_connect_failure…` 锚点；BuildTag `V8.20-app`；Python **83/83 OK**、编译 0 错误；App 已构建运行确认 `app-build=V8.20-app`。
- **真机验收方式**：复现切换被 AP 踢——不再弹密码面板，日志 `connect-failed ap-kick=1`，数秒内自动重连回切换目标。

## V8.22：Deauth 错误串被断开回滚擦除的竞态（Kext+App，2026-12-13）

- **用户反馈**：已保存网络切换仍"部分失败"，怀疑是切换时的扫描状态导致。
- **取证结论（扫描状态排除）**：V8.20-app 会话窗口内全部 `connect-request result=0x0`——无 `connect-scan-not-ready`、无 Busy，`Ath10kWMIScanCancelRequested=No`；扫描状态（含切换取消在途扫描后的 `scan-cancelled` 标签）不阻塞连接。
- **真机根因（错误上报竞态）**：13:39:48.857 失败 `connect-failed prompt=1 authorized=0 ap-kick=0`——V8.21 分类未识别；同会话 `Ath10kConnectionMLMECount=3` 证明第 3 个 Deauth(reason=1) 恰在该时刻到达。竞态链：Deauth → 驱动 `connectionFailure(s,"ap-disconnected")` → 同一瞬间的断开回滚 `resetDisconnected` wipe 整个连接状态（含 `s.error`）→ App 下次 Status 轮询只见 "none" → `IsAPKickError` 失效 → 误弹密码面板 → 用户 40 秒后手动点连接才恢复。
- **修复（Kext）**：`resetDisconnected` 保留 `s.error` 跨回滚（与 `diagnostics` 同样处理）；清理点已有——UserClient Connect 接受时 `s.error="none"`（L280），不会污染新会话。
- **修复（App）**：tick stage 0/stage 11 失败路径新增原始错误串日志 `connect-stage-failed stage=%u error=%s ap-kick=%d`（补取证缺口，本次因日志缺原始错误串而多绕一圈）。
- **测试**：`test_kernel_stack.cpp` 增加"错误串跨 resetDisconnected 保留"断言；契约新增 stage-failed 日志锚点；BuildTag `V8.21-app`；Python **83/83 OK**、`make kext` 符号检查通过。
- **真机验收方式**：sudo 重载新 kext（UUID 600AFBC1…）后复现切换被踢——应看到 `connect-stage-failed error=ap-disconnected` + `connect-failed ap-kick=1`，不弹面板、数秒自动重连。

## V8.23：操作优先级——连接主动抢占扫描（Kext only，2026-12-13）

- **用户方案**：断开优先级最高、连接次之，高优先级操作触发时直接中断在途低优先级操作；扫描被中断时清理临时列表且不触发缓存覆盖。
- **方案对照**：断开最高优先级与扫描取消清理语义**已实现**（L196 `disconnect-active` 拒绝一切 + 断开取消在途扫描；V8.20 取消分支清 `_wmiScanPending`、不覆盖 live cache）；唯一缺口是连接对扫描从"等待"（`connect-scan-not-ready` 拒绝）改为"抢占"。
- **实现（Kext）**：UserClient Connect 门控拆分——`failed`/`networkEnabled` 不满足仍 `connect-scan-not-ready` 拒绝；**扫描在途或取消挂起时：立即置 `_wmiScan.cancelRequested`（抢占）并返回 `kIOReturnBusy("connect-scan-preempted")`**。中断即时生效（几百 ms 的 STOP_SCAN 往返是固件物理下限，非重扫等待）；App 既有 V8.18 Busy 重试循环（0.5s 轮询）在扫描终态后自动重发连接，BSS 校验在合并后的完整缓存（旧 ∪ 已收）上执行。不改 App。
- **测试**：`test_control.cpp` 断言更新（cancel-pending → Busy）+ 新增在途扫描抢占断言（Busy + cancelRequested 置位）；Python **83/83 OK**、`make kext` 符号检查通过。
- **真机验收方式**：sudo 重载后，扫描进行中发起连接——日志应出现 `connect-request result=0xe00002c7` 后 0.5–1s 内 `connect-request result=0x0`（而非等待完整扫描 10s+）。

## V8.24-app：被踢后自动重连被渐进刷新过早消耗——自愈死因（App only，2026-12-13）

- **用户反馈**：AP 侧改密码踢设备后，设备没有按设计连接其他已保存网络。
- **取证（V8.21/V8.22 均生效）**：14:17:27.883 `connect-stage-failed error=ap-disconnected ap-kick=1`（错误串竞态修复生效）→ `connect-failed prompt=0 authorized=1 ap-kick=1`（不弹面板，踢人恢复启动）→ 14:17:28.460 `auto-reconnect-start snr=0 switch=1`（snr=0 是粘性权重的预期显示）→ **之后无任何 connect-request，设备停在断开态**。本次 AP 用 Disassociation(subtype 160) reason=1（非此前 Deauth 192）。
- **根因（V8.20 渐进刷新回归）**：扫描发起时 `_lastScanResultCount=0`，而 V8.20 保留了旧缓存 → 扫描后第一个 tick（~0.5s）`status.count > 0` 即触发 `loadNetworksProgressive:YES` → **渐进模式跑完了自动重连块**（本应只在扫描完成后跑）→ 用陈旧预扫描缓存选中粘性切换目标（14:17:04 切换的粘性 120s 窗口内）→ `connect:nil` → 在途扫描 `flags&2=0` → `connect:` 在"Still preparing"处**静默返回**（无日志）→ 但 `_autoConnectAttempted=YES` 已置位，本会话自动重连被永久禁用 → 设备闲置断开。
- **修复（App，四处）**：
  1. `loadNetworksProgressive:` 渐进模式重建列表与选中项后**提前返回**——连接决策（切换意图、自动重连）只在扫描完成的全量加载中执行；
  2. 扫描发起时 `_lastScanResultCount` 取预扫描缓存计数（refresh: 用 `st.count`，autoScanForPanel 用 `status.count`）——渐进刷新仅在扫描真正新增条目时触发，消除陈旧缓存导致的空转重绘；
  3. `connect:` "Still preparing" 静默分支补日志 `connect-stalled scan-not-complete flags=0x%x`；
  4. **候选排除重试（补全 V8.12 设计闭环）**：自动重连目标因密码类错误失败（未授权、非 AP 踢）时，不再直接弹面板——把失败目标加入 `_autoConnectExcluded` 并重新扫描重试其余保存网络（日志 `auto-reconnect-excluded total=%lu`，不含 SSID）；排除项不计入 nearby，全部候选试完才弹面板；授权成功或新一轮授权会话被踢时清空排除表。粘性优先目标=被改密码网络时，重试自然落到其他保存网络。
- **测试**：新增契约 `test_progressive_refresh_never_drives_connection_decisions` + `test_auto_reconnect_excludes_failed_target_before_panel`；更新渐进刷新契约（count 基线锚点）；BuildTag `V8.22-app`；Python **85/85 OK**、编译 0 错误、App 已构建运行确认。
- **真机验收方式**：AP 改密码踢设备（复现本次场景）——预期时间线：kick（authorized=1）→ 扫描 → auto-reconnect 尝试粘性目标 → `auto-reconnect-excluded total=1` → 再扫描 → 连上其他保存网络（`link-authorized`）；全部候选失效才弹面板。

## V8.25-app：手动连接密码错误必弹密码面板（App only，2026-12-13）

- **用户需求**：用户主动连接已保存的网络、密码不正确时，主动弹出 Wi-Fi 设置页让用户输入新密码。
- **缺陷判别**：V8.24 的候选排除重试以 `_autoConnectAttempted` 为触发条件，但该标志在手动连接时可能为残留 YES（自动重连成功后未清、部分静默路径未覆盖）→ 手动输错密码会被误判为自动重连失败、走排除重试而**不弹面板**。
- **修复（App）**：新增 `_connectFromRecovery` 精确归因——仅自动重连块在 `connect:nil` 前置 YES；failConnection 入口一次性消费（`fromRecovery` 局部变量 + 立即清零）；切换意图钩子（用户点击）置 NO；菜单按钮入口（`sender` 非空）置 NO；`link-authorized` 成功时清零。排除重试条件改为 `fromRecovery && ssid.length`——**用户手动连接失败永远走密码面板**（V8.11 既有"Password may have changed"路径），自动重连失败才排除重试。
- **测试**：契约 `test_auto_reconnect_excludes_failed_target_before_panel` 更新（fromRecovery 归因锚点 + 钩子/按钮/授权三处清理断言）；BuildTag `V8.23-app`；Python **85/85 OK**、编译 0 错误、App 已构建运行确认。
- **真机验收方式**：手动选择已保存网络、密码已变更——弹"Password may have changed"面板并聚焦密码框；自动重连遇到同类失败仍走排除重试不弹面板。

## V8.26：reason 15 密码指纹——AP 改密被踢不再误判为 AP 踢（Kext only，2026-12-13）

- **用户反馈**：ace13 AP 改密码后，设备端点击连接没有触发 Wi-Fi 设置面板。
- **取证（真机指纹）**：14:35:36 手动连接 → 14:35:40 `connect-stage-failed error=ap-disconnected ap-kick=1 prompt=0` → 误走踢人恢复；IORegistry **`MLMEReason=15`、Subtype=160（Disassociation）、信道 8**——802.11 reason 15 = "4-way Handshake timeout"，即 AP 收到 MIC 校验失败的 M2 后中断握手 = **密码错误的标准指纹**（与此前踢人事件的 reason 1 形成对照）。V8.24 排除重试链路本身工作正常（三次重试后连上其他保存网络），但分类错误导致面板未弹。
- **根因**：驱动 `receiveStationManagement` 把所有 Deauth/Disassoc 一律记 `ap-disconnected` → App `IsAPKickError` 命中 → 不弹面板。
- **修复（Kext）**：reason==15 的 deauth/disassoc 映射为新错误串 **`handshake-rejected`**（密码类，不在 `IsAPKickError` 集合内）→ App 走密码面板（手动）或排除重试（自动重连）；其余 reason 保持 `ap-disconnected`（踢人恢复）。
- **测试**：`test_reconnect_090.cpp` reason-15 断言更新为 `handshake-rejected` + 新增 reason-1 保持 `ap-disconnected` 断言；契约新增 `test_handshake_timeout_deauth_is_password_fingerprint`（源码锚点）+ App 契约断言 `handshake-rejected` 不在 AP 踢集合；Python **86/86 OK**、`make kext` 符号检查通过（新 UUID 33F6FD25…）。App 无改动（V8.23-app）。
- **真机验收方式**：sudo 重载后重复本次场景——手动连接改密的 ace13 → `connect-stage-failed error=handshake-rejected ap-kick=0` → 弹"Password may have changed"面板。

## V8.27-app：状态栏信号循环动画仅限连接中（App only，2026-12-13）

- **用户需求**：状态栏 Wi-Fi 图标此前"扫描中"和"连接中"均触发信号循环动画；将扫描中状态从动画命中移除，避免后台扫描被误读为"正在连接"。
- **修复（App）**：`updateStatusIcon` 与 `tick:` 两处 `animating` 判定移除 `_waitingForInitialScan` 与 `_scanInProgress`，保留 `_waitingForDriver`（驱动加载）与连接尝试（`_session && !_disconnecting && !connected/menuShowsConnected`）；扫描期间图标渲染稳态信号样式。
- **测试**：新增契约 `test_status_icon_animation_covers_connecting_only`（两处 animating 锚点 + 扫描状态反断言）；BuildTag `V8.24-app`；Python **87/87 OK**、App 已构建运行确认。驱动无改动。
- **真机验收方式**：刷新扫描时状态栏图标保持稳态（不循环）；点击连接时图标恢复循环动画直至授权完成。

## V8.28-app：密码面板授权成功后自动关闭（App only，2026-12-13）

- **用户需求**：已保存网络 AP 侧改密码后，用户端再次连接成功弹出 Wi-Fi 设置面板；输入新密码连接成功后，自动将面板关闭。
- **实现（App）**：新增 `_promptPanelOpen` 归因标志（与 `_connectFromRecovery` 同构：置位 → 消费 → 成功清理）：
  1. `failConnection:` 密码重输提示弹出面板（`showWindow:nil`）时置 YES——只有驱动归因的"密码可能已变更"面板带此标记；
  2. `showWindow:` 用户手动打开（sender 非空，如状态栏按钮）清归因——用户手动打开的面板永远不会被连接流程关闭；
  3. `link-authorized` 授权成功站点：归因面板 `_promptPanelOpen=NO` + `orderOut:nil` 自闭；非归因面板（用户手动打开）不受影响。
- **测试**：新增契约 `test_password_prompt_panel_closes_on_authorization`（failConnection 尾部置位锚点、showWindow 清归因锚点、授权自闭三行锚点）；BuildTag `V8.25-app`；Python **88/88 OK**、`make app` 构建成功、App 已重启确认 `app-build=V8.25-app`。驱动无改动、无需重载 kext。
- **真机验收方式**：连接已改密码的保存网络 → "Password may have changed" 面板弹出 → 输入新密码点连接 → `link-authorized` 后面板自动收起；对照：手动从状态栏打开设置面板再连接成功，面板保持打开。

## V8.29-app：踢人恢复改用缓存行立即重连，消除两段 14 秒扫描等待（App only，2026-12-13）

- **用户反馈**：AP 侧修改连接中的 Wi-Fi 密码后，状态栏图标变灰色条（连接中循环动画），且没有立马连接信号最好的已保存网络。
- **日志取证（15:06:35–15:07:09）**：分类链路全部生效——`error=ap-disconnected ap-kick=1`（踢）→ `handshake-rejected ap-kick=0`（V8.26 密码指纹）→ `auto-reconnect-excluded total=1`（排除重试）→ `link-authorized`（连上其他保存网络）。但总耗时 **34 秒**：kick → 第一轮重连 14s（等全扫描）→ 密码指纹失败 4.4s → 排除重试又等 14s（第二轮全扫描）→ 2s 连上。两段 14 秒均为纯浪费——排除重试时缓存里已有刚扫到的次优候选。
- **修复（App）**：把 loadNetworks 的"选最优保存网络并连接"决策块抽为 `connectBestSavedNetwork:`（基于最近一次扫描的缓存行），踢人恢复与排除重试均直接走缓存：
  1. 踢人分支（`wasAuthorized||apKick`）：先尝试缓存重连（`connectBestSavedNetwork:NO`，不弹面板）；`_kickCacheRetryDone` 守卫——缓存尝试也失败（目标消失等）则下一次踢类失败回退全扫描，防循环；
  2. 排除重试分支（密码类失败）：直接从同一份缓存行连下一候选，不再触发刷新扫描；候选耗尽由 exhaustedUI 路径弹面板（与扫描路径一致）；
  3. `link-authorized` 与回退刷新路径清 `_kickCacheRetryDone`；有挂起切换意图（`_pendingSwitchSSID`）时不走缓存重试，交给 loadNetworks 钩子。
- **预期时间线**：kick → 缓存立即重连（~2s）→ `handshake-rejected`（~4.5s）→ 缓存连下一候选（~2s）→ `link-authorized`——**约 8–9 秒**（原 34 秒）。若缓存目标真的消失，失败也只多花一次尝试即回退扫描。
- **测试**：新增契约 `test_kick_recovery_retries_from_cached_rows_before_rescanning`（缓存重试守卫/回退/标志清理三组锚点）；更新既有 kick 分支切分锚点（分支现含嵌套大括号）与排除分支断言；BuildTag `V8.26-app`；Python **89/89 OK**、App 已构建运行确认。驱动无改动。
- **真机验收方式**：重复 AP 改密码场景——被踢后应在数秒内连上其他保存网络（日志：kick → `auto-reconnect-start` 间隔 <2s → `handshake-rejected` → 下一次 `auto-reconnect-start` 间隔 <1s）；"灰色条"循环动画窗口同步缩短。

## V8.30：切换后 WMI 运行态终止的取证增强（Kext+App，2026-12-13）

- **用户反馈**：切换网络后出现 Wi-Fi 设置不可用状态（开关行禁用、"网卡未激活"提示）。
- **日志取证（15:17:25–15:17:52）**：切换本身成功——disconnect → 快速路径 connect → 15:17:28.9 `link-authorized`；**3.5s 后** 15:17:32.4 `link-down`；再 1.5s 后 15:17:33.9 `recovery-start heading=Wi-Fi 网卡未激活`（Status flags bit0=`_wmiLive.active`=0，即驱动 WMI 运行态已自我终止 `endWMIRuntime`）→ App 受限自动恢复重启适配器（15:17:34 restart-request）→ 15:17:49 重连 → 15:17:52 授权恢复。不可用窗口约 **19 秒**，属设计内恢复行为。
- **根因盲区**：`endWMIRuntime(reason)` 的 reason 只写内核日志（本机取不到）且适配器重启后实例重建即覆盖——本次事故的运行态终止原因（如 irq-unmask 失败、timer 失败、固件异常）无法追溯。
- **修复（Kext）**：停止原因存入 kext 文件级静态 `g_wmiRuntimeLastStopReason`（跨设备实例重建保留），发布为 IORegistry 属性 `Ath10kWMIRuntimeLastStopReason`——下次事故可直接从 IORegistry 取证。
- **修复（App）**：`beginRecoveryWithHeading:` 在发起重启前读取仍存活的 `Ath10kWMIRuntimeStatus` 属性并写入恢复日志：`recovery-start heading=%@ runtime=%@`——App 日志即含驱动停止原因，无需内核日志。
- **测试**：契约 `test_recovery_start_captures_runtime_stop_reason`（App）+ `test_wmi_runtime_stop_reason_survives_device_restart`（Kext 源码锚点）；Python **91/91 OK**、`make kext` 符号检查通过、App 已构建运行确认（V8.27-app）。Kext 新构建**需 sudo 重载**后生效。
- **真机验收方式**：sudo 重载后复现切换场景——若运行态再次终止，App 日志 `recovery-start ... runtime=<reason>` 直接给出原因；IORegistry `Ath10kWMIRuntimeLastStopReason` 在重启后仍保留上次原因。

## V8.31 取证：ace13 开启 Wi-Fi 6 后的连接参数核查（无代码改动，2026-12-13）

- **用户反馈**：ace13 开启 Wi-Fi 6 协议，检查设备端连接参数是否正常（当前测试无堵点）。
- **取证（IORegistry）**：连接健康——`connected-wpa2`、信道 157（5G DFS）、40MHz、Short GI、WMM/AMPDU64/AMSDU3、RX/TX 150Mbps（HT40-1SS MCS7 顶格）、Error=none、回滚 0。
- **结论：VHT 被正确拒绝，属兼容行为非缺陷**——`PHYReason="vht-basic-requires-more-streams"`：ace13 开 ax 后 VHT Basic MCS Map（0xFFFA）对 NSS1/NSS2 都强制 MCS9（`BasicRequiredNSS=2`），QCA9377 单射频链无法满足第二流强制要求 → 驱动按 Ath10kConnection.hpp 基本率校验拒绝 VHT、回落 HT40-1SS；即使 AP 开 80MHz 也不变。QCA9377 为 Wi-Fi 5 硬件，ax 本身不可用；11n 客户端与 ax AP 共存正常。若要 ac 速率需路由器侧关闭 Wi-Fi 6 或降低强制 MCS，设备端无需改动。

## V8.32：不支持加密的 BSS 条目记录期直接丢弃（Kext only，2026-12-13）

- **用户需求**：针对不支持的加密方式的 Wi-Fi 条目，不要进入缓存列表以及临时列表，直接丢弃。
- **实现（Kext）**：`recordWMIBSS`（[Ath10kBSS.hpp](src/kext/Ath10kBSS.hpp)）在隐藏 SSID 丢弃点之后新增安全过滤——与 `validateBSSSelection` 的接受规则完全一致：
  - 开放网络（无 privacy 位、无 RSN/WPA IE）→ 保留；
  - WPA2-Personal（privacy + `supportsWPA2`：CCMP/TKIP 组密钥、PSK AKM、无强制 PMF）→ 保留；
  - 其余（WPA3、企业、强制 PMF、TKIP pairwise、WPA1、损坏 RSN）→ `unsupportedDropped` 计数 + `unsupported-security-dropped` 日志（不含 SSID），**不入任何列表**。
- **覆盖面**：`recordWMIBSS` 是三个去向的唯一入口——live 缓存 `_wmiBSS`、临时扫描列表 `_wmiScanPending`、连接态扫描合并 `bssMerge`——单点过滤全覆盖；不支持的条目从此不会出现在扫描结果、UI 列表、自动重连候选或连接决策中。纵深防御不变：`validateBSSSelection`、密钥安装、RX fail-closed 三层拦截保留。
- **取证**：IORegistry 新增 `Ath10kBSSUnsupportedDropped` 计数器。
- **测试**：`test_wmi_bss.cpp` 标准 beacon 夹具改为有效 WPA2 RSN（原为 version-only 无效 RSN，在新过滤下会被正确丢弃）+ 新增两断言块（无效 RSN 丢弃 / 开放网络保留）；契约新增 `test_unsupported_security_never_enters_bss_caches`；Python **92/92 OK**、`make kext` 符号检查通过。~~**需 sudo 重载生效**~~ **已于 2026-12-13 部署并重启生效**（IORegistry 取证：`Ath10kBSSUnsupportedDropped`、`Ath10kWMIRuntimeLastStopReason` 等新属性存在，DriverVersion 1.0.0 / BootFix-B.3b，固件已启动）。
- **真机验收方式**：sudo 重载后扫描含 WPA3/企业网络的环境——这些网络不再出现在菜单列表；IORegistry `Ath10kBSSUnsupportedDropped` 随扫描增长；ace13（WPA2 混合模式）等可用网络不受影响。

## V8.33：问题 #11 RX Reorder 预算整理与专项测试（测试 only，2026-12-13）

- **用户需求**：整理 11 号任务，编写脚本直接测试。
- **问题 #11 整理**（原判 P3、按用户决定暂缓优化）：主机侧 RX 重排缓冲的**内存预算**——生产实现 `Ath10k::RXReorder`（[Ath10kRX.hpp](src/kext/Ath10kRX.hpp)）实际预算规则为：全局 `held` 上限 **128 个克隆批次**（超出即 `overflow` 计数 + Allocation 丢弃）、64 会话 × BA 窗口槽位（≤63/会话）、100ms 空洞超时 poll 释放、DELBA/代际变更/换钥三条销毁路径。原"暂缓"针对**不为吞吐优化盲目改动预算参数**，不是安全缺陷；本次不做参数改动，只补专项验证。
- **专项测试**：新增 [tests/test_reorder_011.cpp](tests/test_reorder_011.cpp)（直接驱动生产 `RXReorder`，沿用 fix085 夹具）+ 独立脚本 [tests/run-reorder-011.sh](tests/run-reorder-011.sh)（ASan/UBSan），并注册进 `run-tests.sh` 回归循环。覆盖 8 项断言块：
  1. 预算上限：3×63 槽位达到 held=128，第 129 个 hold 触发 `overflow` + `rxReasons[Allocation]`，held 不变；
  2. in-order 直通（delta 0）不消耗预算且立即连续释放；
  3. 混合流不变量：每步 `held==Σpending`、`queued==held+released`、held≤128；
  4. 超时释放：100ms 前不动、到点跳洞按序释放一次（timeouts/holes 计数），二次 poll 不重复；
  5. DELBA（窗口清零）按序排干并遗忘会话；
  6. BA 代际变更：旧代帧销毁不释放、从新 startSeq 重初始化、后续按序补齐；
  7. 换钥 `discardForKeyChange`：明文帧销毁不释放、BA 会话保留、gap 计时器清零；`step` 无条件推进 head——首步越过原 head 空槽 + 逐丢弃步推进，丢弃 seq 1..30（head=0 起）后 head=31，新纪元从推进后的 head 继续（seq 31 直通释放），旧纪元 seq 5 重放按 `distance(5,32)=4073≥2048` 判 late 丢弃（防 rekey 后重放）；
  8. 迟到（≥2048）与槽位重复不消耗预算；远端帧（seq 70，delta 70≥窗口 64）触发 `while(delta>=window)step` 推窗：head 0→7 途中按序释放 seq 1..6（空槽 0 计 holes），新帧落入刚腾空的槽 6；第 4 会话在预算满时初始化但 pending=0。
- **调试与最终证据**：初版测试存在两处测试侧逻辑错误（非生产缺陷），均已按生产语义修正——① keyChangeDiscards 误假设 discardForKeyChange 保留 head 位置，实际 `step` 无条件推进 head（见断言块 7）；② perSessionBounds 曾填 3×63=189 槽却断言 `overflow==0`（数学不可能），改为 63+63+2 凑满 128。另记录假阳性教训：一次脚本运行显示 exit=0 但无可见输出（工具捕获问题），以直接编译运行 + 可见通过输出为准。最终证据：直接编译运行与 `tests/run-reorder-011.sh` 均打印完整通过行（ASan/UBSan、`-Werror`）；Python 全量 **92/92 OK**。
- **结果**：生产代码**零改动**，#11 **正式关闭（2026-12-13）**——按用户决定不做预算优化改动，预算行为已由专项测试锚定，未来任何预算参数调整都有回归基线。

## V8.34：真机菜单点击竞态修复（App only，2026-12-13）

- **用户报告**：点击附近网络条目，第一次很长时间才弹出 Wi-Fi 面板，第二次点击完全无响应。
- **部署取证**：新 kext 已确认加载（`Ath10kWMIRuntimeLastStopReason`、`Ath10kBSSUnsupportedDropped` 等新属性存在，DriverVersion 1.0.0 / BootFix-B.3b，固件 HTC ready / HTT 3.56）。运行中 App 为当日 16:49 构建二进制（含 V8.29+ 特性），BuildTag 字符串仍为 `V8.27-app`（build-connectivity.sh 未随迭代更新，契约测试锚定该值，维持不动）。
- **根因（第二次点击无响应，日志实证）**：菜单每次打开 `menuWillOpen` 触发 `autoScanForPanel`（2s 节流）；扫描在菜单仍被跟踪时完成后 `loadNetworks` 整体替换 `_rows` 对象并重建菜单模型，但用户眼前的菜单窗口仍渲染旧 item 实例——点击命中的 representedObject 已不在新 `_rows` 中，`selectNetworkFromMenu` 的指针身份守卫 `[_rows indexOfObjectIdenticalTo:data] == NSNotFound` **静默 return**（无日志、无面板）。证据：16:58:20.237 AppKit `sendAction:` 已触发但无任何 `[connection]` 日志。
- **第一次"很长时间"的解释**：面板实际在成功点击后 1 秒内即 ordered front（16:57:28.083）；此前 16:57:08 / 16:57:18 两次开菜单无动作日志，疑似同一竞态吞掉点击；成功点击后用户输入密码 10.9s + 无缓存密码连接尝试 6.5s（`connect-stage-failed stage=0 error=handshake-rejected`）才得到失败反馈。
- **修复**（[Main.mm](app/Main.mm) `selectNetworkFromMenu`）：指针身份不匹配时按 SSID + 安全类型对当前 `_rows` 重新解析行（`rowIndexForSSID`），仅当目标网络已从新扫描消失才不响应；修复后旧菜单实例的点击在任何扫描竞态下都能落到正确行。`-Werror` 编译通过。
- **测试**：契约新增 `test_menu_row_click_survives_auto_scan_row_refresh`；按用户手动调整的 `DownloadRateText` 新格式（<10KB/s 一位小数、K 整数、M/G 两位小数，阈值不变）同步更新 `test_rates_opt_in_and_driver_specific` 锚点。Python 全量 **93/93 OK**。Kext、Firmware、ABI 不变。**需用户重新构建部署 App 生效**。
- **待确认**：`handshake-rejected` 发生在用户输入密码后的连接尝试（stage 0 认证被拒）——若密码确实正确，需进一步取证（AP 侧 MAC 过滤 / WPA3 transition 强制 SAE / 漫游抑制）。

## V8.35：BuildTag 全面移除 + 宿主回归套件修复（2026-12-13）

- **用户决定**：BuildTag 属临时性标记，全部移除；后续构建一律以 Info.plist 版本号（当前 1.0.0）判断构建版本，不再生成任何 BuildTag。
- **移除清单**：
  1. Kext：[Ath10kPCIDevice.cpp](src/kext/Ath10kPCIDevice.cpp) 删除 `setProperty("Ath10kBuildTag", "BootFix-B.3b")`；13 处 `BootFix-B.3b` 日志字符串全部清除（启动日志保留 `start v1.0.0`）；IORegistry 不再有 `Ath10kBuildTag` 属性（`Ath10kDriverVersion` 1.0.0 保留）。
  2. App：[Main.mm](app/Main.mm) 启动日志 `app-build=V8.27-app` 改为 `app-version=<CFBundleShortVersionString>`；[build-connectivity.sh](scripts/build-connectivity.sh) Info.plist 删除 `Ath10kAppBuildTag` key。
  3. 工具：[pm-trace.py](scripts/pm-trace.py) 属性解析正则移除 `BuildTag` 分支。
- **测试锚点同步**：`test_bootfix.py` 改为反向断言（源码中不得再出现 `Ath10kBuildTag` / `BootFix-B.3b`，且保留 `start v1.0.0`）；`test_v8_app_contract.py` 两处 `V8.27-app` 断言改为"构建脚本不得含 `Ath10kAppBuildTag`、必须含版本号 key"。
- **宿主回归套件修复（既有破损，非本次引入）**：`run-tests.sh` 此前在 `test_wake` 处编译中断，其后目标长期未被验证。本轮逐项修复 6 个测试文件——`test_wake/power/pll/target_init_irq/board_flow/pll` 系列删除失效的本地 `IOLog` 桩并引入自包含 `Ath10kDebug.hpp`（宿主分支日志宏为 no-op）；`test_irq_fallback.cpp` 补 `Ath10kDebug.hpp`；4 个引用 `wmi_runtime_methods.inc` 的测试补 V8.30 引入的 `g_wmiRuntimeLastStopReason` 全局定义。根因均为过去迭代向被抽取生产区间加入日志调用/全局而未同步宿主 mock。
- **验证**：`make kext` 符号检查通过；App `-Werror` 编译通过；Python 全量 93/93 OK；`run-tests.sh` C++ 宿主回归修复后重跑（结果见下）。
- **注意**：当前 IORegistry 取证口径改为 `Ath10kDriverVersion="1.0.0"` + `Ath10kWMIRuntimeLastStopReason` 等，`Ath10kBuildTag` 属性自本版起不存在；已部署驱动（BootFix-B.3b 时代构建）在下次重载后才会消失该属性。
