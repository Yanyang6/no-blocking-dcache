# V0 P9 · dcache_core

[RTL](../../rtl/dcache_core.sv) · [独立测试](../../testbench/tests/dcache_core.cc) · `make test-core`

## 1. 要实现什么硬件

想象 CPU 连续发来两个地址 A 和 B。A 在查哪一路命中时，B 能不能开始读 SRAM？Core 需要在这一拍内给出答案。

```text
CPU 请求 ── S1 拆地址 ─┬─ 请求寄存器 ──────┐
                      ├─ Valid 快照 ──────┤
                      ├─ 4 路 Tag SRAM ───┼─ S2 比较 → hit_way
                      └─ 4 路 Word 读取 ──┘             │
                                      命中 ────────────┤
                                      缺失 → P8 ──────┴─ CPU 响应
                                              ↕
                                           整行接口
```

图里的寄存器和同步 SRAM 在**同一个上升沿**更新。S1 直接使用 CPU 输入，S2 持有一笔已接收的请求。P8 忙时独占阵列。V0 连续命中、无冲突且 CPU 持续接收响应时，每拍可以完成一笔。

| 操作 | S1 发起 | S2 或 P8 完成 |
|---|---|---|
| Load Hit | 查 4 路 Tag、Valid，读目标 Bank 的 4 个 Word | 选中一个 Word 返回，响应握手时更新 PLRU |
| Store Hit | 查 4 路 Tag、Valid | 响应握手时按字节写一个 Word，置 Dirty，更新 PLRU |
| Load / Store Miss | 同各自的 Hit | S2 把请求交给 P8，等它完成替换并返回响应 |
| CPU 暂停接收 | 停止接收后续请求 | 保持当前响应，避免重复提交 |

## 2. 接口

[源码 L5–12](../../rtl/dcache_core.sv#L5-L12)

```systemverilog
input  logic      clk_i,
input  logic      rst_n_i,
input  logic      req_valid_i,
output logic      req_ready_o,
input  cpu_req_t  req_i,
output logic      resp_valid_o,
input  logic      resp_ready_i,
output cpu_resp_t resp_o,
```

`req_valid_i && req_ready_o` 表示接收一笔请求。`resp_valid_o && resp_ready_i` 表示 CPU 取走一笔响应。两个握手可以同拍发生，分别对应 B 和 A。两笔请求的 ID 可以不同。Store 也有响应，返回数据为 0。

[源码 L14–25](../../rtl/dcache_core.sv#L14-L25)

```systemverilog
output logic          rd_req_valid_o,
input  logic          rd_req_ready_i,
output line_rd_req_t  rd_req_o,
input  logic          rd_resp_valid_i,
output logic          rd_resp_ready_o,
input  line_rd_resp_t rd_resp_i,
output logic          wr_req_valid_o,
input  logic          wr_req_ready_i,
output line_wr_req_t  wr_req_o,
input  logic          wr_resp_valid_i,
output logic          wr_resp_ready_o,
input  line_wr_resp_t wr_resp_i
```

| 通道 | Core 的动作 | 载荷 |
|---|---|---|
| rd_req | 发出 Refill 请求 | 行首地址、ID |
| rd_resp | 接收 Refill 结果 | 256 bit 数据、ID、错误位 |
| wr_req | 发出脏行写回 | 行首地址、ID、256 bit 数据 |
| wr_resp | 接收写回结果 | ID、错误位 |

每行只握手一次请求、一次响应。P9 测试直接用 C++ 模拟这四个通道。8 个 beat 的时序由 [P7](axi4_line_controller.md) 负责。

## 3. 按源码顺序读

### 3.1 同时存在的两份地址

[源码 L29–39](../../rtl/dcache_core.sv#L29-L39)

```systemverilog
index_t s1_index, s2_index;
bank_t s1_bank, s2_bank;
logic s1_fire, bank_conflict;
logic s2_valid_q;
cpu_req_t s2_req_q;
logic [NUM_WAYS-1:0] s2_way_valid_q, valid_vec, dirty_vec, hit_vec;
tag_t tags [0:NUM_WAYS-1];
word_t words [0:NUM_WAYS-1];
way_t hit_way;
logic hit_valid, hit_fire, store_fire;
cpu_resp_t hit_resp;
```

先分清三个 Valid。`s2_valid_q` 表示 S2 有请求。`s2_way_valid_q` 是这笔请求所在组的 4 个有效位。`valid_vec` 是 Metadata **现在**查到的 4 个有效位，可能已经对应下一笔请求。

[源码 L41–52](../../rtl/dcache_core.sv#L41-L52)

```systemverilog
logic miss_valid, miss_ready, miss_busy, miss_resp_valid;
cpu_resp_t miss_resp;
index_t miss_index, update_index;
way_t candidate_way, victim_way, update_way;
logic victim_read, install, install_dirty;
tag_t install_tag;
line_t victim_data, install_data;

assign s1_index = get_index(req_i.addr);
assign s1_bank  = get_bank(req_i.addr);
assign s2_index = get_index(s2_req_q.addr);
assign s2_bank  = get_bank(s2_req_q.addr);
```

`miss_index` 来自 P8 保存的请求。`update_index` 和 `update_way` 则供 Metadata、PLRU 共用，后面根据操作选择来源。

假设 S2 正在处理 `0x8000_00A8`，S1 已经送来 `0x8000_00CC`。前者是 Set 5、Bank 2，后者是 Set 6、Bank 3。把两处地址都接成 `req_i.addr` 会让 A 使用 B 的 Bank 号来选数据。

### 3.2 四个比较器和一个 Way 编码器

[源码 L55–63](../../rtl/dcache_core.sv#L55-L63)

```systemverilog
always_comb begin
    hit_way = '0;
    for (int w = 0; w < NUM_WAYS; w++) begin
        hit_vec[w] = s2_way_valid_q[w] && tags[w] == get_tag(s2_req_q.addr);
        if (hit_vec[w]) hit_way = way_t'(w);
    end
end
assign hit_valid  = rst_n_i && s2_valid_q && (|hit_vec);
assign miss_valid = rst_n_i && s2_valid_q && !(|hit_vec);
```

- L56 给组合逻辑默认值。Miss 时 `hit_way` 也有确定值，后面的使能保证不会误写 Way 0。
- L57–60 展开成 4 路比较。Valid 为 0 的 Way 即使残留了相同 Tag 也不会命中。`way_t'(w)` 把循环下标转换成 2 bit 路号。
- L62–63 的 `|hit_vec` 是归约或。例如 `4'b0100` 表示 Way 2 命中，归约结果为 1。S2 为空时，Hit 和 Miss 都无效。

若两路同时命中，循环里后一次赋值会覆盖前一次。正确性依靠同组有效 Tag 唯一，末尾有断言检查。

<a id="hold"></a>
### 3.3 响应被挡住时，数据存在哪里？

[源码 L66–71](../../rtl/dcache_core.sv#L66-L71)

```systemverilog
assign hit_resp = '{id: s2_req_q.id, rdata: s2_req_q.write ? '0 : words[hit_way],
                    error: 1'b0};
assign resp_valid_o = hit_valid || miss_resp_valid;
assign resp_o = miss_busy ? miss_resp : hit_resp;
assign hit_fire = hit_valid && resp_ready_i;
assign store_fire = hit_fire && s2_req_q.write;
```

`hit_valid` 表示结果可用，`hit_fire` 表示 CPU 本拍接收结果。只有后者能触发命中更新。假设一个 Store Hit 被挡了三拍，前三拍 `store_fire` 都为 0，第四拍握手才写一次。

Load Hit 的 `words[hit_way]` 直接接到响应。这里没有独立 Response Register。要让输出稳定，需要同时满足三件事。

1. S2 的请求和 Valid 快照保持，地址和 ID 不变。
2. 新请求无法握手，Tag 和 Data SRAM 都不发起新读。P8 此时空闲，阵列也没有整行访问。[同步 SRAM](sram_1rw.md) 在未使能时保持输出。
3. Tag、Valid 和地址不变，比较结果及选中的 Word 也不变。

Miss 响应由 P8 自己保持。`miss_busy` 选择数据来源，`miss_resp_valid` 决定 P8 的数据何时有意义。等待内存的过程中，Busy 可以连续很多拍为 1。

<a id="conflict"></a>
### 3.4 哪些情况下能接收下一笔？

[源码 L75–77](../../rtl/dcache_core.sv#L75-L77)

```systemverilog
assign bank_conflict = store_fire && req_valid_i && !req_i.write && s1_bank == s2_bank;
assign req_ready_o = rst_n_i && !miss_busy && (!s2_valid_q || hit_fire) && !bank_conflict;
assign s1_fire = req_valid_i && req_ready_o;
```

先看 L76 中间的 `!s2_valid_q || hit_fire`。S2 为空，或者旧 Hit 在本拍完成，才有空间接收下一笔。再排除 P8 忙和 Bank 冲突。

假设 S2 是一笔命中 Way 1、Set 5、Bank 2 的 Store，CPU 已准备接收响应。

| S1 请求 | 本拍能接收吗 | 为什么 |
|---|---|---|
| Load Set 6、Bank 2 | 否 | 4 路读包含 Way 1 的 Bank 2，和写使用同一个 1RW 端口 |
| Load Set 5、Bank 3 | 能 | 读写落在不同 Bank |
| Store Set 5、Bank 2 | 能 | S1 的 Store 只读 Tag 和 Valid |

第一行容易误判。Set 5 和 Set 6 是同一个 SRAM 里的两个行地址。即使地址不同，单端口也只能做一次访问。冲突只挡住新 Load，旧 Store 仍然写入。若反过来连旧 Store 也冻结，两笔请求就会一直互相等待。

### 3.5 S2 的装入、清空和保持

[源码 L79–89](../../rtl/dcache_core.sv#L79-L89)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        s2_valid_q <= 1'b0;
    end else if (s1_fire) begin
        s2_valid_q <= 1'b1;
        s2_req_q <= req_i;
        s2_way_valid_q <= valid_vec;
    end else if (hit_fire || (miss_valid && miss_ready)) begin
        s2_valid_q <= 1'b0;
    end
end
```

`s1_fire` 的优先级高于清空。连续命中时，A 完成的上升沿正好装入 B，下一拍 S2 仍然有效。没有新请求且旧请求完成或移交，才清空。所有分支都不满足时寄存器保持。

以同 Bank 的 Store A 和 Load B 为例，两笔都命中。

| 拍 | S2 | CPU 送入 | 拍末上升沿发生什么 |
|---|---|---|---|
| N | 空 | A | 接收 A，读 Tag |
| N+1 | A，响应被反压 | B | S2 保持，A 没有写入 |
| N+2 | A，响应握手 | B | 写入 A，Bank 冲突挡住 B，S2 清空 |
| N+3 | 空 | B | 接收 B，读 Tag 和刚写过的 Bank |
| N+4 | B | 无 | 返回新数据 |

这里要求上游在请求未被接收时持续保持 Valid 和请求内容。若 B 访问不同 Bank，N+2 就能接收，N+3 即可返回。

### 3.6 阵列的使能来自哪里？

[源码 L91–100](../../rtl/dcache_core.sv#L91-L100)

```systemverilog
dcache_tag_array u_tag (
    .clk_i,
    .read_en_i     (s1_fire),
    .read_index_i  (s1_index),
    .read_tags_o   (tags),
    .write_en_i    (install),
    .write_index_i (miss_index),
    .write_way_i   (victim_way),
    .write_tag_i   (install_tag)
);
```

每笔请求都要比 Tag，所以 `read_en_i` 接 `s1_fire`。只有安装新行会改 Tag，Store Hit 只改数据和 Dirty。

[源码 L102–122](../../rtl/dcache_core.sv#L102-L122)

```systemverilog
dcache_data_array u_data (
    .clk_i,
    .word_read_en_i     (s1_fire && !req_i.write),
    .word_read_index_i  (s1_index),
    .word_read_bank_i   (s1_bank),
    .s2_bank_i          (s2_bank),
    .read_words_o       (words),
    .word_write_en_i    (store_fire),
    .word_write_index_i (s2_index),
    .word_write_way_i   (hit_way),
    .word_write_bank_i  (s2_bank),
    .word_write_data_i  (s2_req_q.wdata),
    .word_write_mask_i  (s2_req_q.wstrb),
    .victim_way_i       (victim_way),
    .line_read_en_i     (victim_read),
    .line_read_index_i  (miss_index),
    .read_line_o        (victim_data),
    .line_write_en_i    (install),
    .line_write_index_i (miss_index),
    .line_write_data_i  (install_data)
);
```

- L104–108 发起读用 `s1_bank`，取回结果用 `s2_bank`。这两个端口的区别可以对照 [P6 的 Bank 选择](dcache_data_array.md#bank)。
- L109–114 写入位置、数据和掩码全部来自 S2。若接成 S1 的 `req_i.wstrb`，连续 Store 就可能拿下一笔的掩码写当前数据。
- L115–121 整行端口交给 P8。读旧行和安装新行使用相同的组号、路号，安装时一次更新全部 8 个 Bank。

### 3.7 Metadata 和 PLRU 为什么共用更新地址？

[源码 L125–146](../../rtl/dcache_core.sv#L125-L146)

```systemverilog
assign update_index = install ? miss_index : s2_index;
assign update_way = install ? victim_way : hit_way;
dcache_metadata u_metadata (
    .clk_i, .rst_n_i,
    .query_index_i   (miss_busy ? miss_index : s1_index),
    .valid_o         (valid_vec),
    .dirty_o         (dirty_vec),
    .update_index_i  (update_index),
    .update_way_i    (update_way),
    .store_hit_i     (store_fire),
    .install_i       (install),
    .install_dirty_i (install_dirty)
);

dcache_plru u_plru (
    .clk_i, .rst_n_i,
    .query_index_i   (miss_index),
    .candidate_way_o (candidate_way),
    .update_en_i     (hit_fire || install),
    .update_index_i  (update_index),
    .update_way_i    (update_way)
);
```

| 事件 | 更新位置 | Metadata | PLRU |
|---|---|---|---|
| Load Hit 握手 | S2 组、命中路 | 保持 | 更新 |
| Store Hit 握手 | S2 组、命中路 | 置 Dirty | 更新 |
| 安装新行 | Miss 组、被替换路 | 置 Valid，写入新 Dirty | 更新 |

查询和更新可以指向不同的组。L129 空闲时供 S1 读 Valid，P8 忙时转给它读 Valid 和 Dirty。L141 的 PLRU 查询只服务于替换，所以一直连着 `miss_index`。

<a id="miss"></a>
### 3.8 为什么 Miss 移交当拍就要暂停 S1？

[源码 L148–173](../../rtl/dcache_core.sv#L148-L173)

```systemverilog
dcache_miss_handler u_miss (
    .clk_i, .rst_n_i,
    .miss_valid_i    (miss_valid),
    .miss_ready_o    (miss_ready),
    .miss_req_i      (s2_req_q),
    .busy_o          (miss_busy),
    .resp_valid_o    (miss_resp_valid),
    .resp_ready_i    (resp_ready_i),
    .resp_o          (miss_resp),
    .index_o         (miss_index),
    .tags_i          (tags),
    .valid_i         (valid_vec),
    .dirty_i         (dirty_vec),
    .candidate_way_i (candidate_way),
    .victim_way_o    (victim_way),
    .line_read_en_o  (victim_read),
    .victim_data_i   (victim_data),
    .install_o       (install),
    .install_tag_o   (install_tag),
    .install_data_o  (install_data),
    .install_dirty_o (install_dirty),
    .rd_req_valid_o, .rd_req_ready_i, .rd_req_o,
    .rd_resp_valid_i, .rd_resp_ready_o, .rd_resp_i,
    .wr_req_valid_o, .wr_req_ready_i, .wr_req_o,
    .wr_resp_valid_i, .wr_resp_ready_o, .wr_resp_i
);
```

L150–153 传递旧请求。L157–168 连接阵列和替换信息。L169–172 使用同名端口简写，整行通道直接连到 Core 边界。

| 拍 | S2 / P8 | Tag SRAM 输出 |
|---|---|---|
| N | S1 接收 A | 拍末发起对 A 所在组的读 |
| N+1 | S2 判定 Miss，P8 仍空闲，拍末接收 A | A 所在组的 4 个 Tag |
| N+2 | P8 进入 SELECT，S2 已空 | 仍是 A 所在组的 4 个 Tag |

如果只检查 `!miss_busy`，N+1 可能接收 B。N+2 的 Tag 就会变成 B 所在组的值，P8 却仍用 A 的组号拼写回地址，可能写错内存位置。L76 中 S2 有效且 `hit_fire=0` 已经挡住了这次读取。随后由 `miss_busy` 一直阻塞到 Miss 响应握手，下一拍恢复接收。

### 3.9 断言检查什么？

[源码 L175–186](../../rtl/dcache_core.sv#L175-L186)

```systemverilog
`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (s2_valid_q |-> $onehot0(hit_vec));
    assert property (miss_busy |-> !s2_valid_q && !req_ready_o);
    assert property (miss_valid |-> !s1_fire);
    assert property (miss_valid && miss_ready |=> miss_busy && !s2_valid_q);
    assert property (bank_conflict |=> !s2_valid_q);
    assert property (hit_valid && !resp_ready_i |=>
                     s2_valid_q && $stable({s2_req_q, s2_way_valid_q}));
    assert property (resp_valid_o && !resp_ready_i |=> resp_valid_o && $stable(resp_o));
    assert property (!(hit_valid && miss_resp_valid));
```

L178 允许零命中或单路命中。L179–182 检查 P8 独占、移交和 Bank 冲突后的空拍。L183–185 分别检查内部上下文和对外响应。L186 保证两个响应源互斥。

[源码 L188–195](../../rtl/dcache_core.sv#L188-L195)

```systemverilog
always_ff @(posedge clk_i) begin
    if (rst_n_i && s2_valid_q) begin
        for (int a = 0; a < NUM_WAYS; a++)
            for (int b = a + 1; b < NUM_WAYS; b++)
                if (s2_way_valid_q[a] && s2_way_valid_q[b])
                    assert (tags[a] != tags[b]);
    end
end
```

`$onehot0(hit_vec)` 只看当前请求。若 Way 0、Way 1 都存了 Tag X，而请求查的是 Y，命中向量仍可能全零。双层循环额外检查当前组全部 6 对有效 Way，能更早发现重复安装。

## 4. 独立验证

```sh
make test-core
make test-core ARGS=42
make wave TOP=dcache_core
```

测试维护 CPU 参考内存和下游内存。成功 Store 在响应握手时先更新参考内存，再处理同沿接收的新请求。V0 允许这样做，因为下一笔请求最早在上一笔成功命中握手时进入。失败 Store 不更新参考值。

逐笔检查响应 ID、数据和错误位，逐行检查写回地址和全部 8 个 Word。随机阶段结束后访问保留区的 512 条新行，迫使旧脏行写回，再比较两份内存。否则，留在 Cache 里的最后一次 Store 可能始终没有被验证到。
