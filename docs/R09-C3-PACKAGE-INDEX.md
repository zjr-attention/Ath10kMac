# Ath10kMac R09-C3 package index

本源码包已合并 R09-C3 源码与工程文档。原始输入 ZIP 未被修改。

## 当前内容

- `R09-B-Performance-Baseline.md`：静态性能基线、问题核查、测试范围与目标 Mac 测量计划。
- `R09-C3-工程进展与后续建议.md`：R09-C 至 R09-C3 改动、验证状态、风险边界和后续建议。
- `R09-C3-真机验证记录-20261228.md`：目标机环境、驱动身份比对、稳定性计数、延迟/吞吐实测与限制说明。

## 当前状态

- R09-C：RX service scratch 热路径减少整体清零；保留有效元素写入和必要初始化。
- R09-C2：复核 RXDefrag 事务清零后，因安全生命周期要求保留清零；补充 R09-C 回归覆盖。
- R09-C3：增强 RX refill 测试，先 poison DMA payload 再验证回收时整个 payload 区域被清零。
- Python 测试：报告记录 346 passed，另有 26 subtests passed；unittest 记录 318 tests。
- 完整宿主回归 `scripts/run-tests.sh` 已通过（75 个测试组，exit 0）；macOS 原生 KEXT 构建与符号检查通过；目标 Mac 已确认运行本次源码、错误面干净，受控吞吐与尾延迟基线待局域网对端复测。

## 下一步建议

以 R09-C3 为候选基线，先在局域网内搭建 iperf3 对端并关闭代理干扰，完成 RX/TX/双向与 UDP 升速的受控基线；随后用不含 R09-C 的构建做同场景 A/B，量化改动影响，再进入 R09-D 诊断计数。未取得硬件数据前，不删除 CE 状态校验、doorbell readback、DMA 同步、IRQ 或安全清零逻辑。
