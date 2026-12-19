# V1 模块接口变更清单

配套 [P13 设计笔记](v1-dcache.md)。以下是 V1 的实际接线，方向均以信号所属模块为准。

## 1. Miss Handler 与 Core

[dcache_miss_handler](../rtl/dcache_miss_handler.sv) 内部保留八状态 FSM。新增两根 1 bit 信号，状态译码留在 Handler 内部。

| Handler 端口 | 方向 | Core 端信号 | 含义 |
|---|---|---|---|
| `s1_block_o` | 输出 | `s1_block` | 禁止接收新请求，不冻结已经进入 S2 的 Hit |
| `completion_grant_i` | 输入 | `!hit_valid` | Core 在没有 S2 Hit 时允许 Handler 接收结束 Miss 的整行响应 |
| `busy_o` | 输出，复用 | `miss_busy` | 单项 MSHR 占用标志，用于同组检查 |
| `index_o` | 输出，复用 | `miss_index` | 在途请求的组号 |
| `miss_ready_o` | 输出，复用 | `miss_ready` | 复位已解除且条目空闲时才接收 Miss |

### Handler 内部组合逻辑

以下为逻辑关系，`wr_resp` 和 `rd_resp` 都指 Controller 提供的整行响应。只有 Valid 为 1 时才使用对应错误位。

```text
read_pending  = (state_q == REFILL_WAIT) && rd_resp_valid_i
write_fault   = (state_q == WB_WAIT) && wr_resp_valid_i && wr_resp_i.error
completion_pending = read_pending || write_fault

s1_block_o = (state_q 属于 SELECT、VICTIM_READ、WB_REQ、RESP)
             || completion_pending

rd_resp_ready_o = rst_n_i && (state_q == REFILL_WAIT) && completion_grant_i
wr_resp_ready_o = rst_n_i && (state_q == WB_WAIT)
                  && (!write_fault || completion_grant_i)
```

- `completion_pending` 不依赖 Ready。即使本拍不能消费整行响应，也要先挡住新请求。
- WB_WAIT、REFILL_WAIT 的状态更新和响应寄存器写入均由对应的 Valid 与 Ready 同时为 1 触发。仅在读握手成功且无错误时拉高 `install_o`。
- 复用 [Controller](../rtl/axi4_line_controller.sv) 的 RD_RESP、WR_RESP 保持整行结果。AXI 总线侧 R、B 握手和内部整行响应握手是不同事件。

## 2. Core 内部接线

[dcache_core](../rtl/dcache_core.sv) 的外部端口不变。

```text
completion_grant = !hit_valid
set_conflict = miss_busy && req_valid_i && (s1_index == miss_index)
req_ready_o = rst_n_i && !s1_block && !set_conflict
              && (!s2_valid_q || hit_fire) && !bank_conflict
resp_valid_o = hit_valid || miss_resp_valid
resp_o = miss_resp_valid ? miss_resp : hit_resp
```

| 位置 | 修改或保留的原因 |
|---|---|
| Metadata 查询 | 采用 `s1_block ? miss_index : s1_index`。SELECT 必须查 Miss 组，允许 S1 进入时必须查新请求组。沿用 V0 的 `miss_busy` 选择会把旧组的 Valid 锁存到新请求 |
| PLRU 查询 | 继续使用 `miss_index`，SELECT 采样候选路 |
| Metadata、PLRU 更新 | 继续由 `install` 选择 Miss 或 Hit 地址。完成授权保证两者互斥 |
| Tag、Data | 继续用 `s1_fire` 启动查询，`store_fire` 提交 Store Hit。保留 V0 同 Bank 冲突判断 |
| S2 | 保留装入优先的更新规则。Miss 未握手时保持，禁止新读覆盖 Tag |
| CPU 响应 | 由 `miss_resp_valid` 选择，不能由 `miss_busy` 选择。在途 Miss 等待期间 Hit 可直接返回 |

[顶层](../rtl/dcache_top.sv)、公共包、CPU 与 AXI 端口、阵列接口均保持不变。CPU 响应顺序从按序改为按 ID 匹配。

## 3. 验证清单

### P14 独立测试

- [Miss Handler 测试](../testbench/tests/dcache_miss_handler.cc) 驱动新增授权输入，检查各状态的 S1 阻塞输出。
- 对读成功、读失败、写失败分别保持 Valid 并撤销授权数拍。检查不提前安装、不提前返回，恢复授权后只消费一次。
- 写成功时即使没有完成授权，也必须能转入 REFILL_REQ。RESP 遇 CPU 反压时保持 Busy、阻塞与响应。
- Core 将 `!hit_valid` 直接接到授权输入。第二笔 Miss 卡在 S2 时，授权仍然有效。

### P15～P19 集成

- 替换 V0 的 `miss_busy |-> !s2_valid_q && !req_ready_o`。检查同组不可接收、阻塞期间无 S1 握手、Hit 与 Miss 响应互斥、Hit 提交与安装互斥。
- [SRAM](../rtl/sram_1rw.sv) 补写周期输出保持检查。覆盖第二笔 Miss 冻结时旧 Miss 安装、返回、释放，随后第二笔正确选择 Victim。
- 用两个 Valid 向量不同的 Set 检查异组 Hit。覆盖写回失败与 S2 Hit 同拍、CPU 长反压、连续 Hit 遇到 Refill。
- [Core 测试](../testbench/tests/dcache_core.cc) 和 [顶层测试](../testbench/tests/dcache_top.cc) 的单笔跟踪已改成按 ID 记账。保留写回数据和最终内存比较。加入 A Miss、B Hit、C Miss 的 B→A→C 返回用例。
