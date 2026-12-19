# Typed catches after cleanup

Run the product cases with `run_lir_invoke_try_assert.py --fixtures tests/fixtures/lir_cli/invoke_defer/caught`.

- `scope_call` exercises success and business failure at the same call site. Normal scope exit runs one cleanup. Failure runs that cleanup before the typed catch reads the original payload.
- `nested_scope_call` checks the order across two scopes. The normal path resumes inside the outer scope after the inner cleanup. The failure path runs both cleanups before the handler and skips the rest of both scopes.
- `scope_throw` constructs the enum at a local throw and reads its payload after cleanup.
- `state_after_error_cleanup` checks the distinct live scalar state for two failure predecessors and the value written by the cleanup through its captured binding.
- `callee_may_panic` checks that division by zero ends the process before cleanup or the business handler can run.
- `scope_catch_inside` catches the callee's error inside the active scope. The handler reads the payload in that scope, and the scope's single cleanup runs once at its own exit on both paths. A String built before the call is retired on the failure edge.
- `guarded_division` is the shape of the `control_flow` demo. Each callee divides only on the edge where its divisor was compared with zero (`b == 0` false edge, `0 != b` true edge), so the call is a panic-free leaf.
- `constant_divisor` divides by a nonzero constant inside a callee that is called and caught on every loop iteration.
- `guard_wrong_edge` divides on the edge where the divisor is zero, and `guard_after_merge` divides after a join that the zero test does not dominate. Both reach E0420 before cleanup.
- `string_payload_call_inside` and `string_payload_throw_inside` catch an error whose payload holds a String inside the active scope. Both print the handler marker and then run the cleanup exactly once.
- `string_crossing_call_inside` keeps a String created before the scope alive across a call caught inside the scope. On the failure path the handler returns without it; the cleanup runs at that return and the String is retired exactly once.
- `class_crossing_call_inside` does the same with a class instance. Retiring it may run guest code, so a landing inside the scope may not retire it and the call stays rejected.
- `string_across_leaving_call` keeps a String alive across a call whose failure leaves the active scope for an outer handler. That edge still has no owner transfer and stays rejected.

Clean Windows Release `fe9e52416` accepted the original scope, nesting, direct throw and division inputs in Source. The VM, C emission and native build then reported active-cleanup lowering refusals at those cases.
