# P5 · Tag 阵列 — `dcache_tag_array`

[目录](README.md) · [RTL](../../rtl/dcache_tag_array.sv) · [独立测试](../../testbench/tests/dcache_tag_array.cc) · `make test-tag`

Tag Array 用 4 个 [1RW SRAM](sram_1rw.md) 保存 4 路标签。每个实例深度 64、宽度 21 bit。读时还不知道命中哪一路，因此一次取出同组的 4 个 Tag。写时已经确定 Victim，只更新一路。

## 端口为什么能直接写成数组？

```systemverilog
output tag_t read_tags_o [0:NUM_WAYS-1],
```

展开类型后相当于 `output logic [20:0] read_tags_o [0:3]`。名字右边是 4 个独立元素，左边是每个元素的位宽。类似 Chisel 的 `Output(Vec(4, UInt(21.W)))`。

```text
                       read_index_i = 5
              ┌──────────┬──────────┬──────────┐
             Way 0      Way 1      Way 2      Way 3
              ↓          ↓          ↓          ↓
read_tags_o  [0]        [1]        [2]        [3]     各 21 bit
```

`read_tags_o[2]` 取 Way 2 的完整 Tag，`read_tags_o[2][5]` 再取其中的 bit 5。数组下标 2 表示 Way，Set 已由 SRAM 行地址选定。

## 跟踪 Way 2 的写使能

```systemverilog
for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way
    logic write_way;
    assign write_way = write_en_i && write_way_i == way_t'(w);
```

展开后有 4 个独立的 `write_way` 信号。`way_t'(w)` 将常量转成 2 bit。对 `gen_way[2]` 来说，比较条件就是 `write_way_i == 2'd2`。

| 操作 | Way 2 的 en | we | 使用的地址 |
|---|---:|---:|---|
| 读任意 Set | 1 | 0 | `read_index_i` |
| 安装到 Way 2 | 1 | 1 | `write_index_i` |
| 安装到其他 Way 或空闲 | 0 | 0 | 忽略 |

`.wmask_i(1'b1)` 对应唯一的 21 bit 写入段。写入时整个 Tag 一起改变。由于读会使用全部 4 路，任何写都会与并发读争用一个 1RW 端口，断言禁止同时拉高两个使能。

## 从一次读取追到 Miss

Load 或 Store 访问 `0x8000_00A8`，S1 发起 Set 5 的同步读。S2 用 `0x100000` 与 4 个输出分别比较，再由各路 Valid 过滤。Tag Array 本身不产生 Hit Vector。

如果全部未命中，V0 必须在该拍禁止下一次 Tag 读取。[P8 的 SELECT](dcache_miss_handler.md) 还要从保留的 4 个输出中选择旧 Tag 来构造写回地址。若波形里写回地址高位出错，先查 Miss 移交后 `read_en_i` 是否被错误拉高。
