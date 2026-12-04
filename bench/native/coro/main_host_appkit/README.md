# AppKit latency fixture

The fixture runs one source through a register VM driver and generated C on the
same macOS desktop host. It waits for each ordinary background task to finish,
wakes the main task, and updates a visible AppKit text field in the application
event loop. Each sample records publication of the terminal task state on the
scheduler and AppKit reading back the new value. The default idle mode spaces
background work by 12 ms, requests normal window repaint, and records the
first draw for any update that the view paints before the next value arrives.
The report keeps the draw sample count because AppKit may coalesce repaints.

The separate `--mode bitmap` diagnostic spaces background work by 3 ms and
asks AppKit to draw every update into a bitmap. Neither drawing observation
measures when the display compositor presents the result.

Run in an active graphical macOS session with Ninja and Apple Clang.

```sh
cmake --preset default -DXR_SCHEDULER_TRACE=ON -DXR_APPKIT_BENCHMARK=ON
cmake --build build --target lir_vm_appkit lir_c_run xray
python3 -B bench/native/coro/main_host_appkit/measure.py \
    --build build --out /path/to/new/appkit-receipt
```

For a functional check, add `--samples 4 --pairs 1`. The measuring command first
drops a warm-up pair, then alternates native and VM, validates the sample count
and the thread at each endpoint, and saves the raw observations. The receipt
includes the first update in each process and in the pooled percentile. The ordinary
scheduler trace mode remains available as `XRAY_SCHEDULER_TRACE=1`.
