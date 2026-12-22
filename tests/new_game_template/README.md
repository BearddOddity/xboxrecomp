# The new-game template, built and run

Every new game starts as a copy of `templates/new-game`. This builds that copy,
with its own `CMakeLists.txt` and `main.c`, around a guest of a few lines and
runs it. No game files: the disc is the synthetic XBE from `tools/conformance`.
Windows, Linux and macOS.

```
cmake -S tests/new_game_template -B build/new-game-template
cmake --build build/new-game-template --config Release
ctest --test-dir build/new-game-template -C Release --output-on-failure
```

| Test | What it pins down |
|---|---|
| `new_game_template_boot` | The template compiles on this host, `slow_chunks.txt` is read, `Default.xbe` is found whatever its case, and the guest runs and returns with exit code 0. |
| `new_game_template_crash` | A guest that writes to an address nothing is mapped at ends in the crash report: guest address, guest return address and, on Linux and macOS, the guest function by name (on Windows that needs a `.pdb`, which a Release build does not make). The exit code is not 0. |
| `new_game_template_window`, `_window_crash` | The same with `RECOMP_FB_WINDOW=1`. On Linux and macOS the guest then runs on a second thread, because the window belongs to the main one. |
