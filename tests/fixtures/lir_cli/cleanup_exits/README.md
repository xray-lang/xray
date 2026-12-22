# Cleanup on every exit

Each program exists twice. `*_defer.xr` registers its cleanup with `defer`. `*_hand.xr` writes the same cleanup before every exit, and an error exit catches the error, cleans up and throws it again. Nothing else differs between the two.

Both forms must print the same bytes in the VM and natively, so `cases.json` gives them one expectation. It was taken from the hand-written form. A difference is a defect in how `defer` is compiled, not a new expectation.

The names say what the cleanup reads or what crosses it:

| Name | Cleanup |
|---|---|
| `array_capture`, `string_capture`, `nullable_capture` | reads a managed or optional local |
| `class`, `class_loop`, `class_in_method`, `class_method_result` | calls a method on a local object |
| `f64_rebound`, `i64_rebound` | reads a variable that is assigned after the `defer` |
| `array_read`, `map_param`, `loop_result`, `string_result`, `call_string_result` | runs after the function has computed its result |
| `throw_*` | also runs when an error leaves the function |

A cancelled task and a cleanup that suspends have no hand-written form. Their programs are in `invoke_defer` and `await_cancel`.
