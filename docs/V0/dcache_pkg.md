# P1 · 公共类型与地址解析 — `dcache_pkg`

[目录](README.md) · [RTL](../../rtl/dcache_pkg.sv) · [独立测试](../../testbench/tests/dcache_pkg_test.sv) · `make test-pkg`

这个包统一了模块之间对地址、位宽和事务布局的理解。`rtl/files.f` 把它排在第一位，后续模块才能在端口声明中使用 `tag_t` 等类型。

## 从一个地址推导所有索引

8 KiB ÷ 4 Way ÷ 32 B = 64 Set。每行有 8 个 4 B Word，因此 5 位行内偏移可拆成 3 位 Bank 和 2 位字节号。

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

```systemverilog
return index_t'(addr >> OFFSET_WIDTH);
```

先右移 5 位丢掉行内偏移，再转成 6 bit 的 `index_t`，高位 Tag 也就截掉了。地址里没有 Way 字段。命中 Way 来自 Tag 比较，替换 Way 由 [P8](dcache_miss_handler.md) 选出。

## 六种载荷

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
