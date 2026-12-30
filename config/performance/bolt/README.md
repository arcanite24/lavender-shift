# Linux BOLT Code-Layout Profiles (FH2 TU2)

`cmake/rexglue.cmake` supports post-link code layout optimization with `llvm-bolt`
on Linux x86-64 builds (`-DLAVENDER_SHIFT_BOLT=ON`).

## Expected YAML Profiles

When `LAVENDER_SHIFT_BOLT=ON` is configured with a source-built ShiftGlue SDK
(`REXSDK_DIR`), CMake runs `llvm-bolt` with:

```text
-reorder-blocks=ext-tsp -reorder-functions=cdsort -split-functions -split-all-cold -infer-stale-profile
```

and expects YAML profiles in this directory:

- `rexruntime.yaml` — profile for `librexruntime.so`
- `rexgpu-fh1.yaml` — profile for `librexgpu-fh1.so`
- `lavender_shift-tu2.yaml` — optional profile for the `lavender_shift` FH2 TU2 executable

See `lavender_shift-tu2.yaml.template` for the BOLT v1 YAML schema (`perf2bolt --yaml`).

## Collecting a Profile on Linux

1. Configure and build with relocations preserved (`--emit-relocs`):

   ```sh
   cmake --preset linux-amd64-release -DLAVENDER_SHIFT_EMIT_RELOCS=ON
   cmake --build out/build/linux-amd64-release --target lavender_shift
   ```

2. Record branch/cycle samples while running a representative scripted driving
   route (for example `config/render-tests/functional/long_drive.fh2test` or
   `config/render-tests/functional/hitch_drive.fh2test`):

   ```sh
   perf record -e cycles:u -j any,u -o perf.data -- \
     python3 tools/run-fh2-render-test.py \
       --script config/render-tests/functional/long_drive.fh2test \
       --state-root <pinned-seed>
   ```

3. Convert `perf.data` to YAML profiles for each binary:

   ```sh
   perf2bolt out/build/linux-amd64-release/lavender_shift \
     -p perf.data -w config/performance/bolt/lavender_shift-tu2.yaml
   perf2bolt out/build/linux-amd64-release/librexruntime.so \
     -p perf.data -w config/performance/bolt/rexruntime.yaml
   perf2bolt out/build/linux-amd64-release/librexgpu-fh1.so \
     -p perf.data -w config/performance/bolt/rexgpu-fh1.yaml
   ```

4. Rebuild with `-DLAVENDER_SHIFT_BOLT=ON` and verify with a clean A/B drive run.

> Do not check in profiles generated from another title (such as FH1) or hand-crafted
> weights; always collect profiles directly from FH2 TU2 (`0.0.2.12`) binaries.
