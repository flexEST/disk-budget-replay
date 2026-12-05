# Disk Budget Replay

Replay a build's disk allocations against a storage budget **without allocating or deleting the files**. See the first step that runs out of space, distinguish that from the worst point in the build, and compare a larger runner with evicting known caches before a specific step.

The included trace needs **8 GiB** with the baseline cache retained. A 6 GiB runner would exceed its budget during packaging. Evicting the download cache just before packaging holds the modeled peak to **6 GiB**. Doing that before extraction is unsafe: the trace records extraction still using that cache.

## Build and run

Requires a C++17 compiler and Make; the test suite additionally uses Python 3. No libraries, network access, or credentials.

```sh
make
./disk-replay --capacity 6GiB --initial-used 1GiB \
  --try-capacity 8GiB --cleanup-before package examples/build.tsv
make test
```

Add `--json` for one array with the baseline and requested alternatives. Pass `--fail-on-over` to return 1 if the **baseline** goes over, even if an alternative fits. Valid reports otherwise return 0. Invalid traces or options return 2 and print no report. Supply `-` instead of the filename to read a trace from stdin. The executable does not write files, run builds, access caches, or invoke cleanup commands.

## Trace format

The input is tab-separated with six columns and no header (lines starting with `#` and empty lines are ignored):

| Column | Meaning |
| --- | --- |
| `time_ms` | Nonnegative integer relative timestamp; equal timestamps are replayed in file order |
| `step` | Step label such as `package` |
| `op` | `alloc`, `free`, or `use` |
| `id` | Named allocation. Reuse is allowed after an explicit `free` |
| `bytes` | Unsigned integer bytes or exact `KiB` / `MiB` / `GiB`, for `alloc` only |
| `policy` | `keep` (not evictable) or `cache` (eligible for modeled eviction), for `alloc` only |

Use two trailing tabs on `free` and `use` rows. Step labels and IDs accept letters, numbers, hyphens, underscores, periods, slashes, and colons. These are labels, not paths the simulator opens. Integer sizes with binary units are also accepted in CLI budget options.

`--initial-used` models other existing data, which cannot be evicted. The proposed cleanup happens just before the **first** event with the named step; it evicts all currently live `cache` allocations. A subsequent `free` for an already evicted cache is a no-op. A subsequent `use` marks that option invalid; the simulator does not assume it can regenerate evicted data.

This is arithmetic over a trace, not instrumentation. Record enough events to capture short-lived peaks and annotate dependencies with `use` events. Hardlinks, compression, reserved filesystem blocks, resize behavior (model via explicit operations), and unrecorded subprocess writes are outside this model. Events continue after the first over-budget point to reveal the required peak; those subsequent events are counterfactual on the smaller runner.

MIT licensed.
