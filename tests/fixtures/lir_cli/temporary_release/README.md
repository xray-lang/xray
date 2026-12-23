# When temporaries and replaced values end

A temporary that can reach an identity, here a class object that keeps a channel alive, lives to the end of its full statement and no longer. A temporary that is plain storage goes right after its last use, so a write that follows finds the storage in one hand and copies nothing. The programs count live channels with `runtime.sharedBytes()` and storage with `runtime.liveBytes()`.

| Programs | What they cover |
|---|---|
| `temp_argument`, `temp_initializer`, `temp_discarded`, `temp_default_argument` | the end of the statement releases what it made |
| `temp_on_one_path`, `temp_in_arms` | what one arm of `?:`, `&&`, `\|\|` or `??` makes ends with that arm |
| `temp_failed_argument`, `temp_before_cancelled_wait` | an error or a cancellation in the middle of a statement releases what was made before |
| `temp_loop_body`, `temp_loop_source` | each turn releases its own temporaries, and the source of a loop lives as long as the loop |
| `temp_moved_argument` | a `move` parameter takes over the temporary, so the callee ends it and the caller does not |
| `temp_in_generator` | a `yield` keeps only what its statement still needs, and a consumer that leaves early ends that |
| `temp_in_constructor` | a constructor ends its temporaries too, in field initializers and next to an unreachable `catch` clause |
| `unreachable_clause_reads_early` | such a clause is still checked for fields that are not initialized yet |
| `temp_return` | the temporaries of a `return` expression end before the cleanups run |
| `replace_*`, `replaced_arrays`, `clear_nullable`, `sender_replaced*` | an assignment releases the old value as soon as the new one is in place |
| `ref_read_modify_write`, `ref_after_initializer`, `string_length_then_append`, `map_length_then_set`, `awaited_array` | reading, borrowing or receiving a value leaves no second owner behind, so the next write is in place |
| `snapshot_finished`, `snapshot_in_loop`, `swap_through_local`, `take_out_of_field`, `read_then_write` | a copy that is no longer read costs no copy of the storage |
