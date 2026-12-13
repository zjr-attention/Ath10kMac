# V8 App 功能更新与验收（2026-12-12；V8.2 已构建运行，V8.3 开发中）

## 范围与基线

基于用户上传的 V7 `Ath10kMac.zip`；V8–V8.3 为 App 更新，Kext、Firmware、MacKernelSDK、Control ABI 1、1.0.0 版本与 BootFix-B.3b BuildTag 不变。**不再安排性能基准测试**，保留历史结果，不把 RX Reorder 预算（11）等优化标记为完成。长时间睡眠及第三轮后续睡眠按此前指示暂缓。实时网速只是被动读取正常业务字节计数，不生成流量，不是测速。V8.3 新增的 Ath10k Wi-Fi 开关只控制驱动用户意图，不替代 macOS 网络接口开关。

## 已实现（源码）

| 编号/范围 | 实现 | 验收 |
|---|---|---|
| 用户 UI 请求 | 菜单栏保存/附近网络及设置页列表去掉加密类型文字；锁形图标、原始 SSID、安全类型绑定、支持性判断不变；同名冲突附信道及 BSSID 尾部 | 静态契约通过，原生 UI 待验 |
| 用户实时网速请求 | 设置页复选框默认关闭、NSUserDefaults 持久化；菜单栏单行仅显示 ↓ 下行，最小 KB/s，较大值 MB/s/GB/s；读取当前 UserClient 对应 Ath10k 服务的 64 位 RX 累计字节数，约 1 秒采样；断开、重启、计数回退、缺失采样及 >5 秒间隔重建基线 | C++ ASan/UBSan、静态契约通过；V8.2 构建运行已由用户确认，速率行为仍待功能验收 |
| 20/21 扫描取消 | App 发起的扫描期间 Scan 按钮变为 Cancel；使用已有 Scan index=1，等待 Status terminal；不把取消请求当作完成，拒绝使用取消/失败的部分结果自动连接；记录 driver-cancelled/failed，保留内核 STOP_SCAN 的 DMA/Credit/超时策略 | wire/scan/静态契约通过；真实 STOP_SCAN 取消及超时仍待验 |
| 22/26 连接诊断 | App 连接/断开请求返回码、完成、授权、link-down、自动重连、Restart 请求返回码，统一 [connection] 分类；V8.3-app build stamp | Host/静态契约通过，真机日志待验 |
| 28 凭据诊断 | Keychain read/update/add/delete 实际 OSStatus；不打印密码、SSID、PMK 或密钥；保留原 Keychain 查询、保存及删除策略 | **已解决（2026-12-12 目标 Mac 取证）**：写入 10 次 `keychain-update status=0` 无异常；读取出现的 `-128`（errSecUserCanceled）经用户确认是手动拒绝授权弹窗，属预期行为，不修复；当前 V8.5 构建读取成功；探针 add/update/read/delete 均 `errSecSuccess`；历史 secd -34018 确认为 secd 内部噪音，不是 SecItem API 最终返回值；同日真机完成删除全生命周期（`keychain-delete status=0` 两次、read=-25300、add=0、update=0），问题 16 同步收口 |
| V8.6 改密码重连 | Connect 遇 kIOReturnBusy 且 disconnect 进行中（Status flag 64）时保留 supplicant/pending 状态，0.5 秒轮询（上限 30 秒）后自动重发 Connect；新增 `[connection] connect-retry` 日志；BuildTag `V8.6-app` | 根因取证完成（两次 0xe00002c7 → 第三次成功）；严格警告编译链接通过、契约 16/16、本地化 4/4、Python 73 项 72 通过（唯一失败为 #18）；真机构建与改密码场景复测待做 |
| V8.7 扫描卡死修复 | tick 的 `!_driver \|\| _failed` 早退分支一次性解除 `_scanInProgress/_scanCancelRequested/_waitingForInitialScan`（无驱动或失败态下扫描永远无法被消费，60 秒兜底不可达）；`recoverAfterWake` 超时与隔离区两条 `_failed` 直设路径补齐状态清理；新增 `recovery-start/deadline/quarantine` 日志；BuildTag `V8.7-app` | 驱动侧探针取证 `flags=0xe83`、scan-done=1、count=28（驱动早已扫完，卡死纯在 App）；`sample` 证实 tick 卡在早退分支；契约新增锚点、Python 74/74 OK、严格警告编译通过；真机复测待做 |
| V8.8 保存网络失败引导重输 | 新增 `failConnection:ssid:security:`：仅连接域失败（stage 0/11、supplicant Fatal、EAPOL 超时/发送失败 5 处）接入；已保存网络失败时自动打开面板、选中该网络、清空密码框并聚焦，文案"密码可能已更改"；驱动级失败 9 处保持 `fail:` 不引导；BuildTag `V8.8-app` | **真机验收通过（2026-12-12）**：改 AP 密码 → 面板立即弹出 → 输新密码连接成功（22:46:26 link-authorized + keychain-update）；契约含驱动级失败不引导反向断言、en/zh 本地化覆盖；Python 75/75 OK |
| V8.9 提示残留修正 | 用户反馈输入新密码时失败提示仍在：`_password.delegate=self` + `controlTextDidChange:`，开始输入且标题为"Password may have changed"时清空提示正文；`failConnection` 补 `connect-failed prompt=` 日志；Controller 补 `<NSTextFieldDelegate>`；BuildTag `V8.9-app` | 契约新增输入清除与日志锚点；Python 75/75 OK、编译 0 错误；真机复测待做 |
| V8.10 射频失败不弹密码面板 | stage 0 失败点区分错误类别：`management-tx-failed`/`management-response-timeout`/`ap-probe-timeout` 走普通 `fail:`（AP 踢客户端/管理帧无应答 ≠ 密码错）；密码相关失败仍走 `failConnection:` 引导；BuildTag `V8.10-app` | 取证：22:55:40 新密码连接成功后 12 秒被 AP 踢（`management-tx-failed`+Disassociation reason 1，2.4G 信道 8）——密码正确属 AP 侧问题；Python 76/76 OK；路由器重启建议已给出 |
| V8.11 连接失败非终态 + 授权判别 | `failConnection` 在 `fail:` 后置 `_failed=NO` 并重建菜单（连接域失败回到空闲态，条目/开关恢复）；密码提示改由 `_authorized` 判别（曾授权后被踢 = 非密码问题不弹；未授权失败弹面板），替代失效的 error 字符串门控；stage 0 统一走 `failConnection:`；日志 `connect-failed prompt=%d authorized=%d`；BuildTag `V8.11-app` | 取证：驱动健康（flags=0xe83/count=30）但 UI 停在 unavailable = `_failed` 终态错误；Python 76/76 OK、编译 0 错误；真机复测待做 |
| V8.12 被踢自动连信号最优 | 授权会话被踢：复位自动重连 + 触发全新扫描，不弹面板不进终态；`loadNetworks` 自动重连改为全量候选按 SNR 择优（取代保存顺序优先）；全部已保存网络不可用时才弹开设置面板并停止本轮重连；BuildTag `V8.12-app` | 契约 `test_kick_recovery_reconnects_best_signal_before_panel`；Python 77/77 OK、编译 0 错误；真机验收待做 |
| V8.13 切换意图跨扫描保留 | 已连接状态切换另一已保存网络失败修复：disconnect 会取消在途扫描 → disconnect-complete 后 `connect:` 静默失败且意图已丢；现在切换分支先查扫描就绪性，未就绪则保留 `_pendingSwitchSSID` 并触发新扫描；`loadNetworks` 优先消费挂起切换（先于自动重连）；BuildTag `V8.13-app` | 取证：23:21:48 第二次切换后 2.5 分钟无 connect-request；契约 `test_switch_intent_survives_cancelled_scan`；Python 78/78 OK、编译 0 错误；真机验收待做 |
| V8.14 切换粘性优先 | 切换成功后 3.5 秒被 AP 踢 → 信号最优恢复连回原网络，用户感知"切换失败"；新增 `_switchPreferredSSID/_switchPreferredUntil`（120 秒），两条切换连接路径置位，自动重连权重 `preferred ? UINT32_MAX : snr`，粘性期恢复优先落回切换目标；日志 `auto-reconnect-start snr=%u switch=%d`；BuildTag `V8.14-app` | 取证：23:30 时间线（authorized → link-down → auto-reconnect 回原网络）；契约 sticky 锚点；Python 78/78 OK、编译 0 错误；真机验收待做 |
| V8.15 切换快路径 | 切换慢根因：disconnect 取消在途扫描 → 须等 10+ 秒完整扫描才有目标数据；现在置意图时缓存目标 BSS 行 `_pendingSwitchRow`，disconnect-complete 后扫描就绪用最新数据、否则直接用缓存行连接（`connect:` 优先消费缓存行），钩子兜底，清理点防残留；日志 `switch-connect scan-ready=%d row-cached=%d`；BuildTag `V8.15-app` | 契约 `test_switch_fast_path_skips_scan_after_disconnect`（5 点断言）；Python 79/79 OK、编译 0 错误；真机验收待做 |
| V8.16 连接态扫描快速计划 | 驱动连接态扫描本不断网（固件 off-channel + home channel 回跳，keepConnected 保留 BSS）；缺口是手动 refresh 连接态仍发全信道 manual-full（离线长、AP 丢 beacon 踢人风险）；现在 `refresh:` 按 link up（bit4）选择：链路在用 connected-fast（非 DFS 信道 + 短 dwell），链路不在才全信道；BuildTag `V8.16-app` | 契约 `test_connected_refresh_scan_uses_fast_plan`；Python 80/80 OK、编译 0 错误；真机验收待做 |
| V8.17 扫描取消残留阻塞连接（Kext） | 第二次切换失败根因：断开取消在途扫描后 `_wmiScan.cancelRequested` 残留，Connect gate `connect-scan-not-ready` 永久拒绝后续连接；transportComplete 取消完成分支清标志、status=`scan-cancelled`；时序闭环：断开等取消完成才推进 → disconnect-complete 时标志已清 | `test_wmi_scan.cpp` 取消完成断言通过（沙箱）；Python 80/80 OK；真机验收：连接态扫描后连续切换 ≥2 次 |
| V8.18 切换连接 Busy 自愈 | 真机日志：disconnect-complete 后快路径 connect 返回 0xe00002c7（Busy），App 重试条件（flag64）不成立直接失败；现在 `connect:` 对 Busy 无条件进入重试（0.5s 轮询，flag64 清除后自动重发），断开尾巴/门控竞争均可自愈；失败取证下沉 App 日志（`connect-busy`/`connect-failed` 含 flags/stage）；内核日志两次取证为空；BuildTag `V8.18-app` | 契约 `test_connect_busy_retry_covers_gate_contention`；Python 81/81 OK、编译 0 错误；真机复测待做 |
| V8.19 configured-bss-not-found 根因（Kext） | IORegistry 残留 `Ath10kConnectionError="configured-bss-not-found"`：切换 → disconnect 取消在途扫描 → 旧实现扫描发起清空 `_wmiBSS` 缓存 → validateBSSSelection 找不到目标；首版快照回滚方案已被 V8.20 取代 | 取证：IORegistry 属性 + App 日志；Python 81/81 OK |
| V8.20 扫描生命周期改造（Kext+App） | 按用户规范：发起扫描不清缓存、新增 `_wmiScanPending` 临时列表、beacon 双写（pending 收集 + live cache update-or-append 按 SNR 降序）、完成时临时列表覆盖缓存并清理、取消/失败保留缓存；App 发起扫描不清 UI 列表/密码，tick 中 `status.count` 增长即渐进刷新（`loadNetworksProgressive:`），完成全量重建；根治切换 configured-bss-not-found | `test_wmi_scan.cpp`/`test_kernel_stack.cpp`/`test_control.cpp` 断言更新通过；契约 `test_scan_keeps_cached_list_and_merges_progressively`；Python 82/82 OK、编译 0 错误；BuildTag `V8.19-app`；真机验收：扫描中列表逐条出现不清空、取消后缓存保留、连续切换 ≥2 次 |
| V8.21 deauth 取证 + 授权前被踢不弹密码面板 | 取证（IORegistry MLME 诊断轮询绕过取不到的内核日志）：AP 在重关联后 <1 秒发 Deauth reason=1（信道 8，两次一致），授权前打断握手且误弹密码面板；新增 `IsAPKickError()`（8 个驱动 AP 侧错误串），`failConnection:` 加 `apKick:` 参数——AP 侧失败（授权前或后）一律走踢人自愈重连（切换粘性保留），非 AP 错误仍弹密码面板；日志加 `ap-kick=%d`；同一窗口 6 次 connect 全 0x0，V8.17–V8.20 修复真机生效确认 | 契约 `test_ap_side_pre_auth_failure_retries_instead_of_password_panel` + 3 个既有契约锚点更新；Python 83/83 OK、编译 0 错误；BuildTag `V8.20-app`；真机验收：被踢不弹面板、`ap-kick=1`、数秒自动重连 |
| V8.22 Deauth 错误串回滚竞态（Kext+App） | 切换"部分失败"取证排除扫描状态（connect 全 0x0）；真机根因：Deauth 置 `s.error="ap-disconnected"` 后同瞬断开回滚 `resetDisconnected` wipe 掉错误串 → App 轮询只见 "none" → V8.21 分类失效误弹面板；修复：`resetDisconnected` 保留 `s.error` 跨回滚（Connect 接受时已有清理点）；App 失败路径补原始错误串日志 `connect-stage-failed error=%s` | `test_kernel_stack.cpp` 错误保留断言；契约 stage-failed 锚点；Python 83/83 OK；BuildTag `V8.21-app`；真机验收：`error=ap-disconnected` + `ap-kick=1` + 自动重连 |
| V8.23 连接抢占扫描（Kext） | 用户优先级方案落地：断开 > 连接 > 扫描。断开抢占与扫描取消清理语义（清临时列表、不覆盖缓存）本已实现；Connect 门控拆分——扫描在途/取消挂起时立即置 `cancelRequested` 并返回 Busy(`connect-scan-preempted`)，App V8.18 Busy 重试在扫描终态后自动重发；BSS 校验延后到合并缓存上执行 | `test_control.cpp` 抢占断言（Busy + cancelRequested 置位）；Python 83/83 OK、`make kext` 通过；真机验收：扫描中连接 0.5–1s 内被接受 |
| V8.24 被踢后自愈死因：渐进刷新过早消耗重连（App） | 真机取证：kick 检测与不弹面板均生效（`error=ap-disconnected ap-kick=1 prompt=0`），但 `auto-reconnect-start` 后无 connect-request、设备闲置断开；根因是 V8.20 渐进刷新在扫描首个 tick 被陈旧缓存触发 → 渐进模式跑了自动重连 → `connect:` 在在途扫描上静默返回 → 一次性恢复被消耗。修复：渐进模式仅重绘列表（提前返回）、扫描基线取预扫描计数、静默分支补日志、**候选排除重试**（密码类失败目标加入排除表重试其余保存网络，全部试完才弹面板，授权成功清表） | 新契约 `test_progressive_refresh_never_drives_connection_decisions` + `test_auto_reconnect_excludes_failed_target_before_panel`；Python 85/85 OK、编译 0 错误；BuildTag `V8.22-app`；真机验收：AP 改密码踢设备后自动连上其他保存网络 |
| V8.25 手动连接密码错误必弹面板（App） | 用户需求：手动连已保存网络密码错 → 弹面板输新密码；缺陷：V8.24 排除重试以 `_autoConnectAttempted` 判别，残留 YES 会劫持手动失败路径；修复：新增 `_connectFromRecovery` 精确归因（自动重连置 YES、failConnection 一次性消费、切换钩子/按钮入口/授权成功清零），排除条件改为 `fromRecovery`——手动失败永远走 V8.11 密码面板 | 契约 fromRecovery 归因锚点 + 三处清理断言；Python 85/85 OK、编译 0 错误；BuildTag `V8.23-app`；真机验收：手动连接密码错弹面板、自动重连同类失败仍排除重试 |
| V8.26 reason 15 密码指纹（Kext） | 真机取证：AP 改密后手动连接失败被误判 `ap-kick=1` 不弹面板；IORegistry `MLMEReason=15`（4-way Handshake timeout）= 密码错误指纹（对照此前踢人 reason 1）；修复：驱动 reason 15 deauth/disassoc 映射 `handshake-rejected`（不在 IsAPKickError 集合）→ App 走密码面板/排除重试，其余 reason 保持踢人恢复 | `test_reconnect_090.cpp` 双 reason 断言；契约 `test_handshake_timeout_deauth_is_password_fingerprint`；Python 86/86 OK、`make kext` 通过（UUID 33F6FD25…）；真机验收：改密连接 `error=handshake-rejected ap-kick=0` + 弹面板 |
| V8.27 状态栏动画仅限连接中（App） | 用户需求：扫描中不再触发状态栏信号循环动画（此前扫描/连接共用）；`updateStatusIcon` 与 `tick:` 的 animating 判定移除 `_waitingForInitialScan`/`_scanInProgress`，保留驱动加载与连接尝试 | 契约 `test_status_icon_animation_covers_connecting_only`（双锚点 + 扫描反断言）；Python 87/87 OK；BuildTag `V8.24-app`；真机验收：扫描稳态图标、连接循环动画 |
| V8.28 密码面板授权后自动关闭（App） | 用户需求：AP 改密码后弹出的"Password may have changed"面板，在用户输入新密码连接成功后自动关闭。新增 `_promptPanelOpen` 归因标志：failConnection 弹出提示面板时置 YES；`showWindow:` 用户手动打开（sender 非空）清归因，手动面板永不误关；`link-authorized` 授权成功时归因面板 `orderOut:` 自闭 | 契约 `test_password_prompt_panel_closes_on_authorization`（置位/清归因/自闭三锚点）；Python 88/88 OK；BuildTag `V8.25-app`；真机验收：输错密码弹面板 → 新密码连接成功 → 面板自动关闭 |
| V8.29 踢人恢复缓存行立即重连（App） | 用户反馈：AP 改密码踢掉会话后 34 秒才连上其他保存网络（两段 14s 全扫描等待+4.5s 密码指纹失败），期间状态栏呈连接中循环动画；分类链路日志取证全部生效，浪费在重连前的扫描。修复：决策块抽为 `connectBestSavedNetwork:`（基于最近扫描缓存行），踢人恢复与排除重试直接缓存重连，`_kickCacheRetryDone` 守卫缓存失败后回退扫描防循环，候选耗尽仍由 exhaustedUI 弹面板；预期 34s → ~9s | 契约 `test_kick_recovery_retries_from_cached_rows_before_rescanning` + 既有 kick/排除锚点更新；Python 89/89 OK；BuildTag `V8.26-app`；真机验收：kick → `auto-reconnect-start` <2s、排除后下一候选 <1s |
| V8.30 运行态终止取证增强（Kext+App） | 用户反馈：切换网络后 Wi-Fi 设置不可用约 19 秒（驱动 `endWMIRuntime` 自我终止 → App 受限自动恢复重启适配器，属设计内行为）；停止原因只写内核日志且随实例重建覆盖，无法追溯。修复：Kext 停止原因入 kext 级静态并发布 `Ath10kWMIRuntimeLastStopReason`；App 恢复入口在重启前读 `Ath10kWMIRuntimeStatus` 写入 `recovery-start ... runtime=<reason>` 日志 | 契约 `test_recovery_start_captures_runtime_stop_reason` + `test_wmi_runtime_stop_reason_survives_device_restart`；Python 91/91 OK、`make kext` 通过；BuildTag `V8.27-app`；真机验收：下次运行态终止时 App 日志直接给出 reason |
| V8.32 不支持加密的 BSS 条目记录期丢弃（Kext） | 用户需求：不支持的加密方式（WPA3、企业、强制 PMF、TKIP pairwise、WPA1）的 Wi-Fi 条目不进缓存列表和临时列表，直接丢弃。实现：`recordWMIBSS` 单点过滤（live 缓存/临时列表/合并三去向唯一入口），规则与 `validateBSSSelection` 接受规则一致——开放网络与 WPA2-Personal 保留，其余丢弃并计数；IORegistry 新增 `Ath10kBSSUnsupportedDropped` | `test_wmi_bss.cpp` 夹具改有效 RSN + 丢弃/保留双断言；契约 `test_unsupported_security_never_enters_bss_caches`；Python 92/92 OK、`make kext` 通过；真机验收：WPA3/企业网络不再出现在菜单列表，计数器随扫描增长 |
| Wi-Fi 独立开关（24） | V8.3 新增“启用 Ath10k Wi-Fi”，读取匹配设备的 `Ath10kWiFiEnabled`，调用现有 ABI `WiFiEnabled`，与 macOS 接口状态分离 | 静态契约新增；原生构建及真机开关验收待做 |
| 工程 | README 中英文当前候选版及界面说明更新，移除不存在的旧文档链接；测试整合入 run-review-fixes.sh / run-tests.sh | 完成源码更新 |

速率为驱动累计已接收字节差除以实际经过时间；并非 PHY 速率、互联网测速或全系统流量。驱动维护发布约每秒一次，读数可随计数发布节奏波动；无有效样本显示 —。关闭复选框后不再读取速率计数。V8.2 状态栏仅显示单行下行速率。

## V7 真机验收记录（用户此前上传/粘贴）

- 基础联网、三种扫描模式（22/22、22/22、26/26，覆盖均 100%）；manual-full 实际覆盖 DFS 52/56/60/64，不等于 DFS AP 连接验收。
- en2 down/up：InterfaceEnabled 与 NetworkEnabled 同步、WiFiEnabled 保持 Yes，PortAuthorized/LinkUp 正确撤销及恢复。
- 两次睡眠后重新联网；首次 pmset 132 秒、WakeTime 1.473 秒，网关 4/4；第二次驱动代际变化、en2 路由、网关 3/3。旧实例 DMA 安全释放尚未取证，第三轮与长时间睡眠暂缓。
- 手动断开/重连：PortAuthorized No→Yes，Peer maps/unmaps 3/3→6/3，PeerCount 0→3，DMA quarantine No，TX errors/pending 0，网关 en2 5/5；连续断开等待期是否完全没有自动重连缺少精确时间线。
- V7 reconnect 日志第 25、778 行两次 secd -34018；V8 诊断已证实 App 实际 SecItemUpdate 返回 0（errSecSuccess），-34018 为 secd 守护进程内部噪音，问题 28 于 2026-12-12 目标 Mac 取证解决。

## 验证及阻塞

- Linux Clang C++ ASan/UBSan：十个专项目标（app_wire、traffic_rate、rx_pipeline、wmi_scan、network_rx、control、connection、fix085、regulatory、recovery）均有独立通过记录；本轮又单独重跑 control、wmi_scan、recovery、fix085、regulatory 通过。`run-review-fixes.sh` 单次运行在工具时间限制前未能完整结束，不能将其标记为一次完整通过。
- 当前 Python 全量发现 62 项：61 通过，唯一错误仍为 `test_release_requires_host_regressions` 找不到上传源码中不存在的 `.github/workflows/ath10kmac-release.yml`。本轮 App 本地化 4/4、V8.3 App 静态契约 6/6 通过。未伪造 Workflow，未跳过测试。
- 用户已确认 V8.2 App 原生构建并运行成功。当前工作副本已推进至 V8.3，新增 Wi-Fi 开关尚未在 macOS/Xcode 原生编译或真机交互验收。
- 正式代码审查仍 21/23；现有真机验收统计仍 15/34，App 源码实现不等同于真机通过。

## 本机部署（仅 App）

从源码根目录执行 `make app`。先保存工作并退出当前 Ath10k Connectivity（可能暂时断网），备份已安装 App，再用 `ditto` 安装新构建 App 到 `/Applications/Ath10k Connectivity.app`，打开它。无需替换当前已加载 V7 Kext、无需为 App 更新重启系统。App 仍沿用原构建脚本 ad-hoc 签名。确认构建标签：

```sh
/usr/libexec/PlistBuddy -c 'Print :Ath10kAppBuildTag' '/Applications/Ath10k Connectivity.app/Contents/Info.plist'
```

V8.3 期望 `V8.3-app`。

## 真机功能验收（非性能测试）

1. 查看三个网络列表无加密方式文字；锁形图标仍在，安全不支持网络不能绕过验证；同名网络仍分开。
2. 勾选菜单栏网速显示，正常使用网络观察单行 ↓ 下行数值刷新；关闭后只剩图标；退出重开确认显示偏好保留。最小单位为 KB/s。无需 iperf3、下载大文件或公网基准。
3. 断开、重连，验证速率不出现跨实例/计数重置产生的虚高数值；未连接显示 —，连接且无流量显示 0.0 KB/s。
4. 设置页点 Scan 后立刻点 Cancel，等待驱动终止；再扫描确认恢复。检查 `WMIScanCancelRequested`、`WMIScanStopSubmitted`、`WMIScanStopConsumed`、`WMIScanStopCreditReturned`、`WMIScanTerminal`、`WMIScanStatus`、`WMIScanCoverageStatus`。如果扫描抢先自然完成，取消请求成功不证明 STOP 命令已提交；需另一次真实取消。不要人为制造 DMA 或固件异常。
5. V8.3 关闭/打开 Ath10k Wi-Fi 开关时，检查 `Ath10kWiFiEnabled` 变化且 `Ath10kInterfaceEnabled` 不被该开关改写；macOS 接口关闭时不得启动扫描，接口恢复后应能恢复扫描。
6. ~~保存网络/重连后采集 `process == "Ath10kConnectivity" AND (eventMessage CONTAINS "[connection]" OR eventMessage CONTAINS "[scan]")` 日志，确认 Keychain API 最终状态。~~ 已于 2026-12-12 完成：`keychain-update status=0`，非零返回未出现。

## 剩余功能顺序

1. ~~**sudo 重载 kext（阻塞项）**~~ **已完成（2026-12-13）**：用户已部署并重启；IORegistry 取证确认新驱动在跑——`Ath10kWMIRuntimeLastStopReason="none"`、`Ath10kBSSUnsupportedDropped=0`（V8.30/32 新增属性存在）、`Ath10kDriverVersion="1.0.0"`、`Ath10kBuildTag="BootFix-B.3b"`、固件已启动（HTC ready、HTT 3.56）、`Ath10kWiFiEnabled=Yes`。当前加载路径非 /Library/Extensions（该目录无 Ath10kMac.kext）。剩余复测清单见第 2/3 项。
2. **真机验收累积（重载后一并复测）**：V8.21–V8.29 全部行为——ap-kick 恢复、错误保留、抢占扫描、排除重试、手动弹面板、reason 15 分类、扫描稳态图标、面板授权自闭、缓存行立即重连（34s→~9s）；V8.30/32 重载后取证。
3. **场景类遗留验收**（依赖特定 AP/环境）：#01 同名不同认证并存、#04 真实 rekey、#12 DFS AP、#21 STOP_SCAN 超时分支（固件异常场景）、#23 扫描覆盖度真机确认、R01–R07 待验证风险、App 真机功能验收清单。
4. ~~**代码审查正式项 22/23（95.7%）**：唯一未修 #11 RX Reorder 预算~~ **已关闭（2026-12-13）**：#11 按用户决定不做预算优化改动（P3）；专项测试 `tests/test_reorder_011.cpp` + `tests/run-reorder-011.sh`（8 项断言块：128 上限/overflow/超时/DELBA/代际/换钥销毁路径/不变量，ASan/UBSan 通过，Python 92/92）锚定预算行为作为回归基线。正式项现为 23/23 关闭（含 #18 Workflow 已解决）。
5. **工程/发布**：#18 Workflow 已解决（host-regression 门禁）；`run-review-fixes.sh` 未曾单次完整跑完（单项均通过）；真实发布包与文档验收待做；性能测试不再执行。

1. V8.2 已由用户确认构建运行；V8.3 需重新原生构建并验收新 Wi-Fi 开关；~~28 Keychain 真实返回码与凭据持久化~~（已于 2026-12-12 目标 Mac 取证解决，返回码均为 errSecSuccess）；~~01 自动重连认证绑定~~（2026-12-12 本机验证：真实配置严格匹配、旧 Unknown 记录跳过、原生 app_wire/app_ssid 通过）；~~20/21 真机 STOP_SCAN~~（已取证：驱动 STOP 提交/消费/credit 归还完成，21:27 用户手动 Scan→Cancel 两次闭环；5000 ms 超时分支需固件异常场景，仍保留未验证）；~~18 Release Workflow~~（已解决：原仓库真实 Workflow 在位，新增 host-regression 门禁作业，release 经 build 传递依赖宿主回归套件；Python 全量 73/73）。
2. 24 独立 Wi-Fi 开关已进入 V8.3 源码，待原生验收；25 PM 历史诊断持久化；26 Restart 失败和恢复耗时诊断；27 扫描诊断命名。
3. Pairwise/Group Rekey，跨 AP 功率及失败事务性，DFS AP（有合适 AP 时），R01–R07 风险审查及功能回归。
4. 18 原始 Workflow 来源待确认；真实发布包与文档验收。性能测试不再执行；11 保留为未做/不在当前范围，不能计为通过。
