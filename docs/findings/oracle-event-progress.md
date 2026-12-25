# TU2 career race and reward observations

These are passive observation points from the TU2 image and generated
function ranges, cross-checked against mounted rows. Addresses and field
offsets are hexadecimal. Database IDs and finishing places are decimal.
The probes in [oracle_trace.cpp](../../src/oracle_trace.cpp) were exercised
on four controller-driven recordings. See the progression check below.

## Match a race

Restrict DestinationEvents to Castelletto set 1, join Events.Id to
Races.EventId and Races.TrackId to Tracks.Id. Routes recur in other sets.

| Route | Event | Race | Role in this comparison |
| ---: | ---: | ---: | --- |
| 243 | 217 | 24 | Series |
| 2264 | 240 | 47 | Series |
| 4151 | 223 | 30 | Series |
| 4251 | 5 | 5 | Series |
| 8005 | 561 | 366 | Separate reward-car event |

82A9A360 (career load) passes the selected event via 825D5000 to 825D35E8.
825D2680 resolves the race from that event. The staging words 83446478,
8344647C and 83446480 hold event, race and bucket. Free roam also changes
the event word. Prefer the registered component and a live race interval.
825D36F0 calls 82757998 with parent mapping enabled. 82751160 uses the
car bucket's parent if nonzero. Campaign membership alone cannot predict
the result bucket.

## Read the samples

827432B0 and 8289AC98 follow the game object at 83422224 through +4 and
+74 to a registry. Its first word points to a table of four-byte slots
allocated by 8257A3D0 using the count at 83424B54. Require a readable
table, valid index, component vtable and registry backlink. Only consume
each object when its own status is `sampled`. Zero ID and place can occur
during initialization. Keep missing samples and disagreements visible.

| sim_tick field | Index word | Vtable | Backlink | Event / race | Place |
| --- | --- | --- | --- | --- | --- |
| career | 83446798 | 82049164 | +4 | +C / +8 | +26 byte |
| race_rewards | 8342A680 | 82020F5C | +C8 | +D0 / +D4 | +218 word |

- CCareerComponent registers at 8275B050. Slot 11 computes place.
  Slot 12 at 8275B648 checks +24 zero, +26 nonzero and profile access.
  827580B0 uses +8 for Career_RaceResults and +C with +14 for
  RoadTripEventProgress. It can preserve a better prior result. 827412C8
  can replace the IDs for a multistage event.
- RaceEventRewardsComponent registers at 825929C8. 82594558 and
  82595878 copy a result containing place +10, race +B8 and event +BC.
  824E7AA8 consumes place and event for road trip progression. Its normal
  championship path calls 824E75A0. 824E7368 maps championship +0, +4,
  +18, +1C and +20 to profile state, destination set, trophies required,
  trophies won and events finished. A finish alone does not prove a trophy.
- 82593D60 checks top three. 82757798 with a negative bucket checks prior
  sponsor completion by event alone. Following the deal test, 82593E20
  can set career +27. Treat `sponsor_deal_complete` as the raw byte.
  827580B0 writes the flag for an event and bucket when the byte equals 1.
- 824AA330 identifies race row fields under race_rewards +254. Row +2C,
  +24, +4C, +58 and +60 correspond to event, race, reward car, minimum
  finish and bucket. 82592AE8 tests positive car ID, an unclaimed event
  via 82591D10 and place within the threshold. 828DF2F8 can then call
  82591E58 to mark RewardCarAwarded by event. The sampled `car_reward`
  row is a condition only. Its presence does not establish a grant.

## Check persistence separately

Compare closed player database snapshots. 8252E410 and 8252DD28 write
set unlocks and event unlocks independently. 825916B8 handles career
results. Check both result tables, bucket-specific progress, reward flag
and garage ownership. In the examined later snapshot all four series
events recorded first place under bucket 8, with both flags zero. Event
561 had the reward flag and car 513 in the garage without a matching
Career_EventCarsClaimed row. These snapshots do not identify the exact
transition frame, prove full eligibility, or establish a matched live run.

For wheel attribution, `last_accept_qpc_ns` shares the lock and sample
interval with `last_slot`. Zero means no accepted test in that interval.
A positive timestamp may still have unresolved slot -1. Replay tile
changes to the hit timestamp, bounded by `probes_until_qpc_ns`. The
original tick timestamp precedes probe collection. Only the last accepted
hit per wheel is retained.

## Championship tally

The type-zero event filter at 824E8F24 is inside function 824E8ED8. In
destination set 1 it admits 217, 240, 223 and 5. It excludes 561. During
active state 1, 824E75A0 increments the in-memory finished counter before
checking place. Zero and places above three return before the normal
profile writer. A matching event without a previous trophy gains one.
A better podium changes an existing trophy without increasing the count.
The transition to state 2 requires at least the configured trophy count.

824E7368 saves the named championship fields in the Main section of the
profile. 824EA3C0 restores the event and type pairs by event identity.
Use the ten named slots and the mounted set, independent of array order.
The fields are separate from PlayerDatabase race results.

The isolated starting profile had existing first places for 5 and 240.
Four runs in play order 223, 5, 217 and 240 returned eighth in both
components, each with selected bucket 8. The final save had results for
all four in the race, event and per-bucket rows. The earlier firsts were
retained. The initial and four post-race bodies all held two trophies
of four, two stored events finished, state 1 and zero championships
completed. This does not identify the UI counter's data binding.
