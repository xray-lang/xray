# When locals end

A local that can reach an identity, here a class object that keeps a channel alive, lives to the end of its block, whether or not anything reads it again. On every way out the cleanups of the block run first, and then its locals go, the newest one first. A local that is plain storage goes after its last use instead, so a later write finds the storage in one hand. The programs count live channels with `runtime.sharedBytes()` and storage with `runtime.liveBytes()`.

| Programs | What they cover |
|---|---|
| `scope_end_unused`, `scope_end_used`, `nested_blocks`, `reverse_order` | the end of a block releases its own locals and no others |
| `cleanup_before_locals`, `cleanup_consumes` | cleanups run while the locals are alive and can hand one over |
| `loop_iterations`, `loop_break` | `continue` and `break` release what the turn declared |
| `return_value_first`, `return_from_loop` | the result is ready before the cleanups and the locals go |
| `throw_to_handler`, `throw_through_call` | an error releases the locals of every block that it leaves |
| `set_on_one_path`, `moved_then_filled` | a binding that was empty or handed over in between is released once |
| `moved_on_one_path`, `moved_in_loop` | a binding handed over on one way only is released on the others |
| `given_on_one_branch` | one branch gives a value to a binding while the other still reads it |
| `perhaps_held_kinds`, `perhaps_held_loops`, `perhaps_held_errors`, `perhaps_held_waits` | the same for every owned kind, in loops, over errors and over waits |
| `two_names_one_value`, `destructured_pair`, `endpoint_tuple_read` | each name holds its own part |
| `array_of_identities`, `struct_with_identity` | a container of identities counts as one |
| `consuming_parameter` | a `move` parameter is a local of the callee |
| `if_condition`, `while_condition`, `match_subject`, `match_payload` | a condition ends before the block, a `match` holds its subject through the arms |
| `sender_held_over_branch`, `held_over_wait` | a name keeps its value over a branch and a wait |
| `scope_body_sender`, `scope_outer_owner` | the body of a `scope` ends before the scope waits, what is outside of it after |
| `generator_left_early` | a consumer that leaves early releases the locals of the generator |
| `generator_holds_result` | a generator keeps what a call returned over its yields and releases it at its end |
| `snapshot_kept` | a copy that is read later is a real second owner |
| `cancelled_waits`, `cancelled_kinds` | a cancelled wait runs the cleanups with the bindings that it held and releases them after |
| `rewritten_before_wait` | a cleanup reads what its variable holds at the call that stops, not what the block replaced before it |
| `shared_way_out` | two ways out share a cleanup and only one of them made the local |
| `task_turns`, `task_names`, `task_errors`, `task_group`, `task_cancelled` | a task handle ends with the last of its names, on every way out |
| `task_handed_over`, `task_partly_handed_over`, `task_array` | a call that takes a handle, on all ways or on some, and an array with handles of its own |
| `argument_only_read`, `argument_place_changes` | an argument that is only read stays with the caller, whatever happens to the place it came from |
