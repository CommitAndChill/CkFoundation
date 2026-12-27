# CkActorRelay

**Purpose:** Actor relay channels — a named communication channel on an `AActor` that entities can broadcast to, and other actors/entities can listen on. Used by `CkAudio`, `CkVfx`, `CkCue` to route events to the actor-side without a direct actor reference.

**Depends on:** `CkCore`, `CkEcs`, `CkEcsExt`, `CkLabel`, `CkLog`, `CkSettings`.
**Used by:** `CkAudio`, `CkCue`, `CkObjective`, `CkVfx`.

---

## Key API

- `UCk_Utils_ActorRelay_UE::Acquire_Channel(InActorHandle, ChannelTag)` — get/create a channel.
- `Broadcast(ChannelHandle, Payload)` — fire to all listeners.
- `Bind / Unbind` — listen to channel events.

---

## Pattern

Audio/VFX modules acquire a relay channel on the owning actor; the cue system broadcasts events through the channel so actor-side Blueprint logic can react.

---

## Channel pools (`UCk_ActorRelay_Group_Subsystem_Base_UE`)

- **Spawning is deferred to `OnWorldBeginPlay`.** Spawning replicated actors before
  `UWorld::HasBegunPlay()` makes UE classify them as level-startup actors (`bNetStartup=true`), so Iris
  serializes them to clients by *path* reference instead of by class; the client cannot resolve a path
  for a dynamically spawned actor and fires "Could not find static actor" / "Failed to instantiate
  Handle" in `UObjectReplicationBridge`. A subsystem created mid-game (seamless travel) never receives
  `OnWorldBeginPlay`, so `Initialize` spawns immediately when the world has already begun play.
- **A player's pool is keyed by its PlayerState and built by a reconcile, not only by events.** A player is
  eligible once it has a PlayerState AND `HasClientLoadedCurrentWorld()`. Begin-play, `PostLoadMapWithWorld` and
  PostLogin build pools promptly. A client carried through seamless travel gets a NEW controller and PlayerState
  after begin-play, when its `ServerNotifyLoadedWorld` arrives, and no engine event announces that
  (`HandleSeamlessTravelPlayer`; no PostLogin). `UCk_ActorRelay_Subsystem_UE` therefore runs a server-only
  wall-clock reconcile (every 0.1 s) that builds the missing pools and prunes pools whose PlayerState is gone
  (destroying their channels under `DestroyChannels`; `KeepAlive` keeps them for what they lifetime-own).
  This is not polling for replication: it checks the server's own pools against the controllers in its world. A
  travelling client reads not-loaded until its `ServerNotifyLoadedWorld`, the same criterion `PostSeamlessTravel`
  uses to swap early, so its old controller never gets a pool. On a client, a pending `ForPlayer` acquire whose PlayerState dies stops listening and
  logs the drop.
- **A channel's size is the number of replicated objects registered on its actor.** The actor and every one of them is
  one Iris root object: past 524,288 bytes a joining client is dropped (BusterBlock #3405; one channel went over between
  2,973 and 4,060 objects). `ACk_ActorRelay_UE::Get_ReplicatedObjectCount()` is that number, kept through
  `ICk_ReplicatedObjectHost_Interface` (CkEcs) at the two sites that touch the engine's list, which is private. Host
  only; a client reads 0. An entity's objects stay on the channel it was created under when its lifetime owner changes,
  and `Get_NumOfReplicationDriversIncludingDependents` is not a substitute: it stops at an entity without a driver.
- **Two limits per channel, both off by default.** `Get_MaxEntitiesPerChannel()` caps direct lifetime dependents: a full
  pool leaves the acquire pending, unless `Get_AllowsOverflowWhenPoolIsFull()`, which resolves it to the channel with
  the fewest entities and warns once. `Get_MaxReplicatedObjectsPerChannel()` is a target size, never a refusal: when
  every ready channel is over it the acquire resolves to the lightest one. Generic uses the second (project setting,
  256). It is checked when a channel is acquired, so it cannot see what an entity already on a channel gains later, nor
  acquires that resolve in one frame before any of their objects is registered.
- **A crowded channel warns, in every group.** Crossing the project setting `_ReplicatedObjectWarningThreshold` (2,000)
  logs one Warning naming the channel; it re-arms below 80% of the threshold.
- **Growth is limit-driven and one-at-a-time.** `DoMaybeGrowPool` adds a channel only when every
  existing channel is both ECS-ready and at one of the two limits, and the pool is under
  `Get_ChannelCount()`. `Request_EnsureServerChannels` is the exception: the snapshot loader knows its load up front and
  spawns what it needs at once. For everything else, waiting on the not-yet-ready channel is deliberate: bursting several channels
  at once re-creates the Iris first-packet pressure the lazy-spawn design exists to avoid. The new
  channel replicates, becomes ready, and broadcasts `ChannelReadyChanged`, which re-drives pending
  acquires through the normal retry path.
- **Waiting acquires resolve in the order they were made**, per lane (kind + PlayerState). `Promise_OnAcquired` queues
  what it cannot resolve on the group; `DoBroadcastChannelReadyChanged` drains the queue front to back. Once a lane's
  first waiter cannot resolve, the rest of that lane waits too, and other lanes carry on. A channel resolves up to one
  ready poll (0.1 s) before it announces itself, so a new acquire drains the queue first and never overtakes: older
  callbacks can therefore run inside someone else's `Promise_OnAcquired` call. An acquire made from a callback keeps its
  parent's place, and a broadcast made from one asks for another pass instead of recursing. `Deinitialize` drops what
  still waits and logs the count; `Get_PendingAcquireCount()` reads it. It was a native multicast until 2026-12-24,
  which Unreal broadcasts last-bound first, so waiting commands reached the host in reverse. Rows:
  `Ck.ActorRelay.Net.PendingAcquireOrder.*`.
- **`Try_ResolvePending` is the sync-or-null escape hatch.** The Promise/Pending async subscription is
  the wrong fit for consumers that already drive a retry loop (an ECS processor re-evaluating every
  tick); CkStateMachine's owning-client push path uses it. Internal callers use `DoTryResolve` directly.
- **Two read hooks for groups that pick their own channel.** `Get_PreferredWarmChannelCount()` (virtual, default: the
  project setting) is clamped to `[1, Get_ChannelCount()]`; `Get_ServerChannels` lists the ECS-ready server channels read-only.
- **Every channel entity carries a `FFragment_SaveKey` derived from its group tag.** A save's channel row then
  classifies `EngineOwned` (capture rule 2) and rendezvouses onto the fresh world's channel for the same group, so
  the entities the channel lifetime-owns keep a resolvable owner across a load. The key is per GROUP, not per
  channel — N pooled channels share it and N saved rows map to one fresh channel, because nothing per-instance is
  stable across runs. The entities those rows hosted do not follow them onto it: channels within a group are
  interchangeable, so for a server-owned group the loader spreads them over the live channels
  (`CkSnapshot/Claude.md`, "saved dependents of a relay group"); a player-owned group's all go to the mapped channel. Relay
  stamping uses the explicit shared-rendezvous policy; ordinary SaveKeys remain unique and collision-diagnosed.
- **`OnPostLoadMapWithWorld` must filter on `InWorld == GetWorld()`.** The delegate is process-global,
  so under multi-PIE it fires for other PIE worlds; reacting to a foreign world wipes this world's
  player pools and spawns channels owned by the foreign world's PlayerStates.

---

## Anti-patterns

**Broadcast/Bind event channels are for events only.** Don't use the Broadcast/Bind channel
mechanism for high-frequency data (e.g., per-frame positions) — relay events are for events. Use
fragment state for continuous data.

**Relay ACTORS as per-player RPC endpoints are a separate mechanism**, and paced, budgeted data
streams over them ARE permitted doctrine (adjudicated 2026-08-02,
`docs/reviews/2026-08-02-CkVoiceChat-CTO-review.md` § ADR-4). Replicated fragment state is the
wrong prescription for a lossy time-sensitive stream — it rides reliable, delta-serialized
container replication, and retransmitting stale data (e.g. audio) is strictly worse than dropping
it. A stream over relay actors is permitted **iff ALL of**:

- (a) the reliability class is chosen from payload semantics — Reliable for stateful must-apply
  payloads (CkRenderTarget's pixels: reliable ⇒ ordered ⇒ no resend/reorder logic), Unreliable for
  disposable time-sensitive payloads that tolerate silent loss end-to-end (voice: Opus PLC);
- (b) RPC bodies enqueue-only — never apply inline;
- (c) sender identity is stamped server-side from the channel owner — clients are not trusted to
  self-identify;
- (d) a per-connection byte budget is drained by a pacing processor;
- (e) the payload is bounded well under the bunch ceiling (needing chunking ⇒ needing reliability
  ⇒ re-justify the reliability class);
- (f) stats counters exist from day one;
- (g) the drop policy is explicit and stated.

Adopters: `CkRenderTarget` (reliable pixel streams), `CkVoiceChat` (unreliable voice streams).

---

## See also

- `CkAudio/Claude.md`, `CkVfx/Claude.md`, `CkCue/Claude.md`.
