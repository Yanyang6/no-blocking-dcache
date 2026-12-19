# V1 RTL 改动

对照 V0 `b839349` 和 V1 `03eeba0`，按源码顺序阅读。

1. [dcache_core](dcache_core.md) · 放行异组请求、选择正确的响应和 Valid。
2. [dcache_miss_handler](dcache_miss_handler.md) · S2 Hit 与 Refill 相遇时谁先完成。
3. [sram_1rw](sram_1rw.md) · 第二笔 Miss 如何保住 Tag 读结果。

前两个模块修改了控制逻辑，SRAM 只修改了断言。其余 RTL 没有功能变化。

```sh
git diff V0 V1 -- rtl/
```
