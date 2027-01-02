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
| `new_game_template_boot` | The template compiles on this host, `slow_chunks.txt` is read, `Default.xbe` is found whatever its case, the guest runs and returns with exit code 0, and a function written in `recomp_manual.c` gets its argument and gives its answer in the registers the generated code uses. |
| `new_game_template_crash_write` | A guest that writes to an address nothing is mapped at ends in one crash report: guest address, guest return address and the function it was in. The exit code is not 0. |
| `new_game_template_crash_gpu`, `_crash_divide`, `_crash_host`, `_crash_esp` | One report, too, for an address in the graphics chip's range, a division by zero, an address outside guest memory, and a stack pointer gone wild. On an ARM processor a division by zero is no crash: the answer is 0, and the guest has to go on and return. |
| `new_game_template_crash_stack` | One, too, for a function that calls itself until the stack is full. Not when cross-compiled: wine leaves a full stack no room for a report. |
| `new_game_template_window`, `_window_crash_write`, `_window_crash_stack` | The same with `RECOMP_FB_WINDOW=1`. On Linux and macOS the guest then runs on a second thread, because the window belongs to the main one. |

On Windows the report takes the function's name from the `.pdb`, which Visual Studio makes and MinGW does not. Without
one it names the program and the offset in it, and the tests take either.
