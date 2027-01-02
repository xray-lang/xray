# 已接受目标规则：334 - 封闭族 match 的穷举检查：tuple 与 bool

> 2026-11-16 从任务文档迁入统一规范源。此处维护已接受的目标定义；原任务只维护实施、依赖、理由与验收记录。
> 迁入不表示实现完成。下面保留的示例是目标验收材料，不能据此声称当前编译器、VM 或 AOT 已支持。历史修订和已明确被取代的规则保持历史身份；不能将旧版本重新激活。
> 实施任务：[334-tuple-match-exhaustiveness-cn](../../../../xray-docs/tasks/334-tuple-match-exhaustiveness-cn.md)。

## 已整合的权威定义

这条规则已写入规范章节，编译器已按它检查。本页只保留来源索引。

- [封闭类型、覆盖规则与 `E0371` 的写法：§6.10](../sections/007-6-patterns.md)。
- [`match` 外面的括号属于语法本身：§3.13](../sections/004-3-expressions.md)。

<!-- Preserved task anchors point to the authoritative definitions above. -->
<a id="2-冻结的决策"></a>
<a id="d1-封闭族"></a>
<a id="d2-覆盖规则不变"></a>
<a id="d3-诊断格式"></a>
<a id="d4-不改的部分"></a>
<a id="d5-括号属于-match-语法tuple-被匹配值自带括号2026-11-01-用户决定"></a>
