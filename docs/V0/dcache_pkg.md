# P1 · 公共类型与地址解析 — `dcache_pkg`

[目录](README.md) · [RTL](../../rtl/dcache_pkg.sv) · [独立测试](../../testbench/tests/dcache_pkg_test.sv) · `make test-pkg`

## 1. 先看整个 Cache 要存什么

```text
CPU 一笔请求     32 bit 地址，32 bit 数据，4 bit ID
                         ↓
数据阵列         4 Way × 64 Set × 8 Word × 32 bit
                         ↓
一条 Cache Line  256 bit，拆成 8 个 32 bit AXI Beat
```

`dcache_pkg` 是公共包。把它单独编译不会生成 SRAM、MUX 或寄存器。模块使用这些类型声明端口，用这些函数计算地址时，位宽和组合逻辑才落到具体硬件上。

## 2. 包对外提供哪些接口？

| 要做的事 | 使用的定义 |
|---|---|
| 声明 CPU 侧请求和响应 | `cpu_req_t`、`cpu_resp_t` |
| 在 P7 和 P8 之间传送整行 | `line_rd_req_t`、`line_rd_resp_t`、`line_wr_req_t`、`line_wr_resp_t` |
| 从字节地址找到存储位置 | `get_tag`、`get_index`、`get_bank` |
| 生成下游行首地址、从行内提取一个 Word | `get_line_addr`、`get_word` |

`rtl/files.f` 把包排在第一位。其他模块在端口列表前写 `import dcache_pkg::*;`，于是端口可以直接声明成 `input index_t query_index_i`。

## 3. 从基础参数推导硬件尺寸

[源码 L3–10](../../rtl/dcache_pkg.sv#L3-L10)

```systemverilog
localparam int unsigned ADDR_WIDTH       = 32;
localparam int unsigned CPU_DATA_WIDTH   = 32;
localparam int unsigned CPU_ID_WIDTH     = 4;
localparam int unsigned CACHE_SIZE_BYTES = 8192;
localparam int unsigned LINE_SIZE_BYTES  = 32;
localparam int unsigned NUM_WAYS         = 4;
localparam int unsigned AXI_DATA_WIDTH   = 32;
localparam int unsigned AXI_ID_WIDTH     = 3;
```

前 3 项约定 CPU 侧位宽。中间 3 项确定阵列形状。最后 2 项描述 AXI 总线。CPU 和 AXI 的数据宽度这里恰好相同，各自有独立名称。

[源码 L13–24](../../rtl/dcache_pkg.sv#L13-L24)

```systemverilog
localparam int unsigned WORD_BYTES     = CPU_DATA_WIDTH / 8;
localparam int unsigned LINE_WIDTH     = LINE_SIZE_BYTES * 8;
localparam int unsigned NUM_SETS       = CACHE_SIZE_BYTES / (NUM_WAYS * LINE_SIZE_BYTES);
localparam int unsigned NUM_BANKS      = LINE_SIZE_BYTES / WORD_BYTES;
localparam int unsigned BYTE_WIDTH     = $clog2(WORD_BYTES);
localparam int unsigned BANK_WIDTH     = $clog2(NUM_BANKS);
localparam int unsigned OFFSET_WIDTH   = $clog2(LINE_SIZE_BYTES);
localparam int unsigned INDEX_WIDTH    = $clog2(NUM_SETS);
localparam int unsigned TAG_WIDTH      = ADDR_WIDTH - INDEX_WIDTH - OFFSET_WIDTH;
localparam int unsigned WAY_WIDTH      = $clog2(NUM_WAYS);
localparam int unsigned AXI_BEATS      = LINE_WIDTH / AXI_DATA_WIDTH;
localparam int unsigned AXI_STRB_WIDTH = AXI_DATA_WIDTH / 8;
```

- `WORD_BYTES` 和 `LINE_WIDTH` 先统一单位。一个 CPU Word 占 4 B，一条行共 256 bit。
- `NUM_SETS` 是 8192 ÷ 4 ÷ 32 = 64。`NUM_BANKS` 是 32 ÷ 4 = 8，对应每 Way 的 8 个 SRAM。
- `$clog2` 求编号所需位宽。64 组用 6 bit，8 个 Bank 用 3 bit，4 个 Way 用 2 bit。
- `OFFSET_WIDTH` 已包含 Bank 和字节偏移。Tag 宽度为 32 − 6 − 5 = 21，无需再减去 Bank 位数。
- `AXI_BEATS` 由行宽除以总线宽度。`AXI_STRB_WIDTH` 为 4，每位控制一个字节。

## 4. 为什么要区分 bank_t、way_t 和 beat_t？

[源码 L26–37](../../rtl/dcache_pkg.sv#L26-L37)

```systemverilog
typedef logic [ADDR_WIDTH-1:0]     addr_t;
typedef logic [TAG_WIDTH-1:0]      tag_t;
typedef logic [INDEX_WIDTH-1:0]    index_t;
typedef logic [BANK_WIDTH-1:0]     bank_t;
typedef logic [WAY_WIDTH-1:0]      way_t;
typedef logic [CPU_DATA_WIDTH-1:0] word_t;
typedef logic [WORD_BYTES-1:0]     strb_t;
typedef logic [LINE_WIDTH-1:0]     line_t;
typedef logic [CPU_ID_WIDTH-1:0]   cpu_id_t;
typedef logic [AXI_ID_WIDTH-1:0]   axi_id_t;
typedef logic [AXI_STRB_WIDTH-1:0] axi_strb_t;
typedef logic [$clog2(AXI_BEATS)-1:0] beat_t;
```

`bank_t` 和 `beat_t` 都是 3 bit。前者选阵列中的列，后者记录一个 Burst 已走到哪一拍。`way_t` 是 2 bit 二进制编号，不能用来存放 4 bit 的 One-Hot 命中向量。

## 5. 请求在模块之间怎样传递？

[源码 L40–52](../../rtl/dcache_pkg.sv#L40-L52)

```systemverilog
typedef struct packed {
    cpu_id_t id;
    addr_t   addr;
    logic    write;
    word_t   wdata;
    strb_t   wstrb;
} cpu_req_t;

typedef struct packed {
    cpu_id_t id;
    word_t   rdata;
    logic    error;
} cpu_resp_t;
```

`struct packed` 按声明顺序从高位排到低位。Valid 和 Ready 在结构体外单独传递。

| 类型 | 字段从高到低 | 位数 |
|---|---|---:|
| `cpu_req_t` | id、addr、write、wdata、wstrb | 73 |
| `cpu_resp_t` | id、rdata、error | 37 |
| `line_rd_req_t` | addr、id | 35 |
| `line_rd_resp_t` | data、id、error | 260 |
| `line_wr_req_t` | addr、id、data | 291 |
| `line_wr_resp_t` | id、error | 4 |

CPU 用 4 bit ID 匹配原请求。P8 将它保存在 `req_q` 中，发给 P7 的整行事务使用独立的 3 bit ID，V0 固定为 0。CPU 请求 ID 为 12 时，看到 ARID 为 0 完全正常。

**改字段顺序时**，同步检查 [C++ 整行拆包](../../testbench/include/line_io.h) 和 [Miss 测试](../../testbench/tests/dcache_miss_handler.cc)。例如整行读响应最低 4 位存放 ID 和 Error，数据从 bit 4 开始。仅检查总位宽无法发现字段顺序变化。

## 6. 地址函数逐个看

[源码 L77–91](../../rtl/dcache_pkg.sv#L77-L91)

```systemverilog
function automatic tag_t get_tag(input addr_t addr);
    return tag_t'(addr >> (OFFSET_WIDTH + INDEX_WIDTH));
endfunction

function automatic index_t get_index(input addr_t addr);
    return index_t'(addr >> OFFSET_WIDTH);
endfunction

function automatic bank_t get_bank(input addr_t addr);
    return bank_t'(addr >> BYTE_WIDTH);
endfunction

function automatic addr_t get_line_addr(input addr_t addr);
    return addr & ~addr_t'(LINE_SIZE_BYTES - 1);
endfunction
```

```text
31                 11 10       5 4      2 1    0
+--------------------+----------+--------+------+
| Tag                | Set      | Bank   | Byte |
+--------------------+----------+--------+------+
  0x100000             5          2        0       ← 0x8000_00A8
```

| 函数 | V0 等价操作 | 示例结果 |
|---|---|---|
| `get_tag(addr)` | 取 [31:11] | `0x100000` |
| `get_index(addr)` | 取 [10:5] | 5 |
| `get_bank(addr)` | 取 [4:2] | 2 |
| `get_line_addr(addr)` | 低 5 位清零 | `0x8000_00A0` |
| `get_word(line, bank)` | 取 32 位 | Bank 2 对应 `line[95:64]` |

`get_index` 先右移 5 位丢掉行内偏移，再转成 6 bit 的 `index_t`，高位 Tag 也就截掉了。地址里没有 Way 字段。命中 Way 来自 Tag 比较，替换 Way 由 [P8](dcache_miss_handler.md) 选出。

`get_tag` 右移 11 位，只留下 Tag。`get_bank` 右移 2 位，截取低 3 位。`get_line_addr` 中 32 − 1 的二进制低 5 位全为 1，按位取反再与地址相与，恰好把行内偏移清零。

[源码 L94–96](../../rtl/dcache_pkg.sv#L94-L96)

```systemverilog
function automatic word_t get_word(input line_t line, input bank_t bank);
    return line[bank * CPU_DATA_WIDTH +: CPU_DATA_WIDTH];
endfunction
```

Bank 2 的起点是 2 × 32 = 64，向高位取 32 位得到 [95:64]。在 [P6](dcache_data_array.md) 的生成循环里，Bank 是常量，综合时能确定连线。在 [P8](dcache_miss_handler.md) 返回 Load 数据时，Bank 由请求地址决定，硬件需要在 8 个 Word 之间选择。
