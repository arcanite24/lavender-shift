# TU2 race trace evidence

One mounted disc + TU2 race capture, 8,300 simulation ticks. This measures
Lavender only. It does not establish Shift parity or championship coverage.

- Codegen fingerprint `fbf67595c4345019213f9ac3102f81dc`
- Executable SHA-256 `f8b01c4753d252ebf0ff0595c31745029d67bfa491d516240eb54553b64f3fb6`
- Trace SHA-256 `56e7215e0777cd73e2f4bf37411ddbb18bca5b965afd2cb8979eb0aafc6be612`

All 18 trace sites in [the analysis config](../../config/analysis/default.toml)
had generated calls with the expected register operands. See
[the trace reader](../../src/oracle_trace.cpp) for validation and sampling.
Addresses and offsets below are hexadecimal. Counts and trace IDs are decimal.
Join events by QPC. A vehicle ID lasts only while its car and dynamics stay
in consecutive vectors. Per-vehicle probes accumulate between samples.
Use the final cumulative `observed_entries` once per run.

## Wheel support and simulation

CCar +2D90 points to the dynamics interface, body +AD0. Dispatch at
82ED2A38 uses body +AC4 zero for full, otherwise +5068 nonzero for light
and zero for skip. The trace derives this label from sampled fields.
Wheel records start at body +1A30 with stride 410 and contact byte +320.
82EB8C50 counts primary wheel tests. At 82EB9038 the accepted face is
still in r24. The separate cached-face path at 82EB92D0 is uninstrumented.

Of 9,099 non-player samples labeled skip, 4,940 recorded primary tests
(20,712 tests, 5,877 accepts). No light samples appeared. A skip label
does not establish absence of wheel tests or exact dispatch timing.
The global counter recorded 236,660 tests. Vehicle vectors account for
235,560, leaving 1,100 unattributed.

Among race opponents 14–20 the first transition from any contact to none
was ID 18 at step 3,286. Both samples were full. Four tests accepted zero
faces. Contact returned at 3,291. Slot 6513 supported the rear wheels
before the gap and one on return. There is no hit attribution during the
gap and no evidence here for its cause.

## Collision residency

Body +170 points to the physics world, whose +28 points to the manager.
Manager +50/+54 give count and slot base. The mounted COL table starts
at byte 84 with 24-byte records. All 7,804 IDs equal their ordinal.
Slot +4 is tile ID, +8 grid key, +C file offset and +10 payload size.
Slot +0 holds a payload, +14 points to status with references +0 and
state +8. Require state 3 and a live payload. An accepted face must lie
on a 32-byte boundary within the relocated array at payload +C, count +4.

82EA3AB8 / 82EA3B38 enqueue acquire / release. 82EA23D8 probes before
the submit store. Commits use 82EA39A8 or 82EA1EE4 and evictions use
82EA3A78 or 82EA1E60. The optional synchronous initial load at 82EA1990
is outside these probes.

All 114 commits and 3 evictions matched COL ID, grid key and byte size,
expected state and replayed resident count. There were 111 distinct
committed slots. All 217,125 wheel samples with accepts reported a last
slot in the live set. Only the last slot per wheel is retained across
218,161 accepts. Manager +74 took values 0 and 411 on these events.
Its collision mask role is known. Event identity remains unverified.

## Progress and recovery

82535C10 advances the checkpoint cursor after the 82502478 crossing test.
CCar +2DE0 points to the tracker. Check its +10 backlink, +14/+18 array
bounds and 90 stride before reading +24 cursor, +2C cyclic byte or +30 wraps.
The observed count was six. All seven opponents moved from 0 to the
one-past-end sentinel 6 (40,167 samples at 6). Never index gate 6 or infer
a finish from it. Player 13 moved from 0 to 1. No wraps were observed.

CCar +3C20 points to CAICar, +4A4 there to the meta driver with backlink
+1C. CAICar +3D8 is an AI waypoint independent of the checkpoint cursor.
82D0AAD8 evaluates recovery. Five hooks distinguish waypoint, distance,
slow, inverted and fall writers of driver +170. The fall writer requires
height below the active bound and vertical velocity at or below the
negative speed threshold after eligibility checks. Active profile unknown.
82D1BA40 / 82D1D254 observe requests before setting CAICar +539.
82512184 observes the route placement call returning. Alternate +53A
placement is outside this counter. The capture recorded 37,207 recovery
checks and zero observed latch writes, requests or route placements.
Trigger timing and successful recovery remain unverified.

### TU2 setting and subsequent career measurements

The mounted `media/gametunablesettings.zip!airacing.xml` supplies the
reset parameters. In the generated TU2 image, 82CF1F60 passes the batch
at byte offset 8 to 82D02D20. The latter passes byte offset 152 to
82CFA9A0. Its reader 82CFA6F8 associates the string at 82146300
(`ResetIfFellThisLow`) with byte offset 52. The adjacent offset 56
is separate. 82CF9E28 copies the 60-byte block at batch offset 152
to 83488370. 82D0AAD8 reads offset 52 there after the eligibility
check and compares it with height before the fall writer at 82D0AEA0.
Offsets and sizes here are decimal. Code and data addresses are hex.

The three mounted profiles agree on a -50 m threshold, 3 m/s slow
speed and 25 s slow duration. This does not identify the active profile.
The four controller recordings covered 212,207 checked opponent ticks.
No sampled opponent position was below the bound on a checked tick.
The longest continuous checked interval below that speed was 0.8324 s.
No monitored branch writer, request or placement was recorded in these
race windows. The player latch after returning to free roam is outside
the opponent cohort. A tested primary ray can miss on a skip sample
whether or not the core tile is resident. At the Festival Circuit loss
comparison, a 474-tick gap ended in wheel contact without a placement.
