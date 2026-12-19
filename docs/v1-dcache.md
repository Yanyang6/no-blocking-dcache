# V1 单 MSHR DCache 设计笔记

P13 设计记录，基于 [V0](v0-dcache.md) 的提交 `b839349`。P14～P20 已实现并通过独立仿真，见[验证与性能对比](v1-results.md)。[模块接口变更清单](v1-interfaces.md) 单独列出信号和测试要求。

## 1. 一笔 Miss 期间可以做什么

保留 8 KiB、4 Way、64 Set、32 B Line、两级流水和 Write Back + Write Allocate。AXI4 仍为单笔事务在途，每行 8 个 32 bit beat。V1 支持 Hit-under-Miss，暂不做 Miss 合并、独立 Writeback Buffer 和多笔 AXI 事务。

假设 A、B、C 依次访问不同组，A 和 C 缺失，B 命中。下表各事件在该拍末尾的上升沿生效。

| 时段 | MSHR | S2 | S1 |
|---|---|---|---|
| A 判 Miss | 空，拍末接收 A | 移交 A | 禁止接收，保护 A 的 Tag |
| A 在 SELECT | 查询 A 的替换信息 | 空 | 禁止接收 |
| A 等待内存 | 保存 A | 空 | 接收 B |
| B 完成 | 保存 A | 返回 B | 可接收 C |
| C 判 Miss | 仍由 A 占用 | 保存 C | 后续请求等待 |
| A 安装并返回 | CPU 接收 A 响应后释放 | 仍保存 C | 禁止接收 |
| A 释放后的下一拍 | 空，拍末接收 C | 移交 C | 禁止接收 |

响应顺序可以是 B、A、C。CPU 侧最多同时存在两笔未完成请求，分别由 MSHR 和 S2 保存。只有一笔 Miss 能独立推进。C 堵住 S2 后，后面的 Hit 也要等待，V1 接受这一队头阻塞。

## 2. 请求归属与 Set 保护

- 分配发生在 `miss_valid && miss_ready`。复用 Miss Handler 的 `req_q`、Victim 信息、状态机和响应寄存器。SELECT 优先选最低编号的无效路，否则使用 PLRU。
- 从 SELECT 到 RESP，`busy_o` 表示条目有效，`index_o` 由保存地址的 [10:5] 给出。相同 Set 的新请求全部阻塞，同时保护旧行和目标行。
- 第二笔不同 Set 的 Miss 留在 S2。保持请求、Valid 快照和 Tag SRAM 输出。旧 Miss 安装时只写其他 Set，依赖当前 SRAM 写周期保持读输出的行为。替换 SRAM 实现时需复核此约定。
- Miss 的 CPU 响应握手后释放条目。此时仍在等待的 S2 Miss 最早下一拍移交。无需 NACK 或 Replay Buffer。

## 3. 各状态如何共享阵列

下表只说明 Miss Handler 对 S1 的限制。即使允许，仍要检查 Set、Bank 冲突和 S2 能否接收。

| 状态 | S1 | 原因 |
|---|---|---|
| IDLE | 允许 | Miss 移交当拍另由 S2 准入条件阻塞 |
| SELECT | 阻塞 | 使用保持的 Tag，查询 Miss 组的 Valid、Dirty 和 PLRU |
| VICTIM_READ | 阻塞 | 读取旧行的 8 个 Bank |
| WB_REQ | 阻塞 | 保持旧行数据，直到 Controller 锁存整行 |
| WB_WAIT | 允许，写错误响应就绪时阻塞 | 写成功后还需发起 Refill |
| REFILL_REQ | 允许 | 整行地址来自已保存的请求 |
| REFILL_WAIT | 允许，整行读响应就绪时阻塞 | 读成功要安装，读失败要返回错误 |
| RESP | 阻塞至响应握手 | 保证 CPU 响应源互斥 |

### 为什么在响应就绪当拍阻塞

若只在 Install 时阻塞，连续 Hit 可能让安装一直等不到空拍。若等到 RESP 才阻塞，上一拍进入的 Hit 又可能与 Miss 同时返回。为此，整行读响应或写错误响应一出现就停止接收新请求。

| 拍 | 已有 S2 Hit | 整行响应 | S1 |
|---|---|---|---|
| N | CPU 反压，保持 | Controller 保持 Valid 和载荷 | 阻塞 |
| N+1 | CPU 接收 Hit | 仍保持，Hit 优先 | 阻塞 |
| N+2 | 空 | 握手，仅读成功时安装 | 阻塞 |
| N+3 | 空 | Miss Handler 返回 CPU 响应 | 阻塞 |
| N+4 | 空 | 假设上一拍 CPU 已接收 | 恢复准入 |

若 N 拍没有 Hit，整行响应可直接握手。若 S2 冻结的是第二笔 Miss，也必须允许握手，否则 S2 等 MSHR 释放，MSHR 又等 S2 清空。这里的授权依据是 `!hit_valid`。不能改成 `!s2_valid_q`，也不能改成 `!hit_fire`，后者会漏掉被 CPU 反压的 Hit。

## 4. 错误与响应顺序

- 写回成功可直接进入 REFILL_REQ，即使已有 S2 Hit 仍未完成。
- 写回失败不再发 AR。它与读失败、读成功使用相同的完成仲裁。三条路径都要等整行响应握手后才能进入 RESP。
- 读失败不安装。写成功而读失败时保留旧行和原 Dirty，允许后续重复写回。
- Hit 的数据、Dirty 和 PLRU 更新仍由 Hit 握手控制。一次成功安装同时更新 Tag、Data、Valid、Dirty 和 PLRU。两种更新不能同拍发生。
- 每笔 CPU 请求仍只返回一次响应。测试驱动给未完成请求分配互异的 4 bit ID，按 ID 核对乱序响应。AXI ID 仍为 0。

## 5. 开发顺序

| 阶段 | 验收重点 |
|---|---|
| P14 单 MSHR | 独立验证状态、完成授权、错误与反压 |
| P15 请求准入 | 同组阻塞、异组开放、第二笔 Miss 保持 |
| P16 阵列仲裁 | 检查查询地址、旧行保护、安装与 Hit 互斥 |
| P17 响应选择 | Hit 可以早于 Miss 返回，反压稳定 |
| P18 Core 集成 | 整行内存模型验证并发及前进性 |
| P19 整机验证 | 按 ID 差分，覆盖 AXI 延迟与错误 |
| P20 性能对比 | 复用 [V0 基线](V0/verification.md#baseline) 的请求和延迟配置，区分同组阻塞与 MSHR 满 |
