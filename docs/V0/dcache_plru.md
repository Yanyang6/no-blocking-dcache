# P3 · 四路 Tree-PLRU — `dcache_plru`

[目录](README.md) · [RTL](../../rtl/dcache_plru.sv) · [独立测试](../../testbench/tests/dcache_plru.cc) · `make test-plru`

## 1. 这个模块实现什么硬件？

每个 Set 只存 3 个方向位。每位指向优先替换的孩子，0 向左，1 向右。`root` 管两组 Way，`left` 和 `right` 各管一对。

```text
                   root
              0 /        \ 1
             left        right
           0 /  \ 1    0 /  \ 1
           W0    W1    W2    W3
           00    01    10    11
```

共 64 × 3 = 192 个状态位，加上组合查询和更新逻辑。模块支持两个操作，**查询一个 Set 的候选 Way**，以及**记录某个 Way 刚被访问过**。它看不到 Valid，所以无效行优先由 [Miss Handler](dcache_miss_handler.md) 处理。

## 2. 接口分成查询和更新两组

[源码 L5–12](../../rtl/dcache_plru.sv#L5-L12)

```systemverilog
input  logic   clk_i,
input  logic   rst_n_i,
input  index_t query_index_i,
output way_t   candidate_way_o,

input  logic   update_en_i,
input  index_t update_index_i,
input  way_t   update_way_i
```

- `query_index_i` 选择读取的 Set，`candidate_way_o` 组合返回 2 bit 编号，查询本身不会改变树。
- `update_en_i` 有效时，拍末根据 `update_index_i` 和 `update_way_i` 更新一棵树。两组 Index 可以不同。
- `rst_n_i` 在 `clk_i` 上升沿为低时清空全部状态。若查询和更新同组，沿前看到旧树，沿后才能看到新树。

## 3. 先看树存在哪里，再看怎样查

[源码 L15–25](../../rtl/dcache_plru.sv#L15-L25)

```systemverilog
typedef struct packed {
    logic root;
    logic left;
    logic right;
} tree_t;

tree_t tree_q [0:NUM_SETS-1];
tree_t query;

assign query = tree_q[query_index_i];
assign candidate_way_o = {query.root, query.root ? query.right : query.left};
```

`tree_t` 把三个 1 bit 字段紧密排列。`tree_q` 里每个 Set 都有一份，`query` 只是把其中一份接到组合逻辑上。

候选 Way 的高位直接取根，低位用根选择子节点。按 `{root,left,right}` 记状态，`110` 先向右，再按 right=0 向左，得到 `10`，即 Way 2。P8 只有在 4 路全部有效时才使用这个候选。

## 4. 为什么更新时要取反？

[源码 L27–38](../../rtl/dcache_plru.sv#L27-L38)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        tree_q <= '{default: '0};
    end else if (update_en_i) begin
        // Point away from the accessed way. Leave the other subtree intact.
        tree_q[update_index_i].root <= ~update_way_i[1];
        if (update_way_i[1])
            tree_q[update_index_i].right <= ~update_way_i[0];
        else
            tree_q[update_index_i].left <= ~update_way_i[0];
    end
end
```

复位分支用 `'{default: '0}` 一次清零全部树。随后只在更新使能有效时改访问路径上的两个字段。

`update_way_i` 是二进制编号。以 Way 2 为例，`2'b10` 的高位决定进入右子树，低位决定访问其左孩子。更新后根指左，右节点指右，左节点保持。

| 访问 Way | root 新值 | left 新值 | right 新值 |
|---|---:|---:|---:|
| 0 | 1 | 1 | 保持 |
| 1 | 1 | 0 | 保持 |
| 2 | 0 | 保持 | 1 |
| 3 | 0 | 保持 | 0 |

上升沿只有 `update_en_i` 有效才更新对应 Set，复位优先清零。假设连续访问 Set 5，复位后访问 Way 0 使状态从 `000` 变成 `110`，再访问 Way 2 得到 `011`。下一次查询得到 Way 1。局部赋值让未访问的子树保留历史信息。

## 5. 为什么断言里有两个 $past？

[源码 L41–43](../../rtl/dcache_plru.sv#L41-L43)

```systemverilog
initial assert (NUM_WAYS == 4);
assert property (@(posedge clk_i) disable iff (!rst_n_i)
    update_en_i |=> tree_q[$past(update_index_i)].root != $past(update_way_i[1]));
```

第一行限制当前实现为 4 Way。第二条断言中，左边的数组下标要回看上一拍，但取出的根节点应该是当前值。

N 拍访问 Set 5 的 Way 2，N+1 拍要检查 Set 5 的根等于 0。两个 `$past` 取回旧组号和旧方向，根节点要读更新后的值。即使 N+1 拍已经在访问 Set 8，检查对象依然是 Set 5。

这条断言只查根。独立测试用各 Way 的最后访问时间推算候选，遍历 8 种树状态和 4 种更新，并通过再访问另一半树观察先前更新的子节点。
