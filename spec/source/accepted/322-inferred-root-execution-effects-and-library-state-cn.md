# 已接受目标规则：322 - 主执行流效果推导与库模块可变状态

> 2026-11-16 从任务文档迁入统一规范源。此处维护已接受的目标定义；原任务只维护实施、依赖、理由与验收记录。
> 迁入不表示实现完成。下面保留的示例是目标验收材料，不能据此声称当前编译器、VM 或 AOT 已支持。历史修订和已明确被取代的规则保持历史身份；不能将旧版本重新激活。
> 实施任务：[322-inferred-root-execution-effects-and-library-state-cn](../../../../xray-docs/tasks/archive/322-inferred-root-execution-effects-and-library-state-cn.md)。


## 已整合的权威定义

函数对线程的要求改为声明，不再从函数体推导；`requires_root`、未决状态和参数化效果公式都已删除。本页只保留来源索引，不再重复旧定义。

- [线程要求、函数类型标志与效果摘要](../sections/018-17-compilation-pipeline.md)（§17.38）。
- 库文件的变量属于主线程域，读写它的函数须是 `main fn`；库文件的常量须满足 Sendable（同上）。
- `go`、`Thread.spawn` 与 `sendable fn` 按实际捕获检查（同上）。

<!-- Preserved task anchors point to the authoritative definitions above. -->
<a id="21-选择-requires_root"></a>
<a id="22-事实和未决状态分离"></a>
<a id="23-目标示例"></a>
<a id="41-不丢失的效果上界"></a>
<a id="42-最小实用的符号效果"></a>
