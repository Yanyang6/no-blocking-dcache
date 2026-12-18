# V0 Blocking DCache 设计笔记

V0 采用两级流水、写回（Write Back）和写分配（Write Allocate）。发生 Miss 后暂停接收新请求，直到本次 Miss 处理完成。V0 不实现 MSHR，使用独立测试平台验证，不集成 CPU。

## 1. Cache 基础参数

| 参数 | V0 规格 |
|---|---|
| 物理地址 / CPU 数据宽度 | 32 bit / 32 bit |
| 数据容量 | 8 KiB |
| 相联度 | 4 路 |
| Cache Line | 32 B，即 8 个 32 bit Word |
| Set 数量 | 8192 ÷ (4 × 32) = 64 |
| Cache Line 总数 | 64 × 4 = 256 |

| 地址位 | 字段 | 用途 |
|---|---|---|
| [31:11] | Tag | 命中比较 |
| [10:5] | Index | 选择 Set |
| [4:2] | Bank | 选择行内 Word |
| [1:0] | Byte | 选择 Word 内字节 |

地址低 5 位是行内偏移，清零后得到 32 B 对齐的行首地址。

## 2. Cache Core 与 AXI4 Controller 解耦

Cache Core 负责替换、脏行写回决策、Store Miss 数据合并和整行安装。AXI4 Controller 负责将整行事务拆分或拼接成 AXI4 Burst。

内部接口采用独立的读写请求和响应通道，均使用 Valid-Ready 握手。行数据宽度为 256 bit，事务 ID 为 3 bit，V0 固定使用 ID 0。

| AXI4 Full Master 参数 | V0 规格 |
|---|---|
| 地址 / 数据 / ID 宽度 | 32 / 32 / 3 bit |
| Burst | INCR，每行 8 beats，每 beat 4 B |
| ARLEN / AWLEN | 7 |
| ARSIZE / AWSIZE | 2 |
| WSTRB | 1111，整行写回 |
| 在途事务 | 读写合计最多一笔 |

两个 256 bit 缓冲区都放在 AXI4 Controller 中。

- **Refill Buffer** 收齐 8 个 beat 后提供整行响应。响应握手前保持数据稳定，Cache Core 无需另存一份整行数据。
- **Write Data Buffer** 在写请求握手时锁存整条脏行，随后分 8 个 beat 发送。它只负责发送数据，V0 不实现独立的 Writeback Buffer。

替换有效脏行时，Cache Core 保留原行，等写回 B 响应成功后再发起 Refill。写回地址使用 Victim Tag 和原 Set Index，Refill 地址使用请求的行首地址。

## 3. Data Array 与 Bank 冲突

每个 Way 划分 8 个独立 Bank，共 32 个逻辑 SRAM。每个 Bank 为 64 × 32 bit，采用单端口 1RW、同步读写、读延迟 1 周期，支持 4 bit 字节写使能。

Bank 编号与行内 Word、AXI Beat 编号一致。Bank 0 对应行数据 [31:0]，Bank 7 对应 [255:224]。

只看一个 Way，横向一行是 32 B Cache Line，纵向一列是一个 64 × 32 bit SRAM Bank。4 个 Way 中相同行号的 4 条 Line 合起来才是一个 Set。

```text
Way 2       Bank 0   Bank 1   Bank 2   ...   Bank 7
Set 0        4 B      4 B      4 B            4 B
Set 1        4 B      4 B      4 B            4 B
  ...         ...      ...      ...            ...
Set 63       4 B      4 B      4 B            4 B
```

从 `0x80000000` 出发，加 4 B 到同一行的 Bank 1，加 32 B 到 Set 1 的 Bank 0，加 2048 B 则回到 Set 0、Bank 0，但 Tag 改变。地址决定 Set 和 Bank，命中哪个 Way 由 Tag 比较和 Valid 决定。

| 操作 | Data Array 访问方式 |
|---|---|
| S1 Load | 并行读取 4 个 Way 的目标 Bank，S2 选择命中数据 |
| S1 Store | 不读 Data Array，只查 Tag 和 Valid |
| S2 Store Hit | 按字节掩码写命中 Way 的目标 Bank |
| Victim Read | 并行读取目标 Way 的 8 个 Bank，下一周期得到整行 |
| Refill Write | 并行写入目标 Way 的 8 个 Bank |

**冲突仲裁**：S2 Store Hit 实际写入时，若 S1 Load 访问相同 Bank，优先完成 Store，阻塞该 Load。即使 Set 不同也会冲突，因为 Load 要读所有 Way 的目标 Bank，每个 Bank 只有一个端口。

例如，Store 访问 `0x80000000` 时，后续 Load 访问 `0x80000020` 同样使用 Bank 0，需要等待。若 Load 访问 `0x80000004`，则使用 Bank 1，可以并行。连续 Store 也不会产生 Data Array 端口冲突。

## 4. Tag 与 Metadata

| 存储项 | 组织方式 | 读取时机 | 更新时机 |
|---|---|---|---|
| Tag | 每 Way 一个 64 × 21 bit 的同步 1RW SRAM | S1 发起，S2 比较 | Refill 安装 |
| Valid | 64 × 4 bit 寄存器 | S1 组合读，锁存至 S2 | Reset 清零，Refill 安装时置 1 |
| Dirty | 64 × 4 bit 寄存器 | Miss Handler 选择 Victim 时读取 | Store Hit 置 1，Load / Store Miss 安装时分别写 0 / 1 |

S2 只有在对应 Way 的 Valid 为 1 且 Tag 相等时才判定命中。复位时清空 Valid 即可屏蔽未初始化的 Tag 和 Data，无需清空 SRAM。

**为什么 Valid 和 Dirty 的读取时机不同？** 正常命中不会修改 Valid，且 V0 安装新行时流水线已阻塞，因此 S1 可以安全锁存 Valid。Store Hit 会修改 Dirty，若下一笔请求在 S1 同时锁存 Dirty，可能读到旧值。推迟到选择 Victim 时再读，就能看到此前 Store 的更新。只有 Valid 和 Dirty 都为 1 的 Victim 才需要写回。

## 5. Tree-PLRU 替换策略

每个 Set 用 3 bit 寄存器保存状态，共 64 × 3 = 192 bit，复位清零。按「根、左、右」顺序记录三个位，每个位指向优先替换的分支，0 向左，1 向右。

```text
             根
          /      \
         左       右
        /  \     /  \
      Way0 Way1 Way2 Way3
```

- **选择**时优先取编号最小的无效 Way。若全部有效，Miss Handler 从根沿指示方向走到叶节点，锁存选中的 Way，直到本次 Miss 处理结束。
- **更新**时将访问路径上的两个节点指向另一侧，未经过的节点保持不变。S2 的 Load / Store Hit 完成时更新一次，Miss 在新行成功安装时更新一次。等待握手或写回期间不重复更新。
- **连续访问同一 Set** 时，S2 直接读取当前寄存器状态，在时钟沿写回新状态。下一笔请求进入 S2 时即可看到更新，无需在 S1 锁存 PLRU。

例如，同一组依次安装 Way 0、1、2、3 后，状态为 `000`。接着命中 Way 0，状态变为 `110`。若此时发生 Miss，沿根向右、再向左，选中 Way 2。

## 6. CPU 接口与 Hit 响应

请求和响应各用一个 Valid-Ready 通道。每笔已接收的 Load 或 Store 都按序返回一次响应，响应携带原请求 ID。发送方置位 Valid 后，若 Ready 为 0，必须保持 Valid 和数据稳定，直到握手完成。

- **Load** 返回地址所在的完整 32 bit Word，由上游提取字节或半字并扩展。
- **Store** 使用 32 bit WDATA 和 4 bit WSTRB。上游将数据放入对应字节通道，Cache 按掩码写入。Store 成功响应表示 Cache 已完成写入，主存可能尚未更新。

### S2 直接响应

V0 不增加独立的响应寄存器。S2 命中后直接给出响应，响应 Valid 不依赖 CPU Ready。

| S2 Hit 状态 | 流水线与状态更新 |
|---|---|
| CPU 未就绪 | 冻结 S2，停止接收新请求，保持请求上下文、SRAM 读结果和响应稳定 |
| 响应握手成功 | Load 和 Store 均更新 PLRU。Store 同时按掩码写 Data Array 并置 Dirty，所有更新仅执行一次 |

上述握手更新规则仅适用于 Hit。Miss 由 Miss Handler 返回响应，成功安装新行时更新 Data、Tag、Valid、Dirty 和 PLRU。之后即使 CPU 反压，也不重复安装。

## 7. 两级流水线控制

S1 直接接收 CPU 请求。只有 `req_valid && req_ready` 时，才锁存请求上下文和 4 路 Valid 快照，并发起 4 路 Tag 读取。Load 还会读取 4 路的目标 Data Bank。同步 SRAM 的读输出与请求上下文同时进入 S2，无需再打一拍。

**S1 地址控制读哪个 Bank，S2 保存的地址 [4:2] 控制选择哪个 Bank 的输出。** 即使 CPU 已经给出下一笔请求，当前响应仍使用 S2 的地址和命中向量选择数据。

| 条件 | S1 与 S2 的动作 |
|---|---|
| Hit 响应受阻 | 拉低 req_ready，保持 S2 有效位、请求上下文和 Valid 快照。Tag 和 Data SRAM 均禁止访问 |
| Hit 响应握手且无 Bank 冲突 | S2 完成当前请求，S1 可在同一时钟沿接收下一笔请求 |
| Store Hit 完成时与新 Load 冲突 | 仅阻塞 S1。S2 完成写入后变为空闲 |
| S2 检测到 Miss | 当周期组合拉低 req_ready。移交握手前保持 S2，握手后由 Miss Handler 保存请求并清除 S2 有效位 |
| Miss Handler 忙 | 即使 S2 空闲也不接收新请求。Miss 的 CPU 响应握手后，下一周期恢复接收 |

**SRAM 接口约定**：Tag 和 Data SRAM 均为同步读，延迟 1 周期，`en = 0` 时必须保持上一次读输出。写周期不依赖读输出。该约定保证反压期间无需额外备份 Tag 和 Data。替换底层存储实现时需核对这一行为。

## 8. Miss Handler

V0 用一个独立的 8 状态 FSM 处理一笔 Miss。Load 和 Store 共用流程。S2 移交请求后释放，Miss Handler 保存请求 ID、地址、读写类型、WDATA 和 WSTRB，直到 CPU 接收响应。

| 状态 | 操作与转移 |
|---|---|
| IDLE | 与 S2 握手后锁存请求，进入 SELECT |
| SELECT | 按第 5 节规则选择并锁存 Victim Way 和 Tag。有效脏行进入 VICTIM_READ，其余直接进入 REFILL_REQ |
| VICTIM_READ | 同步读取目标 Way 的全部 8 个 Bank，下一周期进入 WB_REQ |
| WB_REQ | 用 Victim Tag 和请求 Index 构造行首地址，直接提交 SRAM 输出的 256 bit 数据。握手后进入 WB_WAIT |
| WB_WAIT | 写回响应握手成功且无错误时进入 REFILL_REQ。出错则记录错误并进入 RESP |
| REFILL_REQ | 将请求地址低 5 位清零，提交整行读请求。握手后进入 REFILL_WAIT |
| REFILL_WAIT | 整行读响应握手时，数据无误则直接安装，出错则只记录错误。两种情况都进入 RESP |
| RESP | 保持响应 ID、数据和错误标志稳定。CPU 接收后回到 IDLE |

**读取与保持。** SELECT 复用 S2 留下的 4 路 Tag 输出，依赖 V0 全局阻塞期间没有新请求覆盖它们。SELECT 与 VICTIM_READ 分开，使替换决策和 Data SRAM 访问各占一拍。WB_REQ 等待握手时禁止新的 Data SRAM 访问，保持写回数据稳定。

**安装与响应。** 在无错误的整行读响应握手沿，同时写入 Data、Tag、Valid 和 Dirty，更新 PLRU，并锁存 32 bit 响应数据及本次错误标志。Miss Handler 无需额外的整行缓冲。CPU 反压只延长 RESP，不会重复安装。

- Load Miss 直接安装原行，Dirty 清零，按请求 Bank 提取目标 Word 返回。
- Store Miss 先用组合逻辑按 WSTRB 合并目标 Word，再安装整行，Dirty 置 1，返回数据为零。

**错误处理。** 写回失败时跳过 Refill。写回或 Refill 失败均向 CPU 返回错误，保留原行及其元数据。即使写回成功，也等到新行成功安装时才覆盖原 Dirty 位。

## 9. AXI4 Controller 内部控制

读写各用一个四状态 FSM。任一 FSM 离开 IDLE 即表示全局 Busy。两个 FSM 都空闲时才接收整行请求，同时到达时写优先。请求握手时锁存地址和 ID，写请求还要锁存整行数据。V0 的 Miss Handler 提供 ID 0，Controller 按收到的 ID 发起 AXI 事务并返回内部响应。

### Read Engine

`IDLE → SEND_AR → RECEIVE_R → RESP → IDLE`

- SEND_AR 保持 ARVALID 和地址等字段稳定，AR 握手后进入 RECEIVE_R。
- RECEIVE_R 持续拉高 RREADY。3 bit 计数器从 0 开始，仅在 R 握手时将 RDATA 写入对应的 32 bit 位置。非末拍握手后计数加一，第 8 拍与 RLAST 一起握手后进入 RESP。
- 逐拍累积非 OKAY 的 RRESP，包括最后一拍。中途出错仍收完整个 Burst，再向 Miss Handler 报告整行错误。

### Write Engine

`IDLE → SEND → WAIT_B → RESP → IDLE`

- SEND 中 AW 和 W 独立产生 Valid，互不等待。AW 握手后置位 `aw_done`，停止发送地址。
- W 用独立的 3 bit 计数器从整行缓冲区选择数据，仅在 W 握手时推进。第 8 拍拉高 WLAST，握手后置位 `w_done`。反压期间保持 WVALID、WDATA、WSTRB 和 WLAST 稳定。
- 判断两个通道是否都完成时，同时考虑已置位的完成标志和本周期的 AW 握手、末拍 W 握手。最后一个通道完成的时钟沿直接进入 WAIT_B。
- WAIT_B 持续拉高 BREADY，B 握手时记录 BRESP 是否为非 OKAY，进入 RESP。

### 响应、复位与验证

两个 FSM 在各自的 RESP 状态保持内部响应有效、内容稳定。只有 Miss Handler 接收响应后才释放 Busy，下一周期才能接收新请求。V0 不设额外响应队列。

复位时两个 FSM 回到 IDLE，ARVALID、AWVALID、WVALID 拉低。计数器、完成标志和错误标志复位清零，并在每笔对应请求开始时重新清零。地址、ID 和数据缓冲区无需复位。

后续用 SVA 和 C++ 检查 RID/BID 匹配、RLAST 位置及反压期间的信号稳定性。写事务定向测试覆盖 AW 先完成、全部 W 先完成、AW 与末拍 W 同周期完成三种情况。

## 10. 模块划分、接口与工程组织

V0 规划 9 个 RTL 模块和 1 个公共包。流水线与准入控制共享命中、反压和 Bank 冲突信号，集中在 `dcache_core` 内。Valid 和 Dirty 的读写时机与 Tag SRAM 不同，由独立模块管理。

| 模块 | 职责 |
|---|---|
| `dcache_top` | 连接 Core 和 AXI4 Controller，对外提供 CPU 与 AXI4 端口 |
| `dcache_core` | S1/S2 流水线、请求准入、Bank 冲突检测、阵列访问授权、CPU 响应选择 |
| `dcache_tag_array` | 4 个 Tag SRAM，并行读 4 Way，安装时写指定 Way |
| `dcache_data_array` | 将 Word 读写和整行读写映射到 32 个 1RW Bank，执行 Core 已授权的访问 |
| `dcache_metadata` | 保存 Valid 和 Dirty，S1 与 Miss Handler 共享查询地址 |
| `dcache_plru` | 维护 Tree-PLRU 状态，提供候选 Way |
| `dcache_miss_handler` | 保存 Miss 上下文，优先选择无效 Way，控制写回、填充、安装和响应 |
| `axi4_line_controller` | 在同一模块内实现独立读写 FSM 和两个整行缓冲区 |
| `sram_1rw` | 参数化同步 SRAM，遵循第 7 节的输出保持约定 |

### 接口与类型

顶层 CPU、AXI4 和底层 SRAM 端口使用普通信号。内部事务用 `struct packed` 打包载荷，Valid 和 Ready 单独传递。V0 暂不使用 `interface` 和 `modport`。

| 载荷类型 | 字段 |
|---|---|
| `cpu_req_t` | id、addr、write、wdata、wstrb，S2 移交 Miss 时复用 |
| `cpu_resp_t` | id、rdata、error |
| `line_rd_req_t` | addr、id |
| `line_rd_resp_t` | data、id、error |
| `line_wr_req_t` | addr、id、data |
| `line_wr_resp_t` | id、error |

CPU ID 默认 4 bit，与 3 bit 的整行事务 ID 独立。Core 与 Controller 之间只传递整行事务。各模块的 FSM 枚举类型留在模块内部。

### 参数与文件组织

- `dcache_pkg.sv` 集中定义基础配置、派生位宽、公共类型和地址解析函数。V0 固定 4 Way、两级流水。
- `sram_1rw` 按深度、数据宽度和掩码宽度参数化。Tag 为 64 × 21 bit，1 位掩码控制整项。Data 为 64 × 32 bit，4 位掩码分别控制 4 个字节。
- RTL 文件平铺在 `rtl/`，每个模块一个同名文件。`rtl/files.f` 列出编译顺序，公共包在前。C++ 验证代码放在 `testbench/include/` 和 `testbench/src/`。
- 输入、输出端口使用 `_i`、`_o`，寄存器当前值和下一值使用 `_q`、`_d`，握手事件使用 `_fire`。
- 单时钟域，上升沿触发，内部采用低有效同步复位。控制状态和有效位复位，SRAM 内容及整行数据缓冲区无需清零。AXI 复位期间的输出要求见第 9 节。

## 11. 独立验证方案

使用 Verilator + C++，每完成一个 RTL 模块就独立验证，再做整机定向测试和随机差分。模块内用 SVA 检查握手稳定性、命中唯一性、Bank 端口冲突、写回顺序、安装条件和 AXI Burst。

- **双内存**。两份字节寻址内存初值相同，独立更新。Golden Model 根据 CPU 请求维护 Reference Memory，AXI Slave 根据总线事务读写 Backing Memory。脏行写回前允许两份数据不同。
- **Scoreboard**。上升沿前采样所有握手。正常无错误测试在请求握手时更新参考 Store 或保存 Load 预期值。响应握手时按 ID 核对结果并释放 ID，V0 额外检查按序返回。错误注入单独定向测试，失败的 Store 不提交到参考内存。
- **AXI 与写回**。随机化合法延迟和反压，覆盖 W 先于 AW。监控写回地址、数据和 Burst。测试结束后用预留地址逐组替换脏行，排空事务后比较两份内存。
- **覆盖与调试**。混合热点、同 Set 冲突、连续地址、同 Bank 冲突、读写相关和均匀随机访问。记录种子与事务历史，用请求超时和全局无进展检测定位卡死，失败后可重跑并开启 FST。
- **性能基线**。使用相同请求序列、初始内存和延迟配置，统计命中率、延迟、吞吐率、写回和各类阻塞周期，排除末尾强制替换阶段。
