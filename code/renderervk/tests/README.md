# Vulkan lifecycle tests

These Linux CPU tests are separate from the renderer target. They compile the renderer functions with fake Vulkan entry points and discard unrelated sections at link time. They need Vulkan headers, SDL3, GCC, a configured CMake build, and at least two logical cores. They never load a Vulkan driver.

Run from the source root. Set `SDL3_DIR` to the SDL3 installation's `lib/cmake/SDL3` directory.

```sh
bash code/renderervk/tests/run.sh build
SANITIZERS=thread bash code/renderervk/tests/run.sh build
```

The first run uses AddressSanitizer and UndefinedBehaviorSanitizer. Each executable has a ten-second deadline.

* `lifetime.c` checks replacement pressure, slot generations, deadline expiry, retry, loss, held-image releases, the compute timeline and repeated shutdown preparation.
* `reject.c` distinguishes a reset or submit failure from a presentation failure after successful submission.
* `worker.c` checks that a real SDL render thread reports a failure on the main thread and remains joinable.
* `terrain.c` recycles mutable slots before a pthread reads the snapshot and fills every overflow page twice.
* `framelog.c` holds a swap past the next BeginFrame on a real SDL worker. It checks distinct per-frame statistics, late GPU and submit callbacks, ring and serial wrap and fresh synchronous and threaded runs.
