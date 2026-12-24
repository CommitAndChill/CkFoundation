# CkCue

**Purpose:** Cue system base — the framework that `CkAudio`, `CkVfx`, and `CkObjective` are built on. A Cue entity coordinates actors and ECS entities for a gameplay event (e.g., 'play this audio AND this VFX at this location together'). Uses `CkActorRelay` to bridge actor-side events.

**Depends on:** `CkActorRelay`, `CkCore`, `CkEcs`, `CkEcsExt`, `CkLabel`, `CkLog`, `CkProvider`, `CkRecord`, `CkSettings`, `CkTimer`.
**Used by:** `CkAudio`, `CkVfx`, `CkObjective`, `CkAudioEditor`, `CkVfxEditor`, `CkObjectiveEditor`.

---

## Key API

- No `_Utils.h` at top level. Each cue type (audio, VFX) extends the cue pattern via its own Utils.
- Base cue provides the Record + ActorRelay infrastructure that sub-systems build on.

---

## Pattern

A Cue entity coordinates timing, actor channels, and signal propagation for a compound gameplay event. Sub-modules (Audio, VFX) create their entity types as entries in the Cue's Record.

---

## Anti-patterns

Don't reach into cue internals from feature modules — use the Audio/VFX/Objective sub-module Utils.

---

## Order

A cue class that needs its cues to begin in arrival order sets `_OrderingPolicy` on its class defaults (an entity-script
policy, `CkEcs/Claude.md` § EntityScript, Ordered spawns). The order is the order the cues reached this machine.
On a client, a cue that arrives before its owner's replica is built waits for it
(`FFragment_Cue_PendingOwnerConstruction`, `CkCue_Processor.h`) and runs after a later cue aimed at an owner that is
already built.

**Cues sent before a relay exists** wait in one queue per executor (`_PendingCues`), whichever request function sent
them, and are replayed in that order once a channel registers. While the queue is not empty every later cue joins it,
relay or not, so none overtakes. On a client `Request_ExecuteCue_AsOwningPlayer` uses the queue too, so it is covered by
the 10 s "no channel" ensure. An owned cue whose owner died while it waited is dropped with a log line. After the replay
a client's cues wait in the relay group's own queue until its PlayerState's channel is up (`CkActorRelay/Claude.md`,
"Waiting acquires"). Row: `Ck.Cue.Net.ClientCueOrderBeforeRelay`.

---

## Transport

A host-multicast cue (`ServerAndAllClients`, `ServerAndOtherClients`, `OtherClientsOnly`, fired on the host or relayed
there for a client) travels on its owner's replication driver: `FCk_Cue_RelayMessage` inside
`UCk_Fragment_EntityReplicationDriver_Rep::Multicast_RelayToEntity[_Reliable]` (`ck::entity_relay`, CkEcs). An RPC on
an object cannot run on a client before that object exists there, so a cue fired in its owner's first replicated
frame reaches the client after the owner's driver and waits for construction as Order (above) describes. On the
shared cue relay the same cue could arrive first, find no owner and be skipped.

- The cue relay (`ACk_CueRelay_UE::Multicast_ExecuteCue*`) still carries a cue whose owner has no replication driver
  (a non-replicated owner, a transient cue's channel entity without one), every cue when the net driver is not Iris,
  and every cue with `ck.Cue.SendOnOwnerDriver 0` (the rollback switch).
- An owner whose driver exists but is not registered with the replication system yet logs a Warning and uses the
  relay. No case is known; the Warning is how one would be found.
- A cue reaches only the clients that have its owner in scope. It waits with its owner: while the owner's root cannot
  be sent (a subobject waiting on its creation acknowledgement), the cue is queued on the driver, at most 10
  unreliable (oldest dropped) and 4096 reliable.
- Never give these RPCs an out-of-band send policy: Iris drops an out-of-band RPC whose target is pending creation.
- The driver class gained two replicated functions, so a client on an older CkFoundation mismatches on that class.
- Cues to different owners are ordered per owner only.

---

## See also

- `CkAudio/Claude.md`, `CkVfx/Claude.md`, `CkObjective/Claude.md`, `CkActorRelay/Claude.md`.
