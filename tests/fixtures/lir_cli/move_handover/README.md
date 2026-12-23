# Handing a value over

Each program gives a value it already owns to a `move` parameter, a task or a channel. The names give the kind of binding, `var` or `const`, and the type.

The expected output follows from the language rules: the callee owns the value, a value moved on one path is still released on the other, and a channel closes when its last sender is gone.

The `_releases` programs give away an object that holds the only sender of a channel. The channel tells when the callee releases that object. In `channel_message_releases` the sender itself is the message.

The `function_value` and `interface` programs reach the callee through a value: its type, or the interface, says that the argument is handed over. `moved_callback` hands over the function itself.

The `task_` programs give values to tasks. `task_holds_parameters` waits in a task after the last use of a parameter: what the parameter names stays until the task ends. The live bytes that these programs print count texts of one size.

`class_reference_written` writes the class binding of a caller, with an object that the function gives away or shares. `name_of_moved_value` reads a constant that a move or `reduce` filled after another variable was made from it.

Two programs are controls that move nothing. `ref_class_array` lends an Array of objects for writing. `sender_shared_with_task` keeps a sender in the parent task and shares it with the child.
