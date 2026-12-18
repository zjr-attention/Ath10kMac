# Ath10kMac 代码审查报告

- 审查日期：2026-12-15
- 最近更新：2026-12-19（完成 R34、确认接受 R01 残留风险与真机检查）
- 审查范围：`src/`、`app/`、`scripts/`、`Makefile`、`templates/`、`.github/`、`.gitmodules`
- 未审查（按要求跳过）：`firmware/`、`build/`；固件数据头 `Ath10kPayload.hpp` 为约 10.9 MB 生成数据，只审查其访问接口
- 状态：已包含 2026-12-17 至 2026-12-18 的修复记录；文末为最新 App 交互、排版与网络测速审查结论

严重度定义：严重＝可被远程/低权限利用并造成内核或凭据失守；高＝明确的权限或供应链缺口；中＝可利用或明显降低可靠性、需要修复；低＝健壮性/可维护性/合规隐患。

---

## A. 权限与认证边界

### R01 高｜控制端口只要求"本地会话用户"，且无代码签名校验
- 位置：`src/kext/Ath10kUserClient.cpp:11`、`:64-65`
- 事实：`clientHasPrivilege(task, kIOClientPrivilegeLocalUser)` 即"登录在本地控制台的用户"，非管理员。该端口暴露 `Scan/Connect/ReceiveEAPOL/SendEAPOL/InstallKeys/Rekey*/Authorize/Disconnect/Restart`（`:465-551`）。
- 问题：任意本地会话内的进程（含以当前用户身份运行的恶意软件）打开 `clientType 0xa7100057` 即可读取全部 EAPOL 帧（ANonce/SNonce/MIC，可离线字典破解当前网络 PSK）、向固件写入任意 TK/GTK、打开受控端口、注入 802.11 帧。端口未校验客户端进程的签名/entitlement。
- 影响：本机低权限进程即可窃取网络凭据并绕过系统 Wi-Fi 权限模型。
- 建议：叠加代码签名（team/bundle id）或 entitlement 校验；至少把破坏性操作（InstallKeys/Authorize/Restart）绑定到发起 Connect 的同一进程并保留现有 `current_task() == openingTask` 检查。

### R02 中｜四次握手的密码学校验完全在用户态，kext 无任何绑定
- 位置：`src/kext/Ath10kUserClient.cpp:533-557`；`src/kext/Ath10kNetwork.cpp:1147-1164`
- 问题：`InstallKeys` 只校验长度/`groupCipher`/索引形状；`Authorize` 只要求"上一次 EAPOL 发送成功且完成"，不校验发出的是否 M4、也不校验 M3 的 MIC/Replay/Nonce。supplicant 全部实现于 `src/shared/Ath10kSupplicant.hpp`（用户态）。
- 影响：R01 的任何突破都会直接升级为"无需口令即可安装密钥并打开端口"；kext 无法发现握手被跳过或伪造。
- 建议：至少让内核侧维护 EAPOL Replay Counter 单调性并要求 `securityPhase` 只能由"已验证 M3"推进（可由用户态提交 MIC 校验通过凭证 + 序号）；或在 kext 内实现 M3 校验。

### R03 中｜GTK 索引 0 被放行，与 pairwise 槽位冲突
- 位置：`src/kext/Ath10kUserClient.cpp:497`、`:534`（判据为 `r.data[49] > 3`）
- 问题：802.11 中 key index 0 保留给 pairwise key，GTK 只能是 1–3。当前 `InstallKeys/RekeyGroup/RekeyPair` 都接受 0。
- 影响：组密钥可写入与单播相同的槽位，RX 侧 KeyID 判定无法再区分单播/组播，削弱密钥域隔离。
- 建议：统一改为 `r.data[49] >= 1 && r.data[49] <= 3`。

### R04 中｜组播重密钥载荷的 TK 字段恒为全 0（隐式契约）
- 位置：`src/shared/Ath10kSupplicant.hpp:320`（`copy(keys, candidate, keyPayloadLength)`，GTK 路径未填 TK）；对端 `src/kext/Ath10kUserClient.cpp:513`（`bcopy(r.data, s.temporalKey, 16)` 对 Rekey 同样执行）
- 问题：GTK 重密钥时发送给内核的 56 字节中 TK 全为 0。当前之所以无害，仅因内核按 `s.securityPhase = pair ? 1 : 2`（`:521`）跳过阶段 1，且阶段 2 结束后 `wipe(s.temporalKey)`（`Ath10kNetwork.cpp:1136-1138`）。
- 影响：阶段机或复用路径一旦调整，就会把全 0 的配对密钥装进固件（断链 + 单播机密性失效）。
- 建议：GTK 重密钥时显式回填 `establishedPTK + 32` 的 16 字节 TK；或内核侧对 `RekeyGroup` 明确忽略/拒绝 TK 字段并写进 ABI 注释。

### R05 中｜明文 EAPOL 全阶段放行，内核不维护 EAPOL 重放计数
- 位置：`src/kext/Ath10kConnection.hpp:3023-3027`
```cpp
const bool eapol = frame[12] == 0x88 && frame[13] == 0x8e;
if (!encrypted) return eapol ? true : reject(ConnectionState::Plaintext);
```
- 问题：端口授权后（`securityPhase==5`）明文 EAPOL 仍一律放行并送用户态；不校验 EAPOL version/type/descriptor，也不维护每 peer 的 Replay Counter。
- 影响：M1 无 MIC，可被注入者无限重放/伪造，反复把用户态推进到 rekey 候选态（见 R06），并延长握手窗口。
- 建议：内核侧按 peer 维护 EAPOL Replay Counter 与类型白名单（仅 1/3 明文、2/4 加密），乱序/越界直接丢弃。

### R06 中｜未认证的 M1 可直接把已建立状态回退为候选态
- 位置：`src/shared/Ath10kSupplicant.hpp:214-229`、`:332`、`:148-154`
- 问题：`state>=3` 时收到任何 replay 更新、nonce 变化的 M1，就 `random()` 新 SNonce、`derive()` 新 PTK 并把 `state` 置回 2（注释亦自认 M1 未认证）。
- 影响：(a) 攻击者可让 STA 产出 M2，形成可无限按需采集的离线爆破材料；(b) `state=2` 期间真实 M3 因 ANonce 不匹配被丢弃，GTK 重密钥被冻结，最长 10 秒，可反复刷新。
- 建议：把"候选 PTK/nonce"与"已建立状态"分离，仅在验证通过的 M3 后替换；对未认证 M1 做速率与次数限制。

---

## B. 内存、并发与资源

### R07 中｜中断上下文持自旋锁执行最长 30 ms 的 `IODelay` 轮询
- 位置：`src/kext/Ath10kRuntime.cpp:34-42`（`IOSimpleLockLockDisableInterrupt` 后调用 `_runtimePower.wake()`）；`src/kext/Ath10kRuntimePower.hpp:24-39`（`while (us < 30000) { ... delay(poll); }`）
- 问题：`runtimeMMIOBegin` 对所有 MMIO 生效，包括中断 filter（`Ath10kRuntime.cpp:197-217` 的 `maskRuntimeWorkerIRQLocked()`，内部 4–5 次寄存器读写）。target 已睡时每次访问都要关中断忙等。
- 影响：关中断 + 双自旋锁下最长 30 ms 忙等 → 中断延迟尖峰、掉包、看门狗风险；唤醒失败时每次中断都白等并可能把运行时判死（`_runtimeIRQMaskFailed`）。
- 建议：ISR 内只做一次"已醒"检查（读一次 `RTC_STATE`，不等待），实际唤醒移交工作环/定时器。

### R08 中｜work loop action 内 `IOSleep` 数十毫秒
- 位置：`src/kext/Ath10kPCIDevice.cpp:6909`（`quiesceTargetAfterBMI()`）→ `:6872`、`:6877`（两次 `IOSleep(kColdResetDelayMs)`＝20 ms×2）；调用链入口 `:1099 controlWMIRuntime`、`Ath10kPower.cpp:131` 等均在 `runAction` 中执行
- 问题：IOKit 明确禁止在 work loop action 中阻塞；该 work loop 是 `IOEthernetController::getWorkLoop()`，被网络栈共用。
- 影响：一次 runtime stop 冻结共享 work loop 40–70 ms；在 `kIOMessageSystemWillSleep` 路径上还会拖住 PM 线程，睡眠宽限期紧张时可能超时。
- 建议：把 reset/quiesce 拆成可重入分步动作（每步 `setTimeoutMS` 续跑），或移到专用 `thread_call`。

### R09 中｜隔离路径下 DMA 映射永不释放
- 位置：`src/kext/Ath10kPCIDevice.cpp:385-414`（`releaseDMA == false` 时整段跳过）、`:448`、`:522`；`Ath10kPower.cpp:532-533`（`free()` 中因 `_pci == nullptr` 直接返回 false）
- 问题：`_dmaQuarantine` 或 `stopDMAForRelease()` 校验失败时不释放 CE 环、HTT RX 池（1023×2 KiB + 64 KiB×33）、WMI/BMI 缓冲与 `IODMACommand`，而 `free()` 又无法再释放。
- 影响：一次隔离后重复 kextload/rematch 会持续泄漏内核内存与 IOVM 空间，只能重启回收；界面无任何提示。
- 建议：隔离时把映射登记到可释放表并在 `free()` 中释放；同时发布显式 `Ath10kRebootRequired` 属性。

### R10 中｜2 KB 内核栈数组（与同函数注释自相矛盾）
- 位置：`src/kext/Ath10kPCIDevice.cpp:2663-2666`
```cpp
static constexpr UInt32 kServiceBuffers = 256;
UInt16 ids[256], lengths[256], peers[256]; UInt8 statuses[256], chainCounts[256];
```
同类：`src/kext/Ath10kRxSetup.hpp:149`（`UInt16 addressIds[256]`）
- 问题：注释写着"Never place an aggregate-sized array on the kernel stack"，但这里是 2048 字节栈帧，且位于 RX worker → IRQ action 调用链上。
- 影响：不是溢出，但属于内核栈预算的隐性累积，再加同类数组即越线。
- 建议：提升为成员（每次调用开头整体覆盖，无跨调用状态）。

### R11 中｜RX 解析失败路径每帧 6 次 `setProperty`，无节流
- 位置：`src/kext/Ath10kNetwork.cpp:629-636`
- 问题：失败路径每次构造 6 个注册表属性（`OSNumber` + 加锁写属性表），帧内容与速率由对端完全控制；日志有 `_RL` 节流而这里没有。按 `kHTTRxBudget=64`、10 ms 一拍，理论上限约 3.8 万次/秒。
- 影响：内核 CPU 与注册表锁竞争放大攻击，Wi-Fi 与整机响应性下降。
- 建议：只累加计数器，或把最近一次错误汇总为成员，由 `publishConnection()` 统一发布。

### R12 中｜RX 重排序缓冲约 2 MB，释放时机由对端控制
- 位置：`src/kext/Ath10kRX.hpp:452`（`held == 128` 上限）、`:5`（`kRXBatchBytes = 16384`）；`src/kext/Ath10kNetwork.cpp:736-739`（每批 `IOMalloc`）
- 问题：单批约 16.6 KB × 128 ≈ 2 MB 常驻内核内存；释放依赖序列号空洞填补，`poll()` 每 100 ms 才推进一次。
- 影响：恶意 AP 可持续制造空洞维持满额，造成内核内存放大与分配压力。
- 建议：改按字节预算（如 1 MB）限流，或缩小 `kRXSubframes`。

### R13 低｜原始中断 handler 用非原子自增计数
- 位置：`src/kext/Ath10kPCIDevice.cpp:760`（`++self->_irqObservedCount;`，对比 `Ath10kRuntime.cpp:214` 用的是 `OSIncrementAtomic`）
- 影响：多 CPU 并发下丢计数，诊断属性偏低，可能误判"中断未到达"。
- 建议：统一改为 `OSIncrementAtomic`。

### R14 低｜PCIe/MSI 能力偏移被截断为 `UInt8`
- 位置：`src/kext/Ath10kPCIDevice.cpp:687`、`:711`、`:731-742`；`Ath10kRuntime.cpp:56`；字段类型 `Ath10kPCIDevice.hpp:386/388`
- 问题：`static_cast<UInt8>(_pcieCapOffset + 0x10)`，若偏移 ≥ 0xf0 会绕回配置空间低地址。按 PCIe/MSI 能力结构的最小尺寸推算，合法位置不会越过 0x100，因此**当前实际不可达**，但没有任何显式校验，属于"靠物理约束正确"。
- 建议：偏移用 `UInt32` 计算，并在读写前校验 `capOffset + size <= 0x100`。

### R15 低｜`Ath10kDMABuffer` 未禁用拷贝语义
- 位置：`src/kext/Ath10kDMA.hpp:18-263`
- 问题：类持有裸 `IODMACommand`/`IOBufferMemoryDescriptor` 并在 `release()` 中释放，但未删除拷贝构造/赋值。当前所有使用点都是引用，属"恰好未踩"。
- 建议：`Ath10kDMABuffer(const Ath10kDMABuffer&) = delete;` 与 `operator=` 一并删除。

---

## C. 密钥与敏感数据

### R16 中｜密钥 DMA 命令缓冲只在成功路径清零
- 位置：`src/kext/Ath10kNetwork.cpp:1117`（仅命令完成路径 `AthSecurity::wipe(_connectionCommand...)`）
- 问题：`buildSecurityWMI` 已把明文 TK/GTK 写入该 DMA 缓冲；`security-command-build` 失败、`security-ce-state`/`security-ce-sync`、响应超时、`endWMIRuntime` 等出口都不清零。
- 影响：密钥在复位/重连前后长期驻留已映射的内核 DMA 内存。
- 建议：在该事务的任何出口（含 `submitNetworkCE` 失败返回后）无条件清零。

### R17 中｜IORegistry 发布邻近 AP 的 SSID/BSSID（任何本地用户可读）
- 位置：`src/kext/Ath10kPCIDevice.cpp:1603-1614`
```cpp
snprintf(value, sizeof(value), "bssid=%02x:... ssid=\"%s\" hidden=%u ...", ...);
setProperty(key, value);
```
- 问题：每次发布最多 64 条周边 AP 的 BSSID/SSID/加密类型到 IORegistry，`ioreg` 即可读取；SSID 有转义（不会越界），但语义上是隐私数据。
- 影响：无特权进程可长期采集用户周边 Wi-Fi 环境（定位/画像）。
- 建议：只发布计数/统计，或仅在调试构建中发布明细；明细走 UserClient（已鉴权通道）。

### R18 中｜App 明文口令以 NSString/NSData 常驻，未擦除
- 位置：`app/Main.mm:2722`（`dataUsingEncoding` 副本）、`:494-495`、`:2674`（`_pendingSwitchPassword` 跨断开流程保留）
- 问题：PMK/nonce 有 `AthSecurity::wipe`，但口令本体的 NSString/NSData 副本没有等价清零，置 nil 不会擦除底层缓冲。
- 影响：崩溃报告、`sampled`、swap、特权调试器均可恢复明文口令。
- 建议：口令走 `NSMutableData`，用完 `AthSecurity::wipe`；不要用 NSString 跨流程携带。

### R19 中｜Keychain 保护强度与 ad-hoc 签名不匹配
- 位置：`app/Main.mm:756-771`（仅新增路径设 `kSecAttrAccessibleWhenUnlocked`，`SecItemUpdate` 路径不设 ACL）；`scripts/build-connectivity.sh:34`（`codesign --force --sign -`）
- 问题：未使用 `kSecUseDataProtectionKeychain`/`SecAccessControl`；ad-hoc 签名使条目绑定的代码身份随每次重建的 cdhash 变化，可能导致读取被拒或反复授权。
- 建议：改用 data-protection keychain + `kSecAttrAccessibleWhenUnlockedThisDeviceOnly`，并用稳定开发者签名。

### R20 低｜仅"选中网络"就从 Keychain 取明文口令回填输入框
- 位置：`app/Main.mm:869-870`、`:1880-1883`
- 影响：无需身份确认即把口令明文送入 UI 进程与输入框（屏幕录制风险，并放大 R18）。
- 建议：不预填，改为"使用已保存口令"的显式操作，连接时内部取用。

### R21 低｜日志含 EAPOL Key Information 元数据
- 位置：`src/kext/Ath10kUserClient.cpp:493`
- 问题：打印 key-info/长度（不含密钥、Nonce、MIC），默认为 Info 级（生产构建开启）。
- 建议：降为 `Verbose`，只打印 `type` 与 `securityPhase`。

---

## D. 协议健壮性与可用性

### R22 中｜QoS 帧头长度用 LLC 内容签名判定
- 位置：`src/kext/Ath10kConnection.hpp:2958-2959`
```cpp
// LLC signature disambiguates both layouts and preserves compatibility.
const UInt32 headerLength = qos && !(p[24] == 0xaa && p[25] == 0xaa && p[26] == 3) ? 26 : 24;
```
- 问题：非剥离布局下若 QoS Control 恰为 `aa aa` 且载荷首字节为 `03`，会被误判为 24 字节头，随后以太类型与载荷整体错位 2 字节（无越界，`length >= headerLength + 8` 仍有约束）。
- 影响：AP 可让上层看到错位的以太类型/内容。
- 建议：用描述符里的 QoS/`decap` 位判定头长，不要用内容签名。

### R23 中｜EAPOL 队列满时丢弃整批（连带数据帧）
- 位置：`src/kext/Ath10kNetwork.cpp:667-669`、`:687-695`
- 问题：队列固定 4 槽；批内 EAPOL 超配额时 `return` 丢弃**整批**（含有效数据帧），逐帧超配额则静默丢弃；`4 - s.eapolCount` 是无符号减法，靠 `eapolCount <= 4` 不变式才安全。
- 影响：握手重传风暴可导致建链失败、连带丢数据帧。
- 建议：满队列时只丢 EAPOL 帧并计数告警，数据帧照常投递。

### R24 中｜瞬时错误被升级为整个 runtime 拆除
- 位置：`src/kext/Ath10kNetwork.cpp:580-591`（TX CE 状态错 → `stage=Failed`）、`:1094`/`:1226`（build 失败）；消费方 `Ath10kRuntime.cpp:309-312`（任何 error → `endWMIRuntime`）
- 问题：`data-tx-ce-state`、`data-tx-ce-not-idle`、`security-command-build`、`management-build`、`connection-command-build` 等都混在同一错误通道，一律拆 runtime、重启固件初始化。
- 影响：一次寄存器快照不匹配或参数异常就断网并重新加载固件，可用性代价过大且掩盖真实原因。
- 建议：区分"可重试/单次关联失败/致命"三类；参数类错误只置 `s.error` 走 cancel，不拆 runtime。

### R25 中｜无 PMF，明文管理帧只按 MAC 过滤
- 位置：`src/kext/Ath10kConnection.hpp:2190-2201`（deauth/disassoc）；`src/shared/Ath10kSecurity.hpp:87`（显式拒绝 MFPR）
- 问题：`stationRSN` 不含 PMF，且解析时拒绝"PMF 必需"的 AP，因此 deauth/CSA 仅校验源地址等于 BSSID。
- 影响：同信道第三方伪造 deauth 或 CSA 即可断链或把站点逼到指定信道（关联 DoS / 信道劫持）。
- 建议：至少对外上报"无 PMF 保护"的状态；策略上降低对明文 MLME 的信任，或后续引入 PMF capable。

### R26 中｜CSA/ECSA Action 帧路径不校验接收信道
- 位置：`src/kext/Ath10kConnection.hpp:2218`、`:2243`（`channelSwitchIEs` 未传 `rxChannel`，默认 0）；对比 beacon 路径 `:2204` 有信道约束
- 影响：连接态快速扫描（会离开工作信道）期间，被扫信道上的伪造 CSA Action 帧即可触发信道切换流程（重启 vdev、重建 peer、重协商速率）。
- 建议：Action 帧路径同样强制 `rxChannel == s.operatingChannel` 才允许变更。

### R27 低｜阶段超时从"进入阶段"计时，未提交也可能判定超时
- 位置：`src/kext/Ath10kNetwork.cpp:1191`
- 问题：超时判据是 `nowMs - s.sinceMs >= 5000 && !wmiOwned && !txOwned`，但真正提交还要等 `txPauseMask`/credits 清空；固件 TX pause 或前序事务占用 worker 数秒就会在**尚未提交**时超时。
- 影响：高负载下正常 Auth/Assoc 被误判为 `connection-stage-timeout`，表现为偶发连不上。
- 建议：单独记录"首次提交时刻"，未提交阶段只受更长的等待上限约束。

### R28 低｜组播白名单超容量时静默降级为"全放行"
- 位置：`src/kext/Ath10kMulticast.hpp:19-20`（`all = n > capacity; count = all ? 0 : n;`）
- 影响：上层以为在过滤，内核实际接受全部组播，无日志/计数器提示。
- 建议：降级时提高日志级别并暴露计数。

### R29 低｜缓冲零余量（易被后续改动破坏）
- 位置：`src/kext/Ath10kConnection.hpp:2238-2240`（`bytes > 280` + `UInt8 ecsa[256]`，280 时写入到 255，余量 0）；同类 `Ath10kBSS.hpp:12`（`rsn[257]` 精确尺寸）
- 建议：判据用 `sizeof` 推导（如 `bytes > 30 + sizeof(ecsa) - 6`），并加 `static_assert`。

### R30 低｜看门狗在 rekey/扫描窗口被完全抑制
- 位置：`src/kext/Ath10kConnection.hpp:820-831`（窗口内直接 `lastBeaconMs = nowMs` 并清空 `probe`）
- 影响：这些窗口内 AP 消失不会被及时检测，最坏要等 15 s 握手超时或扫描结束，用户感知为"卡住"。
- 建议：只暂停探测动作，保留 `lastBeaconMs` 基准，并对超长挂起主动判失效。

### R31 低｜隐藏 SSID 的 `Connect index 1` 是死路径
- 位置：`app/Main.mm:2448`、`:2645`（过滤 `flags & 2`），对端已实现 `Ath10kUserClient.cpp:394-399`；`Ath10kControl.hpp:86` 文档声称可用
- 影响：ABI 文档与实现能力不一致（功能一致性，无安全影响）。
- 建议：实现该表单，或在 ABI 注释/界面明确"不支持隐藏网络"。

### R32 低｜App 用系统区域设置推断监管国家码
- 位置：`app/Main.mm:2339-2350`（`[[NSLocale currentLocale] objectForKey:NSLocaleCountryCode]` → `request.data[0..1]`）
- 问题：把用户区域/语言设置当作物理所在国，传给 kext 用于扫描监管过滤。
- 影响：在非本国使用或系统区域被改动时，会按错误的功率/信道上限扫描与关联（合规风险）。
- 建议：由驱动监管配置或显式用户设置决定；区域与配置冲突时保守回退为"不做国家过滤"。

### R33 低｜退出应用无确认，直接断开链路
- 位置：`app/Main.mm:3355-3366`（`applicationWillTerminate:` 中 `_supplicant.reset()` + `IOServiceClose`，全文件无 `applicationShouldTerminate:`）
- 影响：Cmd+Q/注销/强退会静默断开 Wi-Fi，与"保持 App 打开"的使用假设冲突。
- 建议：实现 `applicationShouldTerminate:`，会话中断链前提示确认。

---

## E. 构建与供应链

### R34 高｜CI 在缺 MacKernelSDK 时拉取未固定版本的默认分支并静态链接
- 位置：`.github/workflows/ath10kmac-release.yml:88-91`
```
if [[ ! -d MacKernelSDK ]]; then git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git MacKernelSDK; fi
```
- 问题：无 commit/branch 固定、无校验和，产物 `libkmod.a` 直接静态链接进内核二进制。同时 `.gitmodules` 声称是 submodule，但仓库中 `MacKernelSDK/` 是 1232 个普通文件（无 gitlink），因此 `submodules: recursive` 与 README/Makefile 提示的 `git submodule update --init --recursive` 都是空操作，pin 事实上不存在。
- 影响：CI 或任何裁剪检出都能被上游 HEAD 的改动影响内核代码。
- 建议：删除回退 clone（缺失即失败），或固定到 tag/commit 并校验 sha256；`.gitmodules` 与目录形态统一。

### R35 中｜第三方 action 未按 commit SHA 固定
- 位置：`ath10kmac-release.yml:40`、`:72`（`actions/checkout@v6.1.0`）、`:202`（`upload-artifact@v7.0.2`）、`:220`（`download-artifact@v8.0.2`）
- 问题：tag 可变，被改指向等同在本仓库执行任意代码（含带写权限的 release job）。
- 建议：改为 `uses: action@<40 位 commit sha> # vX.Y.Z`。

### R36 中｜发布件校验和"自产自消"，且无签名/公证
- 位置：`ath10kmac-release.yml:190`、`:225-229`；`Makefile:103-106`（kext 从不 `codesign`）；`scripts/build-connectivity.sh:34`（仅 ad-hoc）
- 问题：`.sha256` 与被校验包由同一 job 生成并同批上传，只能证明传输未损坏；`codesign --verify` 对 ad-hoc 签名恒通过，无法证明来源。
- 影响：用户只能以降低安全策略（无签名 kext + `OSBundleRequired Network-Root`）方式使用。
- 建议：Developer ID 签名 + 公证；确无条件时在发布说明中显式声明"未签名"并给出独立摘要校验方法。

### R37 中｜固件准备脚本使用固定 `.tmp` 名并直接改写受版本控制的生成头
- 位置：`scripts/prepare-firmware.py:402-404`
```python
tmp = path.with_name(path.name + ".tmp"); tmp.write_text(text); tmp.replace(path)
```
- 问题：固定临时文件名、无 `O_EXCL`/锁；目标 `src/kext/Ath10kPayload.hpp`（10.9 MB）受版本控制，目标为 `.PHONY` 每次都跑；而其它对象的头依赖用 `$(wildcard src/kext/*.hpp)`（`Makefile:71-81`）在解析期展开，`make -j` 下可能读到旧头或半写头。
- 影响：不同 TU 间 payload 常量（`kFirmwareSize`/段表）不一致，且 CI 无 `git diff --exit-code` 检查。
- 建议：`mkstemp` + `fsync` + `rename`；给所有对象加显式头依赖；CI 断言生成后工作树无差异。

### R38 中｜监管数据生成器无输入校验且未接入构建
- 位置：`scripts/generate-regulatory.py:39`（直读 `regulatory/db.txt`）、`:98`（写回 `Ath10kRegulatoryData.hpp`）、`:100-105`（事后才把 SHA256 写进 `SOURCE.md`）
- 问题：输入没有强制校验和（对比 `prepare-firmware.py:39-51` 的 container SHA256 强校验），生成器未接入 Makefile/CI，提交的头文件与 `db.txt` 是否一致无人验证。
- 影响：篡改 `db.txt` 或直接改生成头（放宽功率/信道）可静默进入构建。
- 建议：对输入硬编码 SHA256 断言，并把"生成 + 比对"接入构建/CI。

### R39 中｜配置脚本直接改模板 `Info.plist`，可能把测试 AP 凭据提交进仓库
- 位置：`scripts/configure-open-network.py:33-36`、`:58-61`；`scripts/configure-regulatory.py:55`；`Makefile:103-105`（原样 `cp` 模板进发布 kext）
- 影响：一次 `--ssid/--bssid` 配置就会把测试 AP 的 SSID/BSSID 明文留在受版本控制的模板里，并随 zip 分发。
- 建议：配置写入独立、被 `.gitignore` 忽略的 profile，构建时合并。

### R40 中｜Makefile 变量未加引号，`rm -rf $(BUILD_DIR)` 在含空格路径下有误删风险
- 位置：`Makefile:1-2`（`PROJ_ROOT := $(shell pwd)`）、`:109`（`rm -rf $(BUILD_DIR)`）、`:106`、`:32-34`（`-isysroot $(SDK)` 等）
- 问题：仓库自身产物名就含空格（`Ath10k Connectivity.app`）；工作区路径含空格时 `rm -rf` 会被拆成多个参数（例如 `/Users/me/My Project/build` → 删除 `/Users/me/My`）。
- 建议：全部加引号：`rm -rf "$(BUILD_DIR)"`、`"$(OUT_BIN)"`、`"$(SDK)"`、`"$(MKSDK)"`。

### R41 低｜脚本参数未校验
- 位置：`scripts/build-connectivity.sh:4-5`、`:14-29`（`app_name=${1:-...}` → `build/$app_name`；heredoc 内 `${app_version}` 未校验格式）
- 影响：`./scripts/build-connectivity.sh ../../x` 可把产物写到 `build/` 之外；版本号可注入 plist XML。
- 建议：`app_name` 做 basename + 允许字符校验；版本号用 `^[0-9]+\.[0-9]+\.[0-9]+$` 断言。

### R42 低｜忽略规则与仓库体积
- 位置：`.gitignore:1-4`
- 问题：未忽略 `*.tmp`（`prepare-firmware.py` 中断会留下 `Ath10kPayload.hpp.tmp`，`git add -A` 会提交）；仓库已提交 10.9 MB 生成头、2.5 MB 固件二进制与 1232 个 vendored SDK 文件，且无版本/SHA 记录。
- 建议：忽略 `*.tmp` 与生成头，或由 CI 校验生成物哈希。

### R43 低｜fork 未改 bundle identifier 与版本号
- 位置：`templates/Ath10kMac.kext/Contents/Info.plist`（`br.com.jonasw8.driver.ath10kmac`、`1.0.0`）、`scripts/build-connectivity.sh:18`（`br.com.jonasw8.Ath10kConnectivity`）
- 影响：与上游同名，同一机器上两个分支的 kext/App 会互相覆盖或冲突；版本号无法区分本分支改动。
- 建议：换成本分支独立 identifier，并按语义化版本推进（`test_version_sync.py` 已保证 kext/App 一致）。

---

## F. 设计可维护性

### R44 中｜连接状态机靠"枚举自增 + 区间比较"推进，无显式转移表
- 位置：`src/kext/Ath10kConnection.hpp:25-36`（`LinkStage` 枚举）、`:156-345`（`ConnectionState` 约 200 个扁平字段）；`src/kext/Ath10kNetwork.cpp:1283`（`s.stage = static_cast<LinkStage>(static_cast<UInt32>(s.stage) + 1);`）、`:1810-1822`（`while` 跳阶段循环）
- 问题：阶段推进与判定分散在约 500 行的 `serviceConnection` 中，安全不变式（密钥/重放/节流）散落在 5 处以上；新增阶段会使所有区间比较静默失效。
- 影响：回归风险高，非法状态转移无断言可捕获。
- 建议：改为显式 `(stage,event) → stage` 转移表 + 允许集断言，并把密钥/重放/端口状态收敛为独立子结构。

### R45 低｜`Ath10kPCIDevice` 职责过重
- 位置：`src/kext/Ath10kPCIDevice.hpp/.cpp`（8318 行；同时承担 probe/start/stop、DMA、CE、WMI、HTC、扫描、连接、电源、UserClient 端口）
- 问题：单文件单类聚合所有子系统的入口，用户态请求、中断、定时器、PM 四类上下文共享同一批成员。
- 影响：上下文约束只能靠注释维持（如 R07/R08 的阻塞问题正是这类约束被打破的产物），改动耦合度高。
- 建议：按 DMA/传输/连接/电源拆出协作类，至少把 UserClient 控制路径独立成 `Ath10kControlChannel`。

### R46 低｜`Ath10kPayload.hpp` 生成数据入库（2026-12-19 已修复）
- 原位置：`src/kext/Ath10kPayload.hpp`（108779 行），diff 噪声巨大、评审不可行、合并冲突高发。
- 修复：`scripts/prepare-firmware.py` 改为写入 `build/Ath10kPayload.hpp`（仍使用唯一临时文件 + `fsync` + `os.replace`），源码树文件已删除并加入 `.gitignore`。
- Makefile 新增 `PAYLOAD_HEADER := $(BUILD_DIR)/Ath10kPayload.hpp`，所有目标文件显式依赖该构建期头，并为 kext 编译加入 `-I"$(BUILD_DIR)"` 与 `-I"$(PROJ_ROOT)/src/kext"`；`scripts/run-tests.sh` 在 `test_board_flow` 前生成头并加入 `-I"$PWD/build"`。
- README、scripts/README 与测试契约已同步；`test_payload.py` 在临时根目录验证只写 `build/Ath10kPayload.hpp`、不写源码树。

---

## 附：已核对且未发现问题的关键面（避免重复排查）

- 寄存器访问：全部经 `Ath10kRegisterIO`，`valid32()` 校验 4 字节对齐与 `offset + 4 <= _length`；未发现由设备数据直接派生寄存器偏移的路径。
- 环形缓冲索引：CE 环要求 entries 为 2 的幂，HTT 环一律 `& (kHTTRingEntries - 1)`；`id >= kHTTRxPosted`、`slot >= dstEntries`、链表超额在写入前拦截。
- 设备可控长度：`htcSubmitControlFrame`、`bmiExchange`、`runWMIBootstrap`、`runWMIInit`、`drainWMIRuntime` 都校验描述符 `nbytes` 不超缓冲，再使用。
- RX 路径：`decodeEthernetRX` 的 `length > bytes - 300`、`length > capacity`、`length < headerLength + 8` 约束齐全；A-MSDU 子帧与 802.11 分片重组有独立上界与 PN 连续性校验；非授权端口下普通数据帧无法进入 EAPOL 队列。
- 固件/OTP 加载：`bmiMemoryRangeValid`、段 `offset/length` 对 `kFirmwareSize` 的校验、4 GiB 上界与 `boardAddressValid()` 完备；`Ath10kPayload` 全部为 `static constexpr` 且带 `sizeof` 断言。
- 常量时间比较：`AthSecurity::equal` 用于 MIC/密钥比较；PTK 派生输入顺序、KEK/KCK/TK 偏移、RFC3394 解包与 `wpa_supplicant`/ath10k 一致。
- 用户态-内核 ABI：`AthControl::Request/Response` 尺寸断言、`validRequestShape()` 逐操作校验、BSS 回复最大 309 B / 512 B、Info 112 B 偏移与 App 端 `BSSView::parse` 一致。
- 并发：TX/RX/停接口/UserClient 全部串行在同一 `getWorkLoop()`；RX reserve 用独立 work loop + 自旋锁；中断侧只用 `IOSimpleLock`，锁序统一。
- 密钥清理：`wipeConnectionSecrets` 覆盖 stop/free/`endWMIRuntime`；日志未输出 PSK/密钥明文（仅 R21 的 key-info 元数据）。
- App：无 `NSURLSession`/网络请求，无 XPC/特权 helper（仅 `SMAppService`），`LSUIElement` + `applicationShouldTerminateAfterLastWindowClosed = NO`，未发现 root 提权路径；中英 `.strings` 263 键占位符一致。

---

## 建议修复批次（待确认）

| 批次 | 内容 | 预计影响 |
| --- | --- | --- |
| P0 | R01、R02、R03、R05、R16、R34 | 权限与凭据边界、密钥残留、CI 供应链 |
| P1 | R07、R08、R09、R10、R11、R12、R24 | 内核上下文阻塞、资源泄漏、可用性 |
| P2 | R04、R06、R22、R23、R25、R26 | 协议状态机与帧解析健壮性 |
| P3 | R17、R18、R19、R20、R21、R35–R40 | 隐私、App、构建脚本 |
| P4 | R13–R15、R27–R33、R41–R46 | 低危、健壮性与可维护性 |

---

## P0 修复记录（2026-12-15，已实现，未提交）

工作区改动，尚未 commit。验证：`sh scripts/run-tests.sh`、`sh scripts/run-maintenance-tests.sh` 全绿，`make kext` 构建 + 符号检查通过。

### R01 → 控制端口单客户端 + 可选管理员策略
- `Ath10kPCIDevice` 新增 `_controlPortLock`（`IOSimpleLock`，`start()` 分配、`free()` 释放）与 `_controlPortOwner`；`newUserClient` 在创建客户端前 `claimControlPort(client)`，第二个并发客户端返回 `kIOReturnExclusiveAccess`；`closeControl` 按客户端身份释放（幂等，不会误清别人的占用）。
- 新增 Info.plist 开关 `Ath10kControlAdminOnly`（两个 personality 均默认 `false`）。置 `true` 时 `newUserClient` 只接受管理员。
- 实现位置：[Ath10kUserClient.cpp](src/kext/Ath10kUserClient.cpp)、[Ath10kPCIDevice.hpp](src/kext/Ath10kPCIDevice.hpp)。
- **残留风险（2026-12-19 已接受）**：默认策略仍是"本地会话用户"，因此**第一个**打开端口的进程依然被信任；真正的收敛需要在 kext 内校验客户端代码签名/entitlement，而这与当前 ad-hoc 签名的配套 App 冲突。产品决定接受该风险，保持默认策略，不启用 `Ath10kControlAdminOnly`，也不在本轮引入代码签名/entitlement 校验。

### R05 → 内核侧 EAPOL-Key 类型与重放约束
- 新增 `Ath10k::eapolKeyHeader()`（[Ath10kConnection.hpp](src/kext/Ath10kConnection.hpp)）：校验以太类型、EAPOL 版本/类型、RSN 描述符版本 2、802.1X 长度上界，并解析 Key Information（大端）与重放计数（大端）。
- `releaseRXBatch` 在入队前丢弃非 EAPOL-Key、描述符版本非 2、以及重放计数回退的帧（计数新增 `eapolTypeDrops` / `eapolReplayDrops`，首帧记一次日志）。
- `ConnectionState` 新增 `eapolRxReplay` / `eapolM3Replay` / `eapolM3Accepted` / `eapolTxReplay` / `eapolTxKeyInfo`；`wipeConnectionSecrets` 与 `Connect` 都会复位，保证跨关联不复用旧计数。

### R02 → Authorize 与这一轮握手绑定（部分收敛）
- `SendEAPOL` 现在拒绝 Ack 位置位的帧（AP 侧语义），并记录本次发送的 Key Information 与重放计数。
- `Authorize` 额外要求：内核侧必须已收下 M3（Key Information `0x13ca`），且刚发出的必须是同一重放计数、带 MIC 位的 EAPOL-Key（M4）。
- **说明**：MIC 只有用户态持有 KCK，kext 无法验签，因此这只能拒绝"跳过握手/乱序/复用旧报文"的授权，无法阻挡已经持有端口的恶意进程。彻底解决需要把 supplicant 移入内核，属于架构级改动，不在 P0 范围。

### R03 → GTK 索引限定 1..3
- `InstallKeys` / `RekeyGroup` / `RekeyPair` 的判据由 `r.data[49] > 3` 改为 `r.data[49] < 1 || r.data[49] > 3`，与 802.11（index 0 属 pairwise）一致。

### R16 → 密钥命令缓冲全出口清零
- 新增 `Ath10kPCIDevice::wipeSecurityCommand()`（[Ath10kPCIDevice.cpp](src/kext/Ath10kPCIDevice.cpp)），在 `stop()`、`free()`、`endWMIRuntime()` 三处清理路径调用；此前只有"命令正常完成"分支清零。

### R34 → 移除 CI 中未固定版本的 MacKernelSDK 回退并统一 vendored 形态
- [ath10kmac-release.yml](.github/workflows/ath10kmac-release.yml) 不再 `git clone` 上游默认分支；目录缺失直接失败并提示检出完整。
- **已完成（2026-12-19）**：删除已无对应 gitlink 的 `.gitmodules`；发布工作流移除 `submodules: recursive` 并改名为普通源码检出；Makefile 错误提示改为恢复仓库内 vendored 目录；README 中英构建说明与许可证说明同步为直接内置 MacKernelSDK。`test_release_packaging.py` 新增契约固定该形态。

### 同步更新的测试
- [test_control.cpp](tests/test_control.cpp)：新增 GTK 索引 0 拒绝、Authorize 的 M3/M4 绑定（含反例）、合法 EAPOL-Key 帧构造。
- [test_network_rx.cpp](tests/test_network_rx.cpp)：新增 `eapolDescriptor()`，EAPOL 用例改为形状合法的 RSN 帧。
- [test_board_flow.cpp](tests/test_board_flow.cpp)：WMI runtime mock 补 `wipeSecurityCommand()` 空实现。

---

## P0 真机验证（2026-12-15 22:36，macOS 15.8.3 / QCA9377）

kext `1.0.1` 注入 USB EFI 后启动即验证：

| 项 | 结果 |
| --- | --- |
| 加载版本 | `kmutil showloaded` → `br.com.jonasw8.driver.ath10kmac (1.0.1)`，`Ath10kDriverVersion = 1.0.1` |
| 关联与安全 | `Ath10kConnectionState = connected-wpa2`，`Ath10kSecurityPhase = 5`，`Ath10kSecurityGeneration = 1` |
| 射频 | `HT40-1SS`，中心信道 38（5 GHz），`Ath10kLinkRXRateKbps = 135000` |
| DHCP | `en2: inet 192.168.1.11`，默认路由经 `en2`，另获 IPv6 全局地址 |
| 流量 | ping 网关 3/3 丢包 0%、3.6 ms；DNS 正常；HTTP 200 / 67 ms |
| 运行态 | `Ath10kWMIRuntimeStatus = active-msi-worker`，`Ath10kDataTxErrors = 0` |

结论：`securityPhase = 5` 只能由 `Authorize` 成功后推进，而 `Authorize` 现在要求"内核侧已收下 M3 + 刚发出同重放计数的 M4"，说明真实 AP 的帧形状、大端 Key Information 与重放计数与实现假设一致，P0 的 EAPOL 校验与握手绑定没有误伤真实链路。

## P1 修复进展（2026-12-15）

已完成（工作区改动，未提交；`run-tests.sh` / `run-maintenance-tests.sh` 全绿，`make kext` 通过）：

- **R10 内核栈数组**：`serviceHTTRxOne` 的 5 个 256 元素数组（约 2 KB）移到 `Ath10kPCIDevice::_rxServiceScratch`。实测该函数栈帧 **2168 B → 184 B**。
- **R11 属性写放大**：RX 解码失败路径的 7 次 `setProperty` 改为"首个样本 + 每 256 次刷新"，新增累计计数 `Ath10kDataRxDecodeFailures`。
- **R24（前半）瞬时错误误拆链路**：新增 `Ath10k::dataTxErrorRetryable()`，把描述符发布前判出的 CE 快照/环同步错误按可重试处理（`kIOReturnOutputStall`，不释放 mbuf），最多 `kDataTxTransientRetries = 8` 次后才判定链路失效；新增 `stallTransient` / `txTransientRetries` 计数。
- **R09（可见性）**：`publishDiagnosticProperties()` 输出 `Ath10kRebootRequired`，隔离态同时写到 PCI provider 属性上。**DMA 映射本身仍不释放**——释放会让仍在 DMA 的设备写已释放内存，那是这次泄漏的成因而非可修点。

明确延后（需设计决策或真机时序验证）：

- **R07 中断上下文 30 ms 忙等**：正确做法是 ISR 只做一次"已醒"检查（读一次 `RTC_STATE`），实际唤醒交给工作环；但 `Ath10kRegisterIO` 的读写钩子不区分上下文，需要给寄存器访问加"中断上下文"变体，并重新验证 INTx/MSI 两条路径的丢中断与 mask 失败处理。
- **R08 work loop 内 `IOSleep`**：需要把 reset/quiesce 拆成可重入分步动作（每步 `setTimeoutMS` 续跑）或移到 `thread_call`，会改变 teardown 的同步语义。
- **R12 RX 重排序内存上限**：改按字节预算需要实测吞吐与乱序场景，避免用内存换出丢包。
- **R24（后半）构建类错误拆 runtime**：`serviceRuntime` 的错误分类会影响 WMI 各阶段的重试语义，需逐阶段梳理。

## P1 第二批（2026-12-16，版本 1.0.3）

已完成：

- **R07（受限修复）中断上下文唤醒等待**：`RuntimePowerState::wake()` 增加 `maxWaitUs` 参数；`runtimeIRQFilter` 用 RAII 作用域维护 `_interruptDepth`，中断上下文只给 `kInterruptWakeTimeoutUs = 200 µs` 的"一次已醒"窗口，工作环路径保持原 30 ms。目标睡着且唤醒超时时按既有 MMIO 失败路径降级，不再关中断忙等数十毫秒。附测试：`test_runtime_power.cpp` 断言中断预算下延迟累计 < 30 ms 且失败计数 +1。
- **R12 RX 重排序上限**：`held == 128`（≈2 MB）改为按字节预算推导的 `kReorderMaxHeld`（1 MB / (16 KB + 512 B) ≈ 61 批），仍由 `Ath10kRxReorder*` 属性可观测溢出。

维持现状并说明理由：

- **R08 work loop 内 `IOSleep`**：IOKit 的 work loop 跑在内核线程上，睡眠合法，只是阻塞同环的其它 action；该路径只在 teardown 时触发一次（两次 20 ms）。改为分步续跑会把同步 teardown 变异步，风险显著大于收益，**建议按可接受风险关闭**。
- **R24 后半（构建类错误拆 runtime）**：需要逐阶段梳理 `serviceRuntime` 的重试语义，并重新验证 App 的 cancel/重连恢复路径，单独一批做。

## P2 批次（2026-12-16，版本 1.0.4）

已完成：

- **R04 组重密钥载荷**：`RekeyGroup` 不再把载荷里的 TK 字段写进 `s.temporalKey`（只有 `RekeyPair` 才有新的成对密钥），消除"改一处阶段机就装进全 0 单播密钥"的隐式契约。测试：组重密钥前把 `temporalKey` 填 `0x5a`、载荷前 16 字节填 `0xff`，事后断言 `temporalKey` 未被改写。
- **R23 EAPOL 队列满**：删除"批内 EAPOL 超配额就丢弃整批"的提前返回，改为逐帧丢弃并计数（数据帧不再被牵连）。测试：`eapolCount = 4` 时再投递一帧 EAPOL，断言只增加一次 EAPOL 丢弃、已投递帧数不变。
- **R26 CSA/ECSA Action 帧信道校验**：`receiveStationManagement` 的 Action 路径现在要求 `rxChannel` 等于当前工作信道（未知时保持原行为），阻止快速扫描期间在被扫信道上伪造 CSA 触发切换。测试：同一帧在 149 信道被忽略、在工作信道被受理。
- **R22 QoS 头长度判定**：改为显式的 `llcAt24 / llcAt26` 双向判定，两者都成立时取未剥离的 26 字节头。

**对 R22 原判断的更正**：复查后确认原"可被构造帧误导导致载荷错位"的结论**不成立**——`p[24] == 0xaa` 会同时置上 QoS Control 的 A-MSDU 位，代码会先走 A-MSDU 路径；而 26 字节头布局里 `p[26]` 必然是 LLC 的 DSAP（0xaa），与 24 字节布局要求的 `p[26] == 3` 互斥。真实缺陷只是"两个位置都像 LLC 时缺一条确定性 tie-break"，风险等级应为**低**（健壮性），本次改动属防御性收紧，行为对合法帧无变化。

维持延后：

- **R06 未认证 M1 回退候选态**：要把"候选 PTK/nonce"与"已建立状态"分离，属 supplicant 状态机重构，需要新增重密钥固定向量并重跑 App 侧握手测试，单独一批做。
- **R25 无 PMF**：需要引入 PMF capable 协商或策略层禁用明文 MLML 断链，属能力级改动。

## P3 前两条（2026-12-17，版本 1.0.5）

已完成：

- **R17 邻近 AP 明细默认不发布**：`publishWMIRuntimeProperties()` 的 `Ath10kBSS<n>` 明细循环改由 Info.plist 的 `Ath10kPublishBSSDetails`（默认 `false`）控制，统计计数（`Ath10kBSSAccepted` / `Malformed` / `UnsupportedDropped` 等）照旧发布；`Ath10kPublishBSSDetails` 自身也作为属性暴露。配套 App 走 UserClient 的 BSS 请求，不依赖这些属性。
- **R39 配置脚本不再改写受版本控制的模板**：`configure-open-network.py` / `configure-regulatory.py` 默认写入 `build/local/Info.plist`（首次调用从模板复制），Makefile 用 `KEXT_INFO` 在有覆盖层时优先打包它并打印来源。模板因此不会再出现测试 AP 的 SSID/BSSID。
- 新增契约测试：`tests/test_local_config_overlay.py`（脚本默认目标 + Makefile 优先级）、`test_scan_coverage_contract.test_bss_details_are_opt_in`（明细必须 opt-in）。

打开现场调试明细的方法：

```bash
python3 scripts/configure-regulatory.py --country CN          # 生成 build/local/Info.plist
plutil -replace IOKitPersonalities.QCA6174.Ath10kPublishBSSDetails -bool true build/local/Info.plist
plutil -replace IOKitPersonalities.QCA9377.Ath10kPublishBSSDetails -bool true build/local/Info.plist
make kext                                                     # 自动用上覆盖层
```

## P3 第二批（2026-12-17，版本 1.0.6）

已完成：

- **R21 EAPOL 发送日志降级**：`eapol-tx-submit` 从 Info 降为 Verbose（默认构建不再输出握手元数据）。
- **R40 Makefile 路径加引号 + 空格守卫**：`-isysroot`/`-I`/`-F`/`libkmod*.a`/`mkdir -p`/`-o`/`rm -rf` 全部加引号；仓库路径含空格时 make 直接报错（`仓库路径包含空格：…`），避免 `rm -rf` 被拆参数误删。
- **R41 App 构建脚本参数校验**：`build-connectivity.sh` 拒绝含 `/`、`.`、`..` 的 bundle 名（防止产物写到 build/ 之外），并校验版本号为 `major.minor.patch`（版本号会原样嵌入 Info.plist XML）。
- **R42 `.gitignore`**：新增 `*.tmp`（`prepare-firmware.py` 中断会留下 `Ath10kPayload.hpp.tmp`）。
- 契约测试：`test_makefile_dependencies.test_path_variables_are_quoted_and_spaced_root_is_rejected`、`test_local_config_overlay.test_app_build_validates_name_and_version`。

明确延后（需要产品决策或 UI 验证）：

- **R18 / R20 App 口令内存与回填**：这两条要重排 `Main.mm` 的口令流转（用 `NSMutableData` 承载并显式擦除、取消 Keychain 明文回填），改完必须在真机上点一遍"选网络→输密码→连接→重连"的完整流程，不适合盲改。
- **R43 bundle identifier**：改名会影响 Keychain 条目、`SMAppService` 登录项注册与既有用户数据迁移，属发布决策。
- **R35 CI action 按 SHA 固定**：需要各 action 的实际 40 位 commit SHA，我不能凭空生成（写错会让 CI 直接失败）。

## P3 第三批：构建完整性（2026-12-17，不改变内核二进制）

已完成：

- **R37 生成头与固件准备**：`prepare-firmware.py` 改为 `tempfile.mkstemp` + `fsync` + `os.replace`（唯一临时文件，无固定 `.tmp` 竞争）；Makefile 增加生成头依赖，使 `make -j` 不会早于生成步骤开始编译（R46 后路径改为 `build/Ath10kPayload.hpp`）。
- **R38 监管数据钉死**：`generate-regulatory.py` 新增 `PINNED_SHA256`（`db.txt` / `regd.h` / `regd_common.h`），输入被改动直接报错；新增 `--check` 模式比对提交的 `Ath10kRegulatoryData.hpp` 是否逐字节一致；`make kext` 依赖新的 `check-regulatory` 目标，CI 与本地同时生效。
- **R36 发布件签名透明化**：CI 不再依赖对 ad-hoc 签名恒通过的 `codesign --verify` 作为来源证明，改为在 `BUILD-INFO.txt` 里显式记录 `Kext signing` / `App signing` / `Notarized: no` 与两个二进制的 SHA-256，并在步骤摘要里声明"未做 Developer ID 签名与公证，--verify 只证明 bundle 完整性"。
- 新增契约测试：`test_release_packaging.py`（3 条）、`test_regulatory_data_sync.py`（2 条）、`test_makefile_dependencies` 增加 payload 依赖与原子写断言。

**本批不需要重新部署**：内核源码未改动，`make -B kext` 重建后的二进制与已部署的 1.0.6 逐字节一致（SHA-256 `3275197090d8d6bd…`、UUID `1FE09E64-…`）。

## R06 supplicant 候选态隔离（2026-12-17，版本 1.0.7）

问题回顾：`state` 同时表示"已建立"和"候选重密钥"，未认证的 M1 会把 `state` 从 3 打回 2，于是
(a) 组密钥重密钥分支（要求 `state >= 3`）被冻结最长 10 秒且可被反复刷新；
(b) 攻击者可用自选 ANonce 无限次驱动 STA 生成 M2（离线爆破素材）。

改动（`src/shared/Ath10kSupplicant.hpp`）：

1. **候选与已建立状态分离**：候选期间 `state` 保持 3，改由 `pairRekey` 标记候选；`pairwisePending()` 只看 `pairRekey`。新 M1 只有在没有候选时才创建候选材料（SNonce/PTK），已有候选时只接受同一轮重传（重发同一份 M2），不再重新生成 nonce。
2. **组密钥重密钥不再被冻结**：`mic()` / `unwrap()` / `response()` 增加 KCK/KEK 参数；组密钥路径固定用 `establishedPTK`，因此候选存在时真实 GTK 重密钥照常可用。
3. **候选 M3 走校验路径**：`state >= 3 && !pairRekey` 才进入"已建立 M3 重传"快捷分支；有候选时走正常 MIC 校验与密钥提升（`PairKeys`）。候选密钥数据非法时取消候选并返回 `Ignore`，不再 `Fatal` 拆链路。
4. **未认证 M1 冷却**：`receiveAt()` 提供时间戳，两次候选创建之间至少间隔 `kPairRekeyCooldownMs = 5000`；直接调用 `receive()`（时间戳为 0）保持原行为，旧调用方与测试不受影响。

新增回归（`tests/test_security.cpp::candidateIsolationTests`）：

- 候选存在期间真实 GTK 重密钥仍返回 `GroupKeys`，随后真实 M3 仍能把候选提升为 `PairKeys`（改动前这里会 `Ignore`，属结构性验证）；
- 伪造 M1 在冷却窗口内被拒（3000/5999 ms → `Ignore`），窗口结束后（6000 ms）恢复，且已建立 PTK 未被破坏。

部署说明：supplicant 只在 `app/Main.mm` 中使用，**kext 逻辑未变**；本次需要替换的是 App bundle。

## R24 后半：运行时错误分级（2026-12-17，版本 1.0.8）

问题：`serviceRuntime()` 的任何错误都经调用方 `endWMIRuntime(error)` 拆掉整个 WMI/HTT 运行时——包括"状态机无法构造下一条命令"这类纯参数/阶段不自洽的错误，代价是重载固件、重建环与中断。

改动：

- `Ath10kConnection.hpp` 新增 `associationLevelError()`：只把**关联/维护/扫描/信道切换**的命令构建失败（`connection-command-build`、`management-build`、`ap-probe-build`、`ap-maintenance-build`、`security-command-build`、`disconnect-command-build`、`channel-switch-build`、`stats-maintenance-build`、`radio-maintenance-build`、`scan-build`、`scan-stop-build`、`scan-channels-build`）判为关联级。**WMI 引导链**（`wmi-echo-build` / `vdev-create-build` / `rx-setup-build` / `radio-build`）与所有 `*-timeout`、DMA 不确定错误仍按运行时级处理。
- `serviceRuntime()` 出口：关联级错误改为 `connectionFailure()` + `cancelRequested` + `networkLink(false)` + 发布状态，并返回 `nullptr`，运行时保持存活。
- 测试：`test_connection.cpp` 增加 13 条分类断言（含"引导链构建失败必须仍拆运行时"的反例）。

## R19 Keychain 迁移到数据保护钥匙串（2026-12-17，仅 App 改动）

问题：条目落在文件型 login keychain，ACL 绑定 ad-hoc 签名的 cdhash——每次重建 App 都可能读取被拒或反复弹授权；新增条目才设 `kSecAttrAccessible`，`SecItemUpdate` 路径没有。

改动：

- `app/Ath10kSSID.h`：`SSIDKeychainBaseQuery(ssid, dataProtection)` 统一构造查询；`SSIDKeychainQuery()` 现在带 `kSecUseDataProtectionKeychain = YES`，新增 `SSIDLegacyKeychainQuery()` 只用于迁移读取与清理。
- `app/Main.mm`：
  - 读取：**先 data protection，再 legacy**，两条都找不到才算没有；非 `errSecItemNotFound` 的状态照旧记日志（含 `data-protection=` 标记）。
  - 保存：写 data protection，accessibility 用 `kSecAttrAccessibleWhenUnlockedThisDeviceOnly`；成功后删除旧文件型条目（避免一份口令两份副本）。**若 data protection 写入失败（ad-hoc 签名可能返回 `errSecMissingEntitlement`），自动退回旧钥匙串**，保存能力不因迁移丢失。
  - 删除：新旧两份都删，任一失败则返回失败。
- 测试：`test_app_ssid.mm` 增加 4 条断言（新查询带 DP 标志、legacy 查询不带、service/account 一致）。

环境前提（需真机确认）：数据保护钥匙串通常要求正式签名（Team ID/entitlement）。ad-hoc 签名的 App 可能直接返回 `errSecMissingEntitlement`；届时会走 legacy 回退，功能不变但"换 App 不再弹授权"的收益不成立——日志里 `keychain-write status=-34018 data-protection=1` 就是这种情况的标志。

---

# 剩余任务总表（2026-12-18 状态）

原 46 条中除下列 4 项外均已关闭或处理；R08 与 R01 残留风险已接受，R34 遗留已清理，R46 已改为构建期生成。版本 1.0.1→1.0.10 的批次见下文。

| ID | 级别 | 问题 | 阻塞/依赖 | 建议批次 |
| --- | --- | --- | --- | --- |
| R02 残留 | 架构 | 四次握手密码学校验仍在用户态，内核只做形状与 M3/M4 绑定 | 需把 supplicant 移入内核 | 长期（另行立项） |
| R25 | 中 | 无 PMF，明文 deauth/CSA 仅按 MAC 过滤 | 能力级改动 | C（独立周期） |
| R44 | 中 | 连接状态机无显式转移表 | 3000 行重构 | D（最后） |
| R45 | 低 | `Ath10kPCIDevice` 职责过重（只 8318 行） | 大重构 | D |

批次建议：

- **真机验证**：在 QCA9377 机器上走一遍“选择网络→输入密码→连接成功自动保存→点击已保存网络直连→初始化后自动连接首选网络→AP 踢线后自动切换最强其他已保存网络→失败重试→直接退出”，并确认 Keychain 迁移日志。
- **C（协议能力）**：R25 PMF，单独测试周期。
- **D（工程化）**：R44/R45，建议与功能开发分开排期。

## 批次 A：内核低危小修（2026-12-17，版本 1.0.9）

| ID | 改动 |
| --- | --- |
| R13 | 原始中断 handler 的计数改为 `OSIncrementAtomic`（与 filter 路径一致，多 CPU 并发不丢计数） |
| R14 | PCI 能力偏移字段 `UInt8` → `UInt32`；新增 `pciCapabilityWindowValid(offset,len)`，在能力扫描阶段一次性关掉越界能力（MSI/MSI-X/PCIe/PM），并在 `configureASPM`/`restoreASPM`/`logMSIState`/`runtimeASPM` 使用点显式校验，`offset+0x10` 不再可能绕回配置空间低地址 |
| R15 | `Ath10kDMABuffer` 删除拷贝构造与拷贝赋值（独占 `IODMACommand`/描述符所有权，拷贝会导致双重释放与设备写已释放内存） |
| R27 | 阶段超时改为以"命令真正提交"为基准：`submitted` 后 5 s（`stageSubmitMs`），未提交时 15 s；避免 TX pause/信用等待被误判为阶段超时 |
| R28 | `MulticastFilter` 新增 `overflow` 计数并在 `publishConnection()` 发布 `Ath10kMulticastOverflow` / `Ath10kMulticastDropped`，白名单超容量降级不再静默 |
| R29 | ECSA 缓冲判据改用 `sizeof(ecsa) - 6` 推导（等价 280，但改缓冲尺寸时不会静默栈溢出） |
| R30 | 抑制窗口（扫描/CSA/rekey/EAPOL 暂停）不再无限后移看门狗基准：窗口起点固定一次，超过 `kSuppressLimitMs = 30 s`（扫描最长约 19 s）仍判定链路失效；离开窗口即复位 |

测试：`test_station_maintenance.cpp` 增加抑制窗口有界性用例（29.999 s 内不计丢信标、30 s 触发、离开窗口后基准恢复）。

## App/隐私批次（2026-12-18，基于 1.0.9）

本批关闭 R18、R20、R32、R33；仅 App、注释和文档变化，未改 kext 运行逻辑。

### R18 → 口令改用可擦除缓冲区

- 新增 `app/Ath10kPassword.h`：从 `NSString` 直接编码到 `NSMutableData`（`getBytes:...`，不创建长期 `NSData` 副本），提供长度校验、独立复制与 `AthSecurity::wipe` 清零。
- `app/Main.mm` 的 `_passwordForSave`、`_pendingSwitchPassword`、`_pendingConnectPassword` 全部改为 `NSMutableData*`。读取密码输入框时在局部 `@autoreleasepool` 内编码，并立即清空 `NSSecureTextField`；PBKDF2 后、握手失败、保存 Keychain 后、切换完成、断开、唤醒恢复、连接重试和退出路径都清零并释放缓冲区。
- 从 Keychain 读取时直接把 `CFData` 复制进 `NSMutableData` 后立即 `CFRelease`；`savePassword:` 改为接收 `NSData`，不再构造或持有 `NSString`。菜单栏、自动重连和切换连接都不再把明文写入输入框。
- 说明：`NSSecureTextField` 和 Security.framework 内部仍需暂存用户输入/返回的 `CFData`，公开 API 无法清零它们内部拥有的存储；本改动保证 App 自己的跨流程副本不再以不可擦除的 `NSString`/`NSData` 常驻。

### R20 → 已保存密码曾改为显式选择（后续已被自动保存/直连方案取代）

> 说明：以下复选框行为仅代表该批次的实现；最终产品行为已由文末“Keychain 自动保存与已保存网络直连”批次取消。

- 网络选择只调用 `hasSavedPasswordForSSID:`，查询带 `kSecMatchLimitOne` 但不请求 `kSecReturnData`，不会读出秘密。
- 有保存密码时显示“Use saved password from Keychain / 使用 Keychain 中保存的密码”复选框，默认不勾选；输入框始终不预填。勾选后点击 Connect 才在内部取用，用户开始输入时自动取消勾选。
- 状态菜单直接连接已保存网络、自动重连和断链切换仍可在内部使用 Keychain 口令，但不经过输入框；失败重试提示继续使用存在性检查。

### R32 → 扫描国家码不再取 `NSLocale`

- App 删除 `fillScanCountry:` 及所有调用，`Scan` 请求保持 `length=0`；不再用 macOS 区域/语言设置推断实际所在地。
- 监管策略仍由驱动的 `Ath10kCountryCode` 决定，可通过 `scripts/configure-regulatory.py --country XX` 写入 `build/local/Info.plist`；默认 `00` 不启用特定国家规则。`Ath10kControl.hpp` 保留显式调用者传入 `data[0..1]` 的可选 ABI，但配套 App 不使用。
- README 与 `Ath10kControl.hpp` / `Ath10kUserClient.cpp` 注释已同步。

### R33 → 退出前确认（后续已按产品要求移除）

> 说明：以下确认框与该批次的退出文案后来被产品要求取消；最终行为为直接退出，见文末“App 交互、排版与测速审查收尾”。

- 新增 `applicationShouldTerminate:`：没有活动会话时直接退出；`_session` 为真时弹出警告，默认按钮为“Quit and Disconnect / 退出并断开”，取消则返回 `NSTerminateCancel` 并保持连接。中英文文案已补齐。

### 回归覆盖

- `tests/test_app_ssid.mm`：UTF-8 口令缓冲、复制独立性、清零、8–63 字节边界。
- `tests/test_app_contract.py`：选择不读取/不回填秘密、显式复选框、连接时才取用、三类自动连接不走输入框、口令缓冲清理路径、退出确认及双语文案。
- `tests/test_scan_coverage_contract.py`：App 不含 `NSLocale`/`fillScanCountry`，README 指向驱动监管配置。

未完成项（历史）：该批次当时尚未在真机 UI 上点验新复选框、连接中退出确认和 Keychain 迁移；其中密码复选框方案随后已由自动保存/直连批次取代，最新验证范围见文末。R19 的 data-protection Keychain 在 ad-hoc 签名下仍可能回退旧钥匙串，需以真机日志为准。

## 边界收敛批次（2026-12-18，版本 1.0.10）

本批处理 R35、R08、R31、R43，并随独立 bundle identifier 把版本推进到 1.0.10。

### R35 → GitHub Actions 固定到完整 commit SHA

- `actions/checkout` 固定到 `d23441a48e516b6c34aea4fa41551a30e30af803`（v6.1.0，两处）。
- `actions/upload-artifact` 固定到 `cf430e030ddbb5b0abf93d22962f4752f3646cd9`（v7.0.2）。
- `actions/download-artifact` 固定到 `9000827ccba6bdab643e8b6fd33ac0654aef8333`（v8.0.2）。
- `tests/test_release_packaging.py` 新增契约：所有 `uses:` 必须是 `owner/repo@40位十六进制SHA`，并核对上述三个 SHA。

### R08 → 接受风险关闭

决定不改两次 20 ms 的 teardown `IOSleep`。IOKit work loop 运行在内核线程，睡眠合法；该路径只在停止/quiesce 时触发一次，改成可重入分步异步 teardown 会改变资源释放顺序和同步完成语义，风险大于收益。若以后把它移到高频路径或要求 40 ms 级严格延迟，再重新评估。

### R31 → 明确不支持隐藏 SSID

- 选择产品决策：当前版本不提供隐藏网络连接。驱动的 BSS 缓存会丢弃隐藏条目，也没有 directed probe；仅保留 `Connect index 1` 形状并不足以形成可用链路。
- 删除 `Ath10kControl.hpp` 中“Info bit 128 宣称隐藏网络可用”的错误描述（bit 128 实际表示可重用 Disconnect），注明 `Connect index 1` 仅保留给未来 directed-probe 支持，当前不宣称可用。
- App 底栏及中英文文案、README 安全支持表均明确写出 hidden-SSID networks are not supported / 不支持隐藏 SSID 网络。
- 契约测试覆盖 ABI 注释、App 文案和 README；不改变现有 kext 筛选行为。

### R43 → 独立 fork 标识与旧 Keychain 迁移

- Kext：`io.github.zjrfork.driver.ath10kmac`（Info.plist 三处与 `kmod_info.c`）；App：`io.github.zjrfork.ath10kconnectivity`（构建脚本）。版本推进到 **1.0.10**，并同步 `kmod_info.c`、UserClient/PCIDevice 版本与恢复测试。
- 当前 Keychain 服务改为新 App 标识；读取顺序为：新服务 data-protection → 旧服务 `br.com.jonasw8.Ath10kConnectivity` data-protection → 新服务文件型回退 → 旧服务文件型。旧条目仍可参与“使用已保存密码”和自动重连。
- 新保存优先写新服务 data-protection，成功后删除旧 data-protection、新文件型回退与旧文件型副本；无 entitlement 环境回退到**新服务**文件型，不回写上游命名空间。删除/Forget 会清理四种位置并仅在全部成功或不存在时报告成功。
- `configure-open-network.py` / `configure-regulatory.py` 可读取旧 ID 的 `build/local/Info.plist`，在保留本地 SSID/监管配置的同时同步模板的新标识与版本，避免旧覆盖层继续打包成上游 kext。
- App 标识变化会让 macOS 把 Launch at Login 当作新登录项；README 明确升级后重新勾选一次。Window/菜单栏身份和 Keychain 服务名独立于上游，避免同机覆盖。
- 测试：`test_app_ssid.mm` 校验新旧服务、二进制 SSID 服务、读取/迁移查询列表；`test_app_contract.py` 校验读取、保存清理、删除都使用统一查询集合；`test_version_sync.py` 校验 kext/App/脚本标识一致且构建产物不残留旧标识；`test_connection_config.py` / `test_regulatory_config.py` 校验旧本地覆盖层会迁移到新标识与当前版本。

真机确认（2026-12-19）：新 bundle identifier 的可选检查（旧标识升级后重新输入密码、ad-hoc Keychain 回退日志与 `Launch at Login` 重新注册）已由用户部署验证正常。

---

## Keychain 命名空间收紧与系统授权框修复（2026-12-18，仅 App，版本仍 1.0.10）

### 命名空间
- 删除 App 对上游 `br.com.jonasw8.Ath10kConnectivity` 的读取/迁移逻辑；`SSIDKeychainReadQueries` 只保留本仓库服务 `io.github.zjrfork.ath10kconnectivity` 的 data-protection 与文件型回退，`SSIDKeychainMigrationQueries` 只清理当前服务的文件型重复条目。
- 旧的 3 条上游钥匙串条目仍在用户 Keychain 中，但 App 不再读写；升级后需要为每个已保存网络重新输入一次密码，之后保存时写入本仓库命名空间。

### 授权框无法输入的原因
真机日志（21:27:33）显示：
- `securityd` 因 file-based 钥匙串条目 ACL 不匹配（ACL 内只有历史 ad-hoc 构建的 cdhash，不包含当前 App 签名）触发 `confirm-access-password`，由 `SecurityAgent` 弹出登录钥匙串密码确认框；
- 读取发生在状态菜单项 action 内（菜单仍在 tracking），`SFAuthenticationWindow` 从非活动 App 置前，键盘焦点留在菜单/App；提示框显示约 24 秒后菜单关闭，随后 `keychain-read status=-128`（`CSSMERR_CSP_USER_CANCELED`），对应“弹框但无法键入”。

### 修复
- 状态菜单触发且可能访问钥匙串的动作（`selectNetworkFromMenu:`、`connectSavedNetwork:`、`forgetNetworkFromMenu:`）改为 `dispatch_async` 到主队列，等菜单关闭后再执行；`runAfterMenuTracking:` 先 `[NSApp activateIgnoringOtherApps:YES]`。
- `connect:` 在读取已保存密码前也先激活 App。
- 数据保护钥匙串在 ad-hoc 签名下写入仍会返回 `errSecMissingEntitlement`（-34018），因此继续保留当前服务文件型回退；每次重建 App 导致 cdhash 变化后，读取已有 file-based 条目仍可能要求一次登录钥匙串授权，但此时对话框应可获得键盘焦点。

---

## Bundle identifier 调整（2026-12-18，版本 1.0.11）

- kext bundle id：`com.github.zjr-attention.Ath10kMac`（Info.plist 三处、`kmod_info.c`）。
- App bundle id：`com.github.zjr-attention.Ath10kMacApp`（`scripts/build-connectivity.sh`）。
- App Keychain 服务同步为新 App id：`com.github.zjr-attention.Ath10kMacApp` / `.BinarySSID`；不再读取 `br.com.jonasw8` 或上一版 `io.github.zjrfork` 的条目，升级后需重新输入一次密码。
- `configure-open-network.py` / `configure-regulatory.py` 仍接受 `br.com.jonasw8.driver.ath10kmac` 与 `io.github.zjrfork.driver.ath10kmac` 作为旧本地覆盖层的迁移来源，并同步到当前模板标识与版本。
- 版本推进到 1.0.11（模板 / `kmod_info.c` / UserClient / PCIDevice / 恢复测试同步）。
- 测试：`test_version_sync` 校验新标识且产品文件中无上一版 fork 标识；`test_app_ssid` / `test_app_contract` 校验新 Keychain 服务；`test_connection_config` / `test_regulatory_config` 覆盖上一版 fork 标识的本地覆盖层迁移。

---

## Keychain 自动保存与已保存网络直连（2026-12-18，仅 App，版本仍 1.0.11）

- 删除“Use saved password from Keychain / 使用 Keychain 中保存的密码”复选框，以及对应的内部选择状态；R20 的显式勾选 UI 由本节产品决定取代。
- 每次 WPA2 连接前按“输入框中的新密码 → 待处理连接密码 → Keychain 已保存密码”的顺序取口令。用户输入始终优先，连接成功后写回并清理待处理缓冲区；没有输入时自动读取 Keychain，因此点击已保存网络即可直接连接。
- `saveSuccessfulConnection` 不再依赖自动重连开关：链路成功后自动保存密码并更新已保存网络优先级。Keychain 保存失败时仍显示错误，不把未保存口令的网络加入快速连接列表。
- 自动重连曾短暂改为独立的复选框；该复选框随后在下一节移除。密码自动保存、成功连接后更新 Keychain 以及已保存网络直连均不依赖该开关。
- 自动读取的口令只在内部可擦除缓冲区中使用，不回填 `NSSecureTextField`；等待系统钥匙串授权前仍先激活 App，状态菜单触发的动作仍在菜单关闭后执行。
- 测试：`test_app_contract.py` 覆盖旧复选框移除、输入优先、成功后自动保存已保存网络直连及双语文案；自动重连开关随后也在下一节移除，并由对应契约确认无残留；`app_localization` 校验新增/删除后的中英文键一致。

---

## App 交互、排版与测速审查收尾（2026-12-18，仅 App，版本仍 1.0.11）

### 自动重连与首选网络

- 删除“Reconnect automatically to saved networks / 自动重连已保存的网络”复选框、`rememberChanged:` 回调、`_remember` 状态及 `Ath10kRememberAndReconnect` 偏好；中英文对应旧文案同步删除。
- 应用启动且驱动初始化完成后，首次扫描结果会触发 `connectPreferredSavedNetwork:`：按 `savedProfiles` 顺序选择首个当前可连接的已保存网络，因此“Make Preferred”置顶的首选网络优先；首选不在范围内、已被排除或不可用时继续尝试下一个可用网络。
- 普通启动/重连路径仍使用 `connectPreferredSavedNetwork:` 的优先级选择，SNR 只写入 `auto-reconnect-start` 日志。AP 主动踢线（`wasAuthorized || apKick`）改走 `connectKickRecoveryNetwork:`：记录被踢 SSID 后调用 `connectSavedNetworkPreferringBestSignal:YES excludingSSID:...`，在其余可连接的已保存网络中选 SNR 最高者；若没有其他可用已保存网络，才回退重试被踢网络。缓存行优先，无候选时再等待新扫描结果复用同一策略。
- 自动重连仅在 `_manualDisconnect == NO`、`_autoConnectAttempted == NO`、`!session` 且 `!disconnecting` 时触发，避免用户手动断线或已连接状态下的扫描把连接切走。
- 手动切换后的 120 秒 `_switchPreferredSSID` 临时优先仍保留，但 `makePreferredNetwork:` 会同时清空它，确保用户新设置的首选立即生效。
- 已保存网络在授权前因密码问题连接失败时，`failConnection:` 现在优先于自动重连回退处理：按失败 SSID/security 调用 `selectNetworkForSSID:` 选中对应条目，清空密码框，打开 Wi-Fi 设置窗口并聚焦密码输入；只有非提示类自动恢复失败才继续排除目标并尝试其余已保存网络。AP kick 或已授权后的断链仍走自动重连。
- 状态文案区分“首选的已保存网络”“信号最好的已保存网络”或中性的“正在重新连接 %@…”；README 已同步说明初始化首选与 AP 踢线后的最强备选规则。

### 窗口排版与文字样式

- 删除“使用 Keychain 中保存的密码”复选框后，网络卡片从 201 pt 收缩；随后网络提示和“密码”标签由 10 pt 提高到正文 12 pt，并重新压缩卡片内的层级间距：标题到提示、下拉框到密码标签的空白明显收紧，提示→下拉框与密码标签→输入框的视觉间距统一，卡片最终高度为 158 pt，上下保留 14 pt 内边距，见 `app/Main.mm:2177`。
- 卡片标题统一为 14 pt 加粗、20 pt 行高、顶部 14 pt 内边距；状态卡片高度由 100 pt 调整为 116 pt，状态说明保持双行空间。
- 新增 `LineHeightTextField` 与 `kTextLineHeightScale = 1.4`，以 `ceil(font.pointSize × 1.4)` 统一行高，并在 `stringValue`/`attributedStringValue` 更新后重新应用段落样式。标题 22 pt → 31 pt，副标题/状态说明/页脚 12 pt → 17 pt，网络提示/密码标签 12 pt → 17 pt，卡片标题 14 pt → 20 pt。
- `TextHeight` 使用相同归一化行高测量多行标题、副标题与页脚，布局高度与实际渲染一致；`LineHeightTextField` 同时覆盖动态更新的状态文本。
- 窗口顶部内容留白由 14 pt 收紧至 8 pt（`kWindowTopInset`）。网络提示、“密码”标签和状态说明统一使用 `NSColor.secondaryLabelColor`，修复此前“密码”标签使用默认前景色造成的颜色不一致。

### 回归验证

- `tests/test_app_contract.py` 新增/更新：初始化自动连接首选网络、AP 踢线排除原网络并选择最强其他已保存网络、无其他候选时回退原网络、无 `_remember` 状态、按优先级选择及回退、Make Preferred 清除临时切换优先、已保存网络密码失败优先弹窗并选中对应条目、卡片高度与控件坐标、标题统一、行高归一化、次要文字颜色、顶部留白、双语文案及旧文案删除。
- 退出行为：按最新产品要求删除 `applicationShouldTerminate:` 确认框及“Disconnect Wi-Fi and quit?” / “Quit and Disconnect”等中英文文案；退出时不再弹确认框，由 `applicationWillTerminate:` 直接清理口令、计时器和驱动连接。`test_quit_is_immediate_without_confirmation` 固定该行为。
- `tests/test_app_wire.cpp` 覆盖 Info[112..119] 实时 RX 计数器的长度、版本与高低 32 位解析；`tests/test_recovery.cpp` 覆盖驱动输出长度 120 与 64 位累计字节编码。
- 最近一次本地验证：`python3 -m unittest discover -s tests -p 'test_*.py' -q` 共 123 项通过；`make kext` 构建及符号检查通过；`scripts/build-connectivity.sh` 构建成功。
- 2026-12-19 用户已部署并确认真机检查正常：新版 UI、首选自动重连、AP 踢线备选、密码失败回填、实时测速与直接退出均无问题。

### 网络测速精度修复

- 根因：此前 App 通过注册表属性 `Ath10kDataRxBytes` 测速，而该属性只在 `publishConnection()` 维护周期发布，通常约 1 秒一次；App 又约每 1 秒独立采样，二者相位不一致时会读到未更新或跨两次更新的快照，造成瞬时偏低/归零或约翻倍的假波动。
- 修复：`AthControl::Info` 扩展 `data[112..119]`，由 `fillControlInfo()` 输出 `_connection.rxBytes` 的实时 64 位小端累计值，并将 Info 有效长度从 112 增至 120；`AthApp::deliveredRxBytes()` 负责严格边界/版本解析，`sampleTrafficRateForStatus:` 优先使用 Info 实时值，注销表属性仅在旧 kext 不支持扩展时作为兼容回退。
- 采样时间改为读取完成后获取，`TrafficRate::sample()` 用实际间隔计算，沿用计数器回退/驱动代次/链路断开/超过 5 秒间隔保护；算法见 `app/Ath10kTrafficRate.hpp:13`，采样见 `app/Main.mm:1657`。
- 计数口径仍是成功交给网络接口的以太网帧字节数（含 14 字节以太网头，不含 Wi-Fi 帧头/PHY/FCS/重传/管理帧），属于下载 goodput 而非空口协商速率；界面使用十进制字节/秒（K/s=1000 B/s，M/s=1000000 B/s），与 Mbps 比较需除以 8。
- 本轮按产品要求不处理签名/公证/Keychain entitlement 权限问题；最新版 App 与 kext 真机联调已由用户确认正常。
