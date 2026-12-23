# What a cleanup may do with the bindings of its function

A `defer` body runs as code of the function that registers it, on every way out. It reads, assigns and consumes that function's bindings directly.

| Program | What it covers |
|---|---|
| `loop_variable` | a variable declared in the loop body that registers the cleanup |
| `given_back_after_move` | a variable that is moved away and always assigned again before any exit |
| `consumed_by_cleanup` | the cleanup moves a binding away, on a return and on an error |
| `method_reads_module_constant` | the cleanup calls a method that suspends and reads a module constant |
| `nested_and_leaving` | a cleanup inside a cleanup, and `continue`, `break` and `return` out of a loop with one |
| `match_arm` | a cleanup in an arm runs when that arm ends, also by `return`, `break` and `continue`, and never for another arm |
| `closure_in_cleanup` | variables of a cleanup in a loop, reached by a closure and by a `ref` argument |
| `cancelled_wait` | a cancelled task runs two cleanups, one of which waits |
