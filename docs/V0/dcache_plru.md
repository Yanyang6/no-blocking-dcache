# P3 · 四路 Tree-PLRU — `dcache_plru`

[目录](README.md) · [RTL](../../rtl/dcache_plru.sv) · [独立测试](../../testbench/tests/dcache_plru.cc) · `make test-plru`

每个 Set 只存 3 个方向位。每位指向优先替换的孩子，0 向左，1 向右。`root` 管两组 Way，`left` 和 `right` 各管一对。

```text
                   root
              0 /        \ 1
             left        right
           0 /  \ 1    0 /  \ 1
           W0    W1    W2    W3
           00    01    10    11
```

## 查询时顺着树走

```systemverilog
assign query = tree_q[query_index_i];
assign candidate_way_o = {query.root, query.root ? query.right : query.left};
```

候选 Way 的高位直接取根，低位用根选择子节点。按 `{root,left,right}` 记状态，`110` 先向右，再按 right=0 向左，得到 `10`，即 Way 2。P8 只有在 4 路全部有效时才使用这个候选。

## 更新时让指针避开刚访问的路径

`update_way_i` 是二进制编号。以 Way 2 为例，`2'b10` 的高位决定进入右子树，低位决定访问其左孩子。更新后根指左，右节点指右，左节点保持。

| 访问 Way | root 新值 | left 新值 | right 新值 |
|---|---:|---:|---:|
| 0 | 1 | 1 | 保持 |
| 1 | 1 | 0 | 保持 |
| 2 | 0 | 保持 | 1 |
| 3 | 0 | 保持 | 0 |

上升沿只有 `update_en_i` 有效才更新对应 Set，复位优先清零。假设连续访问 Set 5，复位后访问 Way 0 使状态从 `000` 变成 `110`，再访问 Way 2 得到 `011`。下一次查询得到 Way 1。局部赋值让未访问的子树保留历史信息。

## 如何检查更新？

```systemverilog
update_en_i |=> tree_q[$past(update_index_i)].root != $past(update_way_i[1])
```

N 拍访问 Set 5 的 Way 2，N+1 拍要检查 Set 5 的根等于 0。两个 `$past` 取回旧组号和旧方向，根节点要读更新后的值。即使 N+1 拍已经在访问 Set 8，检查对象依然是 Set 5。

这条断言只查根。独立测试用各 Way 的最后访问时间推算候选，遍历 8 种树状态和 4 种更新，并通过再访问另一半树观察先前更新的子节点。
