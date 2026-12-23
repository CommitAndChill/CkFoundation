# CkEcs

**Purpose:** The Entity-Component-System core. Owns entities, fragments (components), processors (systems), the registry (world), signals, EntityScript lifecycle, context ownership, scheduling, replication, and the handle system.

**Depends on:** `CkCore`, `CkLog`, `CkMemory`, `CkProfile`, `CkSettings`, `CkThirdParty` (EnTT).
**Used by:** Every gameplay module.

---

## Terminology mapping

| CkFoundation | Classic ECS | Notes |
|---|---|---|
| Entity / `FCk_Entity` | Entity | Raw ID from EnTT; avoid holding raw entities — use handles |
| Fragment | Component | Data-only struct on an entity |
| Processor | System | Iterates entities with a fragment set; game logic lives here |
| Handle / `FCk_Handle` | Entity reference | High-level, validated entity reference |
| Registry / `FCk_Registry` | World | All entities + fragments |
| EntityScript | Actor-like scripting | `UObject`-derived; each entity can have a C++/Blueprint/AS script |

---

## Module layout

```
CkEcs/Public/CkEcs/
├── Handle/          – FCk_Handle, FCk_Handle_TypeSafe, FCk_Handle_ReadOnly
├── Entity/          – FCk_Entity raw type, entity utilities
├── Processor/       – TProcessorBase, TProcessor, parallel processors, deferred commands
├── Registry/        – FCk_Registry, registry utilities
├── Signal/          – signal macros + runtime system
├── EntityLifetime/  – create/destroy entity utilities
├── EntityScript/    – UCk_EntityScript_UE base + processor + utils
├── ContextReceiver/ – retained UObject context injection and explicit rebuild refresh
├── ContextOwner/    – entity context-ownership chain
├── EntityBridge/    – Ck Entity Bridge: the one Actor <-> entity link (component, fragment, utils)
├── DeferredEntity/  – deferred entity creation
├── Fragments/       – shared built-in fragment types
├── Net/             – replication fragments, Iris driver, net mode policy
├── Persistence/     – save/load handler registry + hydration dispatch (Net → Persistence only)
├── World/           – ck::FEcsWorld (RAII private registry + slot)
├── Archetype/       – named feature amalgamations, typed archetypes, DebugFeatureFlags
├── Scheduler/       – processor ordering, debug data
├── Request/         – request struct base types
├── Concepts/        – ECS-specific C++20 concepts
├── Delegates/       – shared delegate declarations
└── Settings/        – ECS-level settings
```

---

## Handles

The handle system is the primary interface to entities. Never hold `FCk_Entity` directly in game code.

```
FCk_Handle           – generic handle, usable anywhere. Validates by checking the registry.
FCk_Handle_TypeSafe  – base for all feature-specific handles (FCk_Handle_AudioTrack, etc.).
FCk_Handle_ReadOnly  – non-mutating read access, used when a system should not drive state.
```

**Type-safe handles** (e.g. `FCk_Handle_AudioTrack`) must be declared in `_Fragment_Data.h`, never `_Fragment.h`. They inherit `FCk_Handle_TypeSafe`. This separation lets UHT process them without pulling in fragment implementation details.

```cpp
// _Fragment_Data.h
USTRUCT(BlueprintType)
struct MYMODULE_API FCk_Handle_MyFeature : public FCk_Handle_TypeSafe
{
    GENERATED_BODY()
    CK_GENERATED_BODY(FCk_Handle_MyFeature);
};
```

Casting:

```cpp
auto TypedHandle = ck::StaticCast<FCk_Handle_MyFeature>(GenericHandle);
```

Validity: always `ck::IsValid(Handle)`, never raw null checks.

### Handle internals

- **`_Entity` / `_RegistryHandle` are `Transient` on purpose.** Both are runtime, session-specific values, meaningless across a save/load. CkSnapshot is the only system that persists a handle, and it does so by REMAPPING the entity id through `FSnapshotContext::Snapshot_Handle` (entt continuous-loader) — never by serializing the fields. `Transient` keeps them out of the whole-fragment data pass (which is NOT SaveGame-gated, see `CkSnapshot_Archive_Writer.h`), so a handle inside a dynamic fragment round-trips through the remap path instead of being double-serialized. Runtime copy/duplication (non-persistent archives) and replication (`FCk_HandleNetSerializer`) are separate, unaffected paths. `_RegistryHandle` replaced `TOptional<FCk_Registry>` and is re-homed onto the live registry by `Snapshot_Handle` on load.
- **`FCk_HandleNetSerializer` reports its object reference to Iris (`bHasCustomNetReference` + `CollectNetReferences`).** A handle in replicated state whose replication driver has not reached the client yet is left alone by `Dequantize`; Iris dequantizes that member again when the object arrives and the owner's rep-notify fires a second time. Without the trait the handle stayed empty until the server's next push. RPC params get no retry: an unresolved handle arrives empty.
- **`GetTypeHash(FCk_Handle)` must never key on validity.** The hash mirrors `operator==` exactly: a tombstone entity compares equal regardless of registry so it hashes without one; every other handle hashes entity + registry-slot fields (pure data, no resolution, safe on stale handles). Keying on validity made a live handle stored in a `TSet`/`TMap` change hash when its entity died — find/remove then missed the bucket and the container silently stranded the stale entry.
- **Transient-entity resolution.** `Get_IsTransientEntity` / `Get_TransientEntity` resolve through the `FCk_Registry` view, which reads its transient entity from the registry's ctx. The comparison is therefore registry-defined and works for any handle bound to a registry — no subsystem hop, no World-fragment dependency, no Initialize→OnWorldBeginPlay race window.
- **Handle remapping on save/load** — `snapshot::RemapHandles` was lifted verbatim from `ck_dynamic_snapshot::RemapHandles` so the dynamic-fragment serialize path and the save capture share one incident-hardened walker. Handle detection must be `IsChildOf`, NEVER exact struct equality: AngelScript-dynamic handles reflect as `FCk_Handle::StaticStruct()` but C++-native typesafe handles reflect as their own `UScriptStruct`, so equality silently skips every native typed handle (nothing written on save, restored as tombstones). `static_assert(sizeof(FCk_Handle_TypeSafe) == sizeof(FCk_Handle))` in `CkHandle_TypeSafe.h` is what makes base-pointer remapping complete. Container element counts/order are materialized by the preceding data pass before the walk runs on load.
- **`FSnapshotContext` layering.** `FCk_Handle::Get_Entity()` returns `FCk_Entity` (the wrapper around `entt::entity`) and `FCk_Entity::Get_ID()` exposes the raw id; `Snapshot_Handle` bridges those layers so call sites use `FCk_Handle`-family handles naturally. `ck::SnapshotRegistryType` aliases `ck::registry_table::EnttRegistryType` (same type as `entt::registry` today) so a future entity-id-type swap carries every snapshot template with it.
- **Lifetime-tag debug cache resets on remove.** `FEntity_FragmentMapper::Add_FragmentInfo` seeds `_LifetimeTag`/`_LifetimeTagName` when a lifetime tag is added; `Remove_FragmentInfo` resets both to the neutral "Valid" state when one goes away. Before that reset existed, the handle debugger kept reporting the tag the entity was born with ("JustCreated") forever — hours of false-positive chasing.

### AngelScript handle registration traps

- **Never pass a `TCHAR_TO_ANSI()` temporary to `FAngelscriptBinds::ExistingClass`.** `FBindString` stores the `const ANSICHAR*` by raw pointer, so the temporary dangles at end of statement while the binder is still used later in the loop. The freed slot is then reused by the `TCHAR_TO_ANSI()` of a method declaration, so the binder's object-type name reads back as the declaration string, corrupting `RegisterObjectMethod`'s object-type argument (`asINVALID_TYPE` → the engine's `configFailed` flag latches → every subsequent AS registration fails). Only bites packaged builds, where freed-slot reuse is deterministic. Pass the `FString` so the binder owns a copy.
- **Dynamic AS handle value-classes stash `FCk_Handle::StaticStruct()`** via `SetTypeUserData`. `FAngelscriptManager::GetUnrealStructFromAngelscriptTypeId` returns whatever is in `asITypeInfo::plainUserData`; without the stash it returns null for dynamic handles and the engine fork throws "Not a valid USTRUCT" on `FInstancedStruct::Make`, `FAngelscriptAnyStructParameter`, the struct printer, etc. `FCk_Handle` is the right target because every dynamic handle is binary-identical to it (the ValueClass is even sized `sizeof(FCk_Handle)`); boxed payloads round-trip by extracting an `FCk_Handle` and re-applying `.As_<TypeName>()`. Synthesizing a unique `UScriptStruct` per dynamic type would add UASStruct / class-generator coupling and per-type GC bookkeeping for no semantic gain.

---

## Processors

Processors are the only place game logic should live. They own the `ForEachEntity` loop over a fragment set.

```cpp
// Header — FFragment_MyFeature is the primary state fragment; FFragment_MyFeature_Params is the
// retained immutable config residue (present only when the feature earned one — root CLAUDE.md
// § Spec unpacking):
class FProcessor_MyFeature_DoThing
    : public ck::TProcessor<FProcessor_MyFeature_DoThing,
                            FFragment_MyFeature_Params,     // required fragment
                            FFragment_MyFeature>            // required fragment
{
public:
    using Super = ck::TProcessor<FProcessor_MyFeature_DoThing,
                                 FFragment_MyFeature_Params,
                                 FFragment_MyFeature>;
    using Super::Super;

    auto ForEachEntity(
        const FCk_Handle& InHandle,
        const FFragment_MyFeature_Params& InParams,
        FFragment_MyFeature& InMyFeature) -> void;
};

// Implementation
auto
    FProcessor_MyFeature_DoThing::
    ForEachEntity(
        const FCk_Handle& InHandle,
        const FFragment_MyFeature_Params& InParams,
        FFragment_MyFeature& InMyFeature)
    -> void
{
    // main logic
}
```

Key `TProcessorBase` API (all processors inherit):

- `Tick(InDeltaT)` — advance the processor one tick.
- `Pump()` — tick with zero DeltaT (process deferred requests without advancing time).
- `_TransientEntity` — a scratch entity the processor owns; use for deferred commands.

### Processor views are built in one place

Every generated `DoTick` — `ck::TProcessor`, `ck_exp::TProcessor` (both variants), `TParallelProcessor` — builds its view through `TProcessorBase::MakeProcessorView<...>()`, which appends `TExclude<ck::FTag_Hydration_Quarantine>` the same way `RuntimeVariantFragments` appends the editor-only exclusion. So a processor cannot observe an entity whose restored state a load has not finished writing, and a new processor base or tick variant cannot silently opt out — there is one expression to change, not a rule to remember.

A processor that must keep seeing those entities declares `static constexpr auto HydrationQuarantinePolicy = ECk_ProcessorHydrationQuarantine::Exempt;`. That is the load kernel itself (the `RunsDuringLoad` set, which cannot finish the rebuild or drain the payload queue without seeing its subjects) plus observe-only passes. The exclusion is a view filter, not a memory barrier: a processor that reaches an entity some OTHER way — by id, or through a stored handle — is not covered by it, which is why the two CkJolt id-resolution paths and the script-query join carry the check explicitly.

### Fixed tick rate (compile-time trait)

A processor with a per-type fixed cadence declares ONE line; the base derives everything else
(throttle, every-tick fast path, catch-up, registration — all unchanged):

```cpp
class FProcessor_X : public ck::TProcessor<FProcessor_X, /* fragments */>
{
public:
    static constexpr FCk_Time TickRate = ck::time::Hz(4);      // or ck::time::Seconds(0.25)
};
```

- Declaring nothing = every tick (the default; byte-identical to before the trait existed).
- `ck::time::Hz` / `ck::time::Seconds` (`CkCore/Time/CkTime.h`) are consteval `FCk_Time` factories.
  Misuse is a compile error: a zero/negative rate is rejected by the consteval factory; a raw number or any
  non-`FCk_Time` type, and non-static/non-constexpr spellings, fail static_asserts in `Get_TickRate`.
- Cadence is fully compile-time — there is no runtime `Set_TickRate` / `Set_TickPhaseOffset`.
- Optional: `static constexpr auto TickCatchUpPolicy = ECk_ProcessorTickCatchUp::SampleLatestOnly;`
  fires DoTick once with summed elapsed intervals after a hitch instead of replaying per interval
  (default `ReplayMissedTicks` = fixed-timestep replay, the original behavior).
- Optional: `static constexpr int32 MaxReplayedTicks = N;` bounds how many DoTick calls ONE Tick may
  replay under `ReplayMissedTicks`. Whole intervals past the bound are drained WITHOUT ticking —
  dropped, not carried into the next frame — so a hitch cannot hand a consumer an unbounded burst.
  Declaring nothing keeps the unbounded replay every processor had before the trait, so it changes
  no existing processor; a non-positive or non-`int32` value is a compile error. A clamped Tick logs
  once at `Log` (deliberately not `Warning` — clamping is the designed response to a hitch, and the
  AutoTest runner escalates warnings to failures). Orthogonal to `SampleLatestOnly`, which already
  collapses the backlog and ignores the bound. First consumer: `CkIntent`'s sampler.
- A rated processor's accumulator freezes while the scheduler's empty-view skip bypasses its
  dispatch — its phase re-aligns to when its view last became non-empty.

For PER-ENTITY intervals (each entity chooses its own rate), don't poll a chrono per entity — use
the bucketed-cadence primitive in `Processor/CkProcessor_CadenceBuckets.h` (quantize-at-Add into
per-bucket sub-processor instantiations; authoring recipe below; reference
consumer: `CkVisibleRange`; design: `DESIGN_SubInstancedCadenceProcessors.md`).

#### Cadence-bucket authoring recipe

Declare ONE class template over the bucket index:

```cpp
template <int32 T_BucketIndex>
class FProcessor_MyFeature_Bucket
    : public ck::TCadenceBucketProcessor<FProcessor_MyFeature_Bucket<T_BucketIndex>,
                                         FProcessor_MyFeature_Bucket, T_BucketIndex,
                                         FCk_Handle_MyFeature,
                                         ck::TReadOnly<FFragment_MyFeature_Params>,
                                         ck::TReadWrite<FFragment_MyFeature>,
                                         CK_IGNORE_PENDING_KILL>
{
public:
    using Group = ck::FGroup_Gameplay;
    using BucketBase = typename FProcessor_MyFeature_Bucket::TCadenceBucketProcessor;
    using BucketBase::BucketBase;   // unqualified lookup never examines a dependent base

    // shared, spelled with CONCRETE types — the base's TimeType/HandleType aliases
    // are not visible unqualified inside the consumer template
    static auto ForEachEntity(FCk_Time, FCk_Handle_MyFeature, const FFragment_MyFeature_Params&,
                              FFragment_MyFeature&) -> void;
};
```

- Define `ForEachEntity` as a template in the .cpp with `cadence::TryConsume_FirstEval<Handle>` as its FIRST statement, then put `CK_REGISTER_CADENCE_BUCKET_PROCESSORS(ck::FProcessor_MyFeature_Bucket)` BELOW that definition (implicit instantiation needs the body).
- The feature's `Add` calls `cadence::AddCadenceTags<Handle>(Handle, Interval)`.
- Quantization is toward FASTER. Vacant buckets are near-free (the scheduler's empty-view skip). Bucket 0 declares no `TickRate`, so it is byte-identical to an ordinary every-tick processor; immediate-first-eval folds into bucket 0 via a transient bucket-0 membership + first-eval tag that `TryConsume_FirstEval` strips together.

Access policies (see `CkProcessor_AccessPolicy.h`) control whether a fragment is read-only or read-write for a given processor, enabling safe parallel execution.

### Pump policy (`PumpPolicy`)

Processors with `MarkedDirtyBy` are pump-eligible by default — the scheduler invokes `Pump()` (DoTick with `DeltaT=0`) in additional passes after the main Tick so cascading reactive work drains in one frame instead of slipping per-stage.

This is correct only when the processor's body **consumes/removes the marker** (e.g. `FTag_*_NeedsSetup` removed by Setup; `FFragment_*_Requests` drained via `CopyAndRemove`). If the marker is sticky and the processor is not idempotent w.r.t. `DeltaT`, repeated pump passes re-apply cached state and multiply observed work.

Time-stepping consumers (apply-offset, anything that reads a per-frame integration result and enqueues a side effect) must opt out:

```cpp
class FProcessor_X : public ck_exp::TProcessor</* ... */>
{
public:
    using MarkedDirtyBy = FTag_Sticky;
    static constexpr auto PumpPolicy = ECk_ProcessorPumpPolicy::SkipPump;
};
```

`SkipPump` keeps the dirty-marker metadata for diagnostics + scheduler edges, but the pump phase is bypassed.

`PumpOnMarkerMoveSinceTick` is for a processor that reads a frame-scoped marker it does not consume (cleared once a
frame by someone else) and has no `TickRate`. The main pass records the PRE-tick marker version as `LastSeen`, so the
first pump runs it only if the marker moved after its main tick began. Without it, every marker bump earlier in the
frame (an `AddOrGet` of an already-present tag, last frame's Cleanup) makes the first pump re-visit every entity the
main pass just handled. Canonical user: `FProcessor_IsmProxy_TransformInstance` on `FTag_Transform_Updated`. Never
opt in a rate-limited processor: its `Tick` can skip `DoTick`, and recording the version would then drop real work.

`SkipPump` is required only when BOTH hold: (1) the processor reads a STICKY marker it does NOT consume (canonical: `FTag_EulerIntegrator_NeedsUpdate`, present for as long as the entity participates in integration), AND (2) it is not idempotent w.r.t. `DeltaT` — e.g. an apply-offset consumer that enqueues a `Request_AddLocationOffset` every run, where pumping re-applies the same `DistanceOffset` and multiplies observed motion by the pass count. Either condition alone is fine.

The pump short-circuit is **load-bearing, not an optimisation**: `Has_AnyEntityWith` reports a tombstone-only (`in_place_delete`) marker pool as non-empty forever after first use, so without the version compare every ever-used marker processor phantom-pumps every frame. Per-hash versions are monotonic, so their sum is too. `DoPump` stores the PRE-pump version deliberately — work the pump added recursively (EntityScript `Construct` → `DefineState` → `AddTask` queueing a SpawnEntity request) must still be observed by the next pass; storing the POST-pump version absorbs it into `LastSeen` and defers it a frame (the cascade bug). A pump that provably visited zero entities does not count as work when scheduling further passes; `-1` means a custom `DoTick` reports no count and is treated conservatively as work.

**Dynamic (script-struct) dirty markers** participate in the same version-counter mechanism, in an FName-derived hash domain: the CkDynamic mutation paths call `FCk_Registry::BumpDirtyMarkerVersion` with `UCk_Utils_DynamicFragment_UE::Get_DirtyMarkerHash`, and that is the value a script-processor host must register on its descriptor. Historically script processors registered a hash nothing ever bumped and were silently pump-deaf — if a script processor stops reacting to a dynamic fragment mutation, check that the two hashes agree.

### Group-local settle barriers (`LocalSettleAfter`)

The scheduler tail pump is intentionally global and runs after the complete main graph. When a deferred producer must become observable at an earlier architectural boundary, canonical processors can explicitly opt into a group-local settle barrier:

```cpp
using LocalSettleAfter = FGroup_MyDerivedProducers;
```

At that group's end, the scheduler replays the opted-in canonical processors in their existing topological order with `DeltaT=0`. Replay membership alone never activates a barrier. A consumed-marker processor explicitly opts into activation with `static constexpr auto LocalSettleTrigger = true`; this separation prevents an otherwise replay-safe participant's sticky marker from accidentally driving non-convergent passes. Marker-less and non-trigger participants are ordered replay steps only. This makes downstream composition explicit without registering a second processor type or replaying an entire group of unrelated/time-sensitive systems.

Every participant must be safe to pump (`SkipPump` is rejected), must precede the barrier in the main graph, and shares the scheduler's normal per-frame pump-pass budget. A barrier runs in the load kernel only when every participant declares `RunsDuringLoad`. A trigger must declare a dirty marker, and that marker must be a consumed queue or other monotonically convergent work — never sticky state such as `FTag_Transform_Updated`.

The barrier remembers, per processor, the marker version at which its marker pools held no live entity, and skips the check until a version moves (`_EnableDirtyMarkerPumpShortCircuit` turns this off with the pump's own short-circuit). It never remembers "live marker, nothing consumable", because an exclusion tag can come off without moving the marker's version. `ck.Scheduler.VerifyEmptyViewSkip 1` re-checks each skip.

### The `-1` visited-count contract, and who is in it

`Pump()` returns the number of entities the pass visited; the scheduler schedules another pass whenever any
processor returns non-zero. `TProcessorBase::Pump` seeds `_LastVisitedCount = -1` before calling `DoTick`, and the
generated view-iteration `DoTick` overwrites it with the real count. A **custom `DoTick` that never writes it
leaves the sentinel**, and `-1 != 0`, so such a processor scores every pump pass as work whether or not it did
any. That is deliberate and conservative — a custom body may do registry-wide work no view count describes, and a
processor that under-reported would have its follow-up pass skipped and its cascade deferred a frame — but it is
also why a pump can stay awake on a world where nothing is happening.

**A custom `DoTick` that CALLS the base one inherits the real count** — that is why 62 of the 87 custom bodies in
CkFoundation are already truthful and are not listed below (59 of 84 when measured, plus the three ordered
EntityScript steps' bodies, which call the base first). The family is what is left, and it comes in **three
shapes**, measured on CkFoundation at `fa0aad517` by reading all 84 bodies. **That measurement predates this
branch's rebase onto dev**, which brought in commits that may have added or retired members — treat the counts
and tables below as a starting point and re-derive (command at the end of this section) before relying on them:

**Shape 1 — never reaches the base, never writes the count (11).** The sentinel survives on every pass.

| Module | Processor | What its pass actually does |
|---|---|---|
| CkAttribute | `TProcessor_AttributeModifier_ComputeAll` | ticks nine sub-processors, then clears its marker |
| CkAudio | `FProcessor_AudioTrack_DebugDraw_All_NonSpatial` | debug draw |
| CkEcs | `FProcessor_EntityLifetime_EntityJustCreated` | one registry-wide `Clear_Unconditional` |
| CkEcsExt | `FProcessor_Transform_Cleanup` | registry-wide cleanup |
| CkJolt | `FProcessor_JoltBody_SleepStateMirror` | mirrors Jolt sleep state |
| CkJolt | `FProcessor_JoltDebugDrag_Apply` | editor drag |
| CkJolt | `FProcessor_JoltDebugDraw_Capture` | debug draw |
| CkJolt | `FProcessor_JoltWorld_WaitForAsync` · `_DrainEvents` · `_PlanStep` · `_Step` | the physics world's own step pipeline — no view at all |

**Shape 2 — reaches the base CONDITIONALLY and short-circuits without writing the count (14).** These are the
expensive ones, and they were missed by the first pass of this census: they leave the sentinel on exactly the
frames they decided there was nothing to do, which is the frame on which the pump is otherwise most likely to go
quiet. The top two fire on the **shipping default**, so any world with a state machine or a probe pays an extra
pump pass forever.

| File:line | Processor | Short-circuits when |
|---|---|---|
| `CkSpatialQuery/…/Probe/CkProbe_Processor.cpp:917` | `FProcessor_Probe_DebugDrawAll` | `NOT Get_DebugPreviewAllProbes()` — **shipping default** |
| `CkStateMachine/…/Debug/CkStateMachine_Debug_Processor.cpp:42` | `FProcessor_Sm_Debug` | debug data not desired — **shipping default** |
| `CkJolt/…/Body/CkJoltBody_Processor.cpp:115` · `:411` · `:812` · `:867` | `_Setup` · `_HandleRequests` · `_KinematicPush` · `_WritebackInterpolated` | no physics system resolved |
| `CkJolt/…/Character/CkJoltCharacter_Processor.cpp:73` · `:316` | `_Setup` · `_PreStep` | same guard |
| `CkJolt/…/Constraint/CkJoltConstraint_Processor.cpp:121` · `:266` | `_Setup` · `_HandleRequests` | same guard |
| `CkCrowd/…/Agent/CkCrowdAgent_PathRefresh_Processor.cpp:48` | `FProcessor_CrowdAgent_PathRefresh` | refresh mode disabled |
| `CkCrowd/…/Agent/CkCrowdAgent_DrawBody_Processor.cpp:163` | `FProcessor_CrowdAgent_DrawBody_Update` | draw disabled |
| `CkAudio/…/AudioTrack/CkAudioTrack_Processor.cpp:1250` | `FProcessor_AudioTrack_DebugDraw_All_Spatial` | draw disabled |
| `CkGrid/…/2dGridSystem/Grid/Ck2dGridSystem_Processor.cpp:22` | `FProcessor_2dGridSystem_DebugDrawAll` | draw disabled |

**Shape 3 — the remedy, already in the tree (1).** `FProcessor_Transform_HandleRequests`
(`CkEcsExt/Public/CkEcsExt/Transform/CkTransform_Processor.cpp:186-192`) has exactly Shape 2's structure and
writes `_LastVisitedCount = 0;` before its early return. Every one of the fourteen above is that one line away
from letting the pump go quiet, with **no** change to the framework default. `FProcessor_Nav_HandleRequests`
(`CkNavigation/…/Nav/CkNav_Processor.cpp:228-231`) is truthful for a different reason worth knowing: it reaches
the base unconditionally and then ADDS its own drain actions to the inherited count.

**25 in the family, in nine modules.** (`UCk_VoxelNavPreview_EditorSubsystem_UE` has a `DoTick` too and is not
counted: it is an editor subsystem tick, not a scheduler pump.) Two processors named in earlier campaign notes as
members — `FProcessor_Eqs_Cleanup` and `FProcessor_FloatAttribute_FireSignals` — are **not** in it: the first has
no custom `DoTick` at all, and the second is a composite whose `Pump` sums its five sub-processors' real counts
through `FPumpVisitedCountAccumulator` (which propagates a sentinel only if a SUB reports one). Both already
report truthfully; a diagnostic showing them visiting zero entities is showing exactly that.

Re-derive: read every `DoTick` body under `Source` and classify it on two questions — does it reach a base
`DoTick` on EVERY path, and does it write `_LastVisitedCount` on the paths that do not. Changing the default
(making `-1` mean "no work") is a silent behaviour change for all 25 bodies at once and is a maintainer decision;
adopting Shape 3 per-processor is not, and is where the cheap wins are.
Declared barriers: `Transform_HandleRequests` (trigger) + the `SceneNode_Update` layers (replay)
after `FGroup_Transform_Derived`; and since 2026-08-24 the **SM cascade barrier** after
`FGroup_Gameplay_Script` — 19 triggers (the CkStateMachine decision/exit chain in
`FGroup_Gameplay_AI`, `SmScript_CommitPendingAttach`, the four EntityScript pipeline
processors, and their three ordered siblings `SpawnEntity_HandleRequests_InOrder`,
`FinishConstruction_InOrder` and `BeginPlay_InOrder`, § EntityScript) and one replay-only participant, `FProcessor_EntityScript_Replicate`: a
`Replicates` spawn the barrier executes must be replicated in the same pass, before
`FinishConstruction` (a trigger) consumes the finish tag the replicate view requires; without
it such a spawn is built on the host and never replicated. Its markers are the replicate
request and that finish tag (`MarkedDirtyByAnyOf`), so a `Continue`-flow script whose finish
lands after a pass already saw its request still wakes it; `FinishConstruction` ensures (and
replicates) if a request is still unserved when it runs. It converges the event-driven SM transition cascade
(task result → condition → transition → commit → exit → new state/task spawn →
BeginPlay/EnterTask) before physics and the transform phases; polled and vacuous transitions
still arm in the next main pass via `SmState_Update` (excluded on purpose — see
`CkStateMachine/Claude.md` § Cascade convergence).

Two semantics that are easy to miss: (1) a participant **without** a dirty marker is replayed on
**every** barrier pass — only marker-bearing nodes are skipped when clean — so a marker-less
participant that re-dirties a trigger (e.g. `SmCondition_Polled`'s unconditional parent wake) is
a non-convergent livelock and must never join a barrier; (2) trigger dirtiness is **consumable
work, not marker presence** (2026-08-24): the barrier's dirty checks rebuild themselves from the
processor's own runtime view (`_IsDirtyChecker_Consumable`, `TView::HasAny`), so a marker stranded
on an entity the view skips — dying (`CK_IGNORE_PENDING_KILL`), exited (a required include like
`FTag_SmState_Active` gone), or request-excluded (`TExclude<FTag_DestroyEntity_Initiate>`) — does
not count. Plain marker presence pinned the barrier at the pass limit on every SM-adjacent
teardown and every polled-SM transition (measured: 351 limit warnings across one full suite). A
trigger whose consumer drains-but-retains its marker fragment (e.g. `FFragment_Sm_ReplayQueue`)
still pins the barrier, so every trigger must REMOVE its marker. Script processors fall back to a
pending-kill-excluding tag check; the tail pump keeps the plain presence checker — its
version-compare + zero-visit accounting already defuse stranded markers there.

### Paced work (`CkPacedWork.h`)

The pacer's marker is whatever fragment the consumer declares as `MarkedDirtyBy` (never with `SkipPump`). Simple case — the marker IS `ck::FFragment_PacedWork`; `Add` it to the work entity to start. Existing-queue case — the marker is a work-queue fragment every enqueue path already touches (so each enqueue re-marks dirty): pass that type as `RunPacedSteps<TMarkerFragment>` and keep the `FFragment_PacedWork` pacer separate (`AddOrGet` internally, budget only).

### Shared frame pacing (`Pacing/CkSharedPacedWork.h`, `Pacing/CkPacing_Utils.h`)

Use `FSharedFrameBudget` for multiple native consumers sharing a frame allowance. Explicit frame identity refills only on advancement; active pump time accumulates across consumers and idle time is excluded. Time uses a monotonic clock, independent of gameplay DeltaT/pause. Use `FSharedPacedWork` for synchronous bounded discovery and fair opaque-ID continuations. Discovery and execution share the permit/time allowance and alternate when both are pending. A callback is indivisible, so the time limit is soft.

`UCk_Utils_Pacing_UE::Create_SharedWork` exposes session-owned shared queue/ledger values to Blueprint and AngelScript (`utils_pacing`). Copies alias the same state; default/invalid configurations are invalid. Pump at most once per engine frame. Delegates are borrowed for the call only; consumers own work-ID lifetimes and must validate/cancel stale work. Clear invalidates queued generations without refilling the frame. Reentrant pumping is rejected; callback cancellation/re-enqueue cannot complete a replacement generation. Do not serialize these session handles or recreate them to refill mid-frame. Existing marker-based `RunPacedSteps` remains unchanged.

### Empty-view skip (`EmptyViewPolicy`)

The scheduler's main pass skips dispatching any eligible processor whose view is **provably empty** — some required fragment/tag type of its view has zero live entities — bypassing the Tick call, view construction, tombstone walk, and per-processor trace/stat overhead. Tracking mirrors the pump short-circuit: per-include-type mutation version counters + a per-node cached verdict; the tombstone-aware storage scan re-runs only on change. The check runs at the node's dispatch position, so an include added earlier in the same frame wakes the processor the same frame.

Eligibility is automatic and conservative: only processors whose `DoTick` is the template-generated view iteration participate (detected at registration — a custom `DoTick` body may do non-view work a skip would drop). `TParallelProcessor` and composites never qualify. Script query processors (`CkDynamic_ScriptProcessor_Host.cpp`) qualify unless they declare `NoEntities()`: their includes are the non-Exclude slots, keyed by `Get_DirtyMarkerHash` (every dynamic add/remove bumps it), and the verdict is "some non-Exclude pool has no live entity", the case in which the hosted join already ran no batch. In the late-game probe this took script dispatches from ~560 to ~130 a frame. Opt out per-processor:

```cpp
static constexpr auto EmptyViewPolicy = ECk_ProcessorEmptyViewPolicy::AlwaysTick;
```

Toggle: `_EnableEmptyViewMainPassSkip` (ECS project settings, default on, cached at scheduler construction). Dev tripwire: `ck.Scheduler.VerifyEmptyViewSkip 1` re-scans every skipped node and ensures the verdict still holds (catches registry writes that bypass the mutation counters).

Processor scripts (`CkProcessorScript_UE`) are a Blueprint/AS-scriptable wrapper around a processor. Use them when artists or designers need to author behaviour without writing C++.

### Descriptor derivation (registration-time)

- **Fragment access.** `BuildDescriptor` relies on the `static_assert` in `ck::TProcessor` / `ck_exp::TProcessor` that every non-excluded, non-empty fragment is wrapped in `TReadOnly<T>` / `TReadWrite<T>`. FragmentList entries keep their declaration order; each non-skipped entry maps `TReadOnly<F>` → the RO hash bucket, `TReadWrite<F>` → RW. Hashes use `entt::type_hash`, so they agree with any consumer speaking EnTT hashes.
- **Generated-`DoTick` detection** (`Get_HasGeneratedViewDoTick`, the empty-view-skip eligibility gate): name lookup on `&T_Processor::DoTick` resolves to the DERIVED declaration when one exists (name hiding), and a pointer-to-member-of-derived does not implicitly convert to pointer-to-member-of-base — so target-typed direct-initialization against the base's member-pointer type compiles only when the name still means the inherited (generated) `DoTick`. `TProcessorBase` types without the `GeneratedDoTickHost` alias (`TParallelProcessor`, fully custom processors) are ineligible outright.

### Scheduler diagnostics

- **Stat nesting.** Per-processor `STAT_Tick`/`STAT_ForEachEntity` scopes (`STATGROUP_CkProcessors`) nest INSIDE the `STATGROUP_CkScheduler` scopes, so each CkScheduler scope's SELF-time is the gap work around processors (dispatch loop, dev-build timing capture, pump passes, per-pump dirty rescans). `Scheduler::EmptyViewCheck` self-time is the total cost of DECIDING to skip — weigh it against the Dispatch time the skipped processors no longer spend. `Scheduler::DebugRecord` is carved out of Dispatch self-time so the redundant dev measurement is visible separately from inherent dispatch cost (node fetch + `entt::poly` call); zero when timing collection is not wanted (see the demand-driven note below).
- **Insights scope per processor** (`CPUPROFILERTRACE_ENABLED`), named by the node (C++ canonical type name, or the script host's `script::<DevClass>` display name). This is what decomposes the ECS world actor's tick on the trace timeline — the stat system's per-processor cycle counters emit NO trace events unless `-statnamedevents` is on. Near-free when the `cpu` channel is off (one branch); the event spec is created lazily on first traced dispatch and cached on the node. The pump reuses the same spec id, so pump invocations show as extra instances of the processor's timer rather than a separate row.
- **Per-processor wall-clock timing is DEMAND-DRIVEN (since 2026-08-20).** It costs two `FPlatformTime::Seconds()` (QueryPerformanceCounter) calls per processor per frame and is REDUNDANT with the stat system, so it now runs only while a consumer is reading the frame history: `FProcessorScheduler::Get_DebugFrameHistory()` stamps a read-frame and `Get_IsDebugTimingWanted()` keeps collection alive for `DebugTimingKeepAliveFrames` afterwards (sized above the Scheduler Debugger's slowest refresh cadence). **`ck.Scheduler.DebugTiming` now defaults to OFF and FORCES collection on** — use it to capture timings for a window you will inspect later. Entity counts, pump counts, dirty flags and empty-view skips are recorded unconditionally (they are plain stores, and tests read them for past frames); only the elapsed-ms numbers are gated.
- **Pump-pressure log throttle** (`GCk_Scheduler_PumpWarningThrottleSeconds = 5.0s`): a persistently over-budget frame used to log every frame. The live signal now belongs to CkWatermark; the logs are retained for dedicated/headless servers where no watermark renders. A change in the still-dirty SET bypasses the throttle so a newly-stuck processor surfaces promptly. The per-processor breakdown must ride INSIDE the header message, not as N follow-up Warnings — CkTests' AutoTest-runner default-suppression list matches one `Contains` pattern against a whole log ENTRY, so a separate `"  - [Name]"` line is its own entry, slips the pattern, and fails otherwise-passing tests. One entry also collapses N+1 trips through the log pipeline.
- **Graph export** (dev builds only, `CkEcsWorld_Subsystem.cpp`): `Ck.Ecs.Scheduler.ExportGraph [path]` dumps the processor graph (one subgraph cluster per tick group) as Graphviz DOT — render with `dot -Tsvg SchedulerGraph.dot -o SchedulerGraph.svg`; default `<ProjectSaved>/CkEcs/SchedulerGraph.dot`. `Ck.Ecs.Scheduler.ExportOrder [path]` dumps the final topologically-sorted execution order (one section per tick group) as plain text; default `<ProjectSaved>/CkEcs/SchedulerOrder.txt`. An absolute argument is treated as absolute, a relative one as relative to the project root.

---

## The load hold is NODE selection, not a view filter

A snapshot load holds the world through `ECk_EcsWorld_LoadHold` on the world subsystem, read once per world-actor
tick and turned into a (scope, tick-time) plan by the pure `ck::Get_TickPlanForHold`. Selection happens on the
scheduler's EXECUTION ORDER, and `FProcessorScheduler::Tick` has exactly two callers repo-wide
(`ACk_EcsWorld_Actor_UE::Tick` and `Request_PumpToQuiescence`). That makes it a true chokepoint: a shadowing
`DoTick`, a `TParallelProcessor`, a hand-rolled processor class and the AngelScript query processors are **all**
gated regardless of how they iterate. The hydration quarantine's view-filter bypass family is a different concern
and does not apply here.

`FGroup_Overlap` is the only `TG_PostPhysics` group, so it lives in its own world actor and its own scheduler
partition (as `FGroup_Transform_LatePose` does in `TG_PostUpdateWork`) — under the same hold, and pumped in ascending tick-group order so it always runs after the pre-physics
partition that spends the loader's granted physics steps. `RunsDuringLoad` is unchanged and still framework-only:
every project script processor is gated by construction.

## The three clocks, and the one rule

- **Game time** (`GetTimeSeconds`, every processor's `InDeltaT`, `CkTimer`, cadences, AngelScript
  `utils_time::Get_TimeNow`) — FROZEN for the whole of a snapshot load, by the engine's own global time dilation.
- **Wall time** (`FPlatformTime::Seconds`, `GetRealTimeSeconds`, `FDateTime::Now`) — keeps running.
- **Frame counts** — what every phase of the loader is actually bounded by.

The rule: **during a load, game time is frozen, so everything that paces gameplay is correct by default and needs
no edit. Only code that must keep running WHILE the game is frozen reads wall time — and that code must be on the
allow-list of `Ck.Snapshot.Meta.WallTimeReadsAreAllowListed`.** A wall-time read is a claim; the fence is the list
of things that have made it, and it may only shrink. Note `FTimerManager` ticks the DILATED delta, so a timer-based
poll is frozen too: anything a load waits on must not be scheduled on one.

## Processor group pipeline order

Group processors define the top-level ordering; a processor joins one with `using Group = FGroup_X;`. The `RunAfter` chain in `CkProcessorGroups.h` is the authority — this roster is the human-readable view of it. All `TG_PrePhysics` unless noted.

```
FGroup_DestructionPipeline  (EntityBridge_Destroy, DestructionPhase_Finalize, DestructionPhase_Await —
                             start-of-tick destruction completion for entities already past EndPlay)
  -> FGroup_Gameplay_TimeDelta   (Timer, Tween, Substep)
    -> FGroup_Gameplay           (core gameplay: Interaction, Inventory, Objectives, ...)
      -> FGroup_Gameplay_AI      (StateMachine)
        -> FGroup_Gameplay_Audio (AudioDirector, AudioTrack, Sfx, Vfx, VfxCue)
          -> FGroup_Gameplay_Rendering (ISM, PMG, Shapes, RenderStatus, Camera)
            -> FGroup_Gameplay_Script  (EntityScript construction + BeginPlay)
              -> FGroup_Gameplay_Chaos (GeometryCollection destruction)
                -> FGroup_Physics
                  -> FGroup_Transform_SyncFrom (SyncFromActor, SyncFromMeshSocket, Interpolation)
                    -> FGroup_Transform        (HandleRequests, SceneNode, Tween)
                      -> FGroup_Transform_Derived  (Camera compose/POV — reads settled anchors,
                                                     may enqueue ordinary transform requests)
                        -> [transform-local settle barrier]
                          -> FGroup_Transform_Finalize (SyncToActor, FireSignals)
                            -> FGroup_Gameplay_Camera  (post-finalize camera consumers/probes)
                          -> FGroup_PostTransform  (OverlapBody, RaySense, UI, ...)
                            -> FGroup_DeferredApply (replicated-fragment + save-load hydration
                                                     dispatch — applies payloads after composition,
                                                     before replication-complete fires)
                              -> FGroup_Replication
                            -> FGroup_EntityLifecycle (entity create + DestructionPhase_Endplay —
                                                       adds the EndPlay tag)
                              -> FGroup_EndPlay       (all feature-level *_EndPlay processors +
                                                       EntityScript_EndPlay; CK_IF_END_PLAY matches
                                                       here because EndPlay is set and Teardown is not)
                                -> FGroup_Teardown    (DestructionPhase_Teardown — adds the Teardown
                                                       tag, ending the EndPlay window)

FGroup_Overlap (TG_PostPhysics)

FGroup_Transform_LatePose (TG_PostUpdateWork: SceneNode late anchors re-sampled once the frame's animation is final,
                           and the late presentation consumers, SyncToActor_Late and UnrealComponent_PushTransform_Late)
```

Each tick group with a processor is its own scheduler partition and its own world actor; the TG_PostUpdateWork actor
ticks at high priority, ahead of its group's other ticks. The late-pose group's writes reach the TG_PrePhysics groups
next frame through `FProcessor_Transform_PromoteLateUpdated` (`FGroup_Transform_SyncFrom`); the contract is in
[CkEcsExt/Claude.md](../CkEcsExt/Claude.md) § "Late pose: anchors that follow an animated socket".

### Destruction pipeline, tick by tick

- **Tick N** (the tick `Destroy()` is called): the entity gets `FTag_DestroyEntity_Initiate` during the tick; `FGroup_EntityLifecycle`'s DestructionPhase_Endplay adds `FTag_DestroyEntity_EndPlay`; `FGroup_EndPlay` runs every feature `*_EndPlay` processor (they see EndPlay + !Teardown), including EntityScript_EndPlay; `FGroup_Teardown`'s DestructionPhase_Teardown adds `FTag_DestroyEntity_Teardown`.
- **Tick N+1:** `FGroup_DestructionPipeline`'s DestructionPhase_Await adds `FTag_DestroyEntity_Await`.
- **Tick N+2:** `FGroup_DestructionPipeline`'s DestructionPhase_Finalize adds `FTag_DestroyEntity_Finalize` and DestroyEntity destroys the entity.

At world shutdown, `UCk_EcsWorld_Subsystem_UE::OnWorldEndPlay` snapshots every live non-transient entity, requests
destruction, and pumps the full graph at zero time before Unreal reaches `OnWorldCleanup`. `PreDeinitialize` repeats
the same idempotent helper as a fallback for worlds that skipped normal EndPlay. This ordering is load-bearing:
actorless PMG/world-space-widget components are released only by feature `FGroup_EndPlay` processors, and resetting
the registry first strands those registered components until Unreal's final component-validation ensure. Once the
world enters the `Teardown` hold, both low-level `Request_CreateEntity` overloads reject new population; destruction
callbacks cannot create an entity after the teardown snapshot and strand a new component owner outside the pass.

Attribute pipeline ordering (Recompute → Compute → Clamp → FireSignals → Refill) is NOT expressed by groups — the composite processor classes manage it internally in their `Tick()`.

---

## EntityScript

`UCk_EntityScript_UE` is a `UObject` base that attaches gameplay logic to an entity. It has a lifecycle: `Construct → BeginPlay → EndPlay`.

```cpp
UCLASS(Abstract, Blueprintable, BlueprintType)
class UCk_EntityScript_UE : public UCk_GameWorldContextObject_UE
{
    virtual auto Construct(FCk_Handle&, const FInstancedStruct& InSpawnParams)
        -> ECk_EntityScript_ConstructionFlow;
    virtual auto ContinueConstruction(FCk_Handle) -> void;
    virtual auto BeginPlay() -> void;
    virtual auto EndPlay() -> void;

    // BP-callable self-access:
    FCk_Handle DoGet_ScriptEntity() const; // UFUNCTION
};
```

- `ECk_EntityScript_ConstructionFlow::Finished` — construction done, `BeginPlay` fires.
- `ECk_EntityScript_ConstructionFlow::Continue` — defer; you must call `DoFinishConstruction()` when ready.
- `Get_AssociatedEntity()` — the entity this script is attached to (from C++).
- `DoGet_ScriptEntity()` — same, exposed as a Blueprint callable (use from BPs/AS).
- Instancing policy: `InstancedPerEntity` (default) creates one instance per spawned entity; `NotInstanced` shares the CDO — use the CDO mode only for stateless scripts.

**Ordered spawns.** A script class can declare, in its class defaults only (`EditDefaultsOnly`, no per-instance
override), that its instances are ordered: `_OrderingPolicy` is `Unordered` (the default), `DefaultGroup` (the world's
one default group) or `CustomGroup` (the group named by `_OrderingGroup`; an empty tag there ensures at request time and
the script is ordered in the default group). The contract: ordered scripts that reach a step of the pipeline in the same
pass go through that step in the order their spawns were requested on this machine, within their group. The ordered
steps are the three where script code observes the order: the spawn step (`Construct`), the finish step
(`OnConstructed`) and `BeginPlay`. Ordering is per pass with no barrier: an entry the pipeline holds back (a child whose
owner is mid-construction, a `Continue` construction, anything that keeps it out of a step's view this pass) reaches
the step in a later pass and nothing waits for it; an entry that fails the step's own liveness test at its turn (an
earlier entry's code may have destroyed it) is skipped, with the test the step applies to unordered scripts. Groups
never constrain each other, and a pass's ordered entries of a step run after that step's unordered ones. A script
requested while an ordered script is being built (from its `Construct`, `OnConstructed` or `BeginPlay`) takes the next
sequence of its group, so it sits at the group's end: it is not in the pass under way and reaches the step in a later
pump pass, the same frame when nothing holds it. **Nothing replicates: the class default decides on each machine**, and
each machine orders the requests it saw (on a client, a replicated script in the order its replication arrived).
Mechanism: `UCk_Utils_EntityScript_UE::DoAdd`, the one funnel every spawn reaches, reads the policy from the class
default object (never the archetype, which an editor preview passes as an instance), takes the group's next value from
`ck::FCtx_EntityScript_OrderingSequence` (registry ctx, per world and per group, monotonic, never reset) and queues the
request as `FFragment_EntityScript_RequestSpawnEntity_InOrder`, a type the unordered spawn view never sees, carrying that
sequence. The spawn step publishes it to the script entity as `ck::FFragment_EntityScript_OrderingSequence` (transient)
only once the script object exists, right after `FFragment_EntityScript` and before `Construct`: a spawn that fails
before then (its script object could not be created, an invalid archetype, a refused admission) leaves an entity it
does not destroy exactly as it found it, so a retry on that entity takes a fresh sequence for every step. Stamping the
entity at request time left a failed spawn's sequence behind: the retry's stamp tripped the duplicate-fragment ensure
and kept the stale value, so its `Construct` ran in the new request's order but `OnConstructed` and `BeginPlay` in the
stale one, and an unordered retry was still routed through the ordered steps (pinned by
`Ck.EntityScript.OrderedSpawnFailure.*`). The finish and BeginPlay
processors check `Has<FFragment_EntityScript_OrderingSequence>` once and park an ordered script under
`FTag_EntityScript_FinishConstruction_InOrder` / `FTag_EntityScript_BeginPlay_InOrder`. A parked script keeps its park
tag until its turn, and every "is it mid-step" check reads the park tags beside the step tags (`DoFinishConstruction`'s
guards, the spawn step's mid-construction defer, the bridge's stage text), so while an earlier entry's code runs a later
one cannot be finished a second time and a child it owns still defers. Three `_InOrder` processors, each
right after its unordered sibling and identical to it in every policy line, collect their view, sort it by (group,
sequence) and run each entry through the step function their sibling also calls
(`FProcessor_EntityScript_SpawnEntity_HandleRequests::DoProcess_Request`,
`FProcessor_EntityScript_FinishConstruction::DoFinish`, `FProcessor_EntityScript_BeginPlay::DoBeginPlay`). An unordered
script pays one class-default read at request time and one `Has` per step. `ck.EntityScript.LogSpawnRequestVisits`
prints the group and sequence of an ordered request.

### Spawn processor rules (`FProcessor_EntityScript_SpawnEntity_HandleRequests`)

- **Owner-liveness cancel.** A spawn whose lifetime owner is destroyed or pending-destroy is cancelled. The owner's destroy cascade marks only the lifetime dependents that EXIST at destroy time, so a child materializing after it would be a zombie outliving its owner (observed: an SmTask ticking against a destroyed StateMachine). Cancelling is the owner's cascade applied late, not an error. The check must run BEFORE the mid-construction defer, or a request whose owner dies while still constructing defers forever; and `ck::Is_NOT_Valid` must short-circuit the `Has_Any` queries, because a finalized owner is a tombstone handle and any `Has` query on it would itself ensure.
- **Editor drag-drop churn.** Editor-preview spawns (`ACk_EntitySpawner_UE`) pass the spawner's INSTANCED script as the archetype; runtime spawns pass a CDO, which cannot die. Drag-drop destroys the preview actor on drop — taking its instanced script with it AFTER the request was enqueued — and the entity-destroy cascade races the spawn processor and loses. That staleness is expected churn (the dropped actor enqueues its own fresh request), so the processor drops the request silently and cleans up the orphaned entity-under-construction, gated on `FTag_EditorOnlyEntity` so the runtime ensure on an invalid archetype stays reachable.
- **Replication-driver ordering.** The driver is added in one place, **pre-Construct:** `UCk_Utils_EntityReplicationDriver_UE::TryAdd` walks the ownership chain for a bridged entity (`TryGet_BridgedEntity_InOwnershipChain`) and uses its Actor's outermost remote-authority Actor as the driver UObject's Outer, so every replicated entity has its driver before Construct — utilities called during Construct (e.g. an attribute `Add` that registers a container fragment) need to find it. An Actor entity is linked to its Actor earlier in the same processor call (the admission gate's `DoLink`, before `TryAdd`), so `TryAdd` finds the Actor on the entity itself; children under a replicated parent find the parent's Actor up the chain. An entity with no bridged entity in its chain gets `NotAdded`. **Post-Construct:** the processor only enables actor-side replication and enqueues the replicate request, and only on a networked authority (NM_Standalone has no net driver; on NM_Client authority-side replication is not our concern). `FProcessor_EntityScript_Replicate` defers (retry next frame, keeping the dirty marker) until the driver exists — that retry bookkeeping is processor-specific and deliberately not in the shared helper. `Request_ReplicateEntityScript` is the single establishment path: validation, dependent-count accounting, `Request_Replicate`, and the FireOnDependent tag all live there, and the ContextOwnerOverride is threaded through so spawn-time context-owner preservation survives.
- **`Net_Params` derivation** (`UCk_Utils_EntityScript_UE::Add`): a new script entity's `Net_Params` comes from the archetype's effective replication intent combined with the TransientEntity's NetMode/NetRole context. `Get_EffectiveReplication` is the virtual hook subclasses override to reconcile the CDO default with runtime state. An Actor entity is the exception to the derivation: the bridge decides its replication from the real Actor and writes its `Net_Params` before calling `Add_ForBridge`, which requires them to exist; `UCk_EntityScript_WithActor_UE::Get_EffectiveReplication` then reads them back (on the class default object it is the script's own `_Replication`). See § Actor entities. This covers the transient-owner case, where `Request_CreateEntity` skips Net_Params inheritance, and direct `Add()` callers (SM condition/state/transition attach — any non-spawn flow attaching a script to an existing transient-owned entity). Net_Params already inherited from a non-transient lifetime owner is respected.

### EntityScript across save/load (v3 rebuild+hydrate)

- **`UPROPERTY(SaveGame)` fields** (`CkEntityScript_SaveFields`): the load rebuilds every EntityScript by re-Constructing a FRESH UObject from its recipe class-path, so SaveGame fields would reset to class defaults. ONE framework handler (in CkEcs, registered once by a filename-namespaced static registrar — the reflect walk over `CPF_SaveGame` FProperties is generic, so it is not per-script) round-trips them: `Produce` serializes via `FObjectAndNameAsStringProxyArchive` with `ArIsSaveGame = true` into `_FieldBytes`; `HydrationApply` (the only path this type takes) replays them onto the re-Constructed instance. Registered `Register_SaveOnly` — the payload never enters a replicated container, so it stays off the wire and `FProcessor_Hydration_Dispatch` is its sole caller. The `FCk_SaveData_` prefix is deliberately not `FCk_RepData_` so it stays off the census ratchet (`Ck.Snapshot.Meta.RepDataRestoreCoverage` enumerates `FCk_RepData_*`). **Scope limit:** `FCk_Handle`-typed SaveGame fields are NOT saved-id-remapped — the inner byte blob is opaque to the outer handle walker.
- **SpawnRecipe GC ownership.** A RuntimeSpawned entity's construction recipe (EntityScript class + spawn params) is retained from spawn until the save capture reads it. It cannot live directly in the plain `ck::FFragment_SpawnRecipe`: CkFoundation fragments are not GC-traced, so a bare `FInstancedStruct` member (and its `UScriptStruct` type ptr) would dangle — worst for `NotInstanced` scripts (no per-entity object exists) and AS-defined params structs (reinstanced on script reload). A UObject's UPROPERTYs ARE traced (`FInstancedStruct` traces its inner refs via `AddStructReferencedObjects`), so the fragment pins a `UCk_EntityScript_SpawnRecipe_UE` holder via `TStrongObjectPtr`; the holder's UPROPERTY shape mirrors `FCk_EntityReplicationDriver_ReplicationData_EntityScript` (same `TSubclassOf` + `FInstancedStruct`). The recipe is always stamped at spawn (cheap); the capture filters by provenance, so ConstructSpawned/EngineOwned entities that also carry one never consult it.
- **No restore relink is needed.** `_AssociatedEntity` is Transient and set only at spawn, but the v3 loader re-Constructs a FRESH script UObject through the ordinary spawn path, so the back-pointer is assigned at spawn exactly as in a fresh world. (A `Relink_AssociatedEntities_AfterRestore` utility existed for the Model-A byte-image restore, which reused live script objects; it never had a caller under v3 and was deleted.)

### `UCk_EntityScript_Subsystem_UE` — UE 5.7 loading-pipeline hardening

- `Initialize` and `OnFilesLoaded` populate the SpawnParams cache via asset-registry query + `FindObject` (memory-only) and never `GetAsset()` / `LoadObject` / `FindOrLoadAssetsByPath` — sync package loading there cascades into Blueprint regeneration and re-entrant `QueueForCompilation` crashes (`ScanForExistingEntityParamsStructInPath` was moved out of `Initialize` for this reason).
- While `GCompilingBlueprint`, cached structs are returned as-is and no new struct is created: `UpdateStructProperties` calls `CompileStructure`/`OnStructureChanged` and `CreateUserDefinedStruct` fires `OnStructureChanged`, both re-entering compilation. The compilation ticker re-runs the update afterwards.
- An asset that exists on disk but is not in memory must NEVER be recreated — a fresh struct gets fresh variable GUIDs, invalidating `FInstancedStruct` data in Blueprints that reference the old ones. During async loading return null (it arrives as a Blueprint dependency and `OnFilesLoaded` discovers it); after startup use `LoadObject` so K2Node compilation can find it.
- Only this process's own EntityScript Blueprint changes become SpawnParams struct writes. Asset-registry add/remove events also arrive for files another editor process wrote (directory-watcher rescans; parallel test editors share `Content/`), so creation reacts to `OnInMemoryAssetCreated`, deletion to `OnInMemoryAssetDeleted` (every in-process delete route reaches `DeleteSingleObject` -> `AssetDeleted`), and renames to `OnAssetRenamed` (in-process only). A foreign editor reacting meant two processes writing one package, and `UEditorAssetSubsystem` refusing in play-in-editor turned that into errors on unrelated tests. Struct operations wait while play-in-editor is active, and so does every struct save (`TrySavePendingStruct`, which the `OnObjectSaved` route also uses); deletes queued during PIE run after it ends. A Blueprint that arrives without its struct from source control or another process is not given one by this editor's asset events: it gets one when an editor first loads or compiles it (the pre-compile hook, the post-compile sweep, or an on-demand K2 node; that loading compiles it is inferred). A Blueprint deleted that way can leave its struct behind, deleted by hand or with the Blueprint in the same change.

---

## Signals

Signals are the CkFoundation event system. They carry typed payloads, support BP delegates, have binding policies for "fire if payload already in flight this frame," and can auto-unbind after first fire.

**Define a signal:**

```cpp
// C++-only (no delegate, no BP binding):
CK_DEFINE_SIGNAL_AND_UTILS(MYMODULE_API, OnFoo, FCk_Handle, int32);

// With BP delegate (binds from BP/AS, fires to delegate):
DECLARE_DYNAMIC_DELEGATE_TwoParams(FCk_Delegate_MyFeature_OnFoo,
    FCk_Handle, InHandle, int32, InValue);

CK_DEFINE_SIGNAL_AND_UTILS_WITH_DELEGATE(MYMODULE_API, OnFoo,
    FCk_Delegate_MyFeature_OnFoo, FCk_Handle, int32);
```

**Bind:**

```cpp
// Standard bind (retain after fire):
CK_SIGNAL_BIND(UUtils_Signal_OnFoo, InHandle, InDelegate,
    ECk_Signal_BindingPolicy::FireIfPayloadInFlight,
    ECk_Signal_PostFireBehavior::DoNothing);

// Promise bind (unbind after first fire):
CK_SIGNAL_BIND_PROMISE(UUtils_Signal_OnFoo, InHandle, InDelegate);

// Request-fulfilled bind (ignore in-flight payload, unbind after first fire):
CK_SIGNAL_BIND_REQUEST_FULFILLED(UUtils_Signal_OnFoo, InHandle, InDelegate);
```

**Broadcast:**

```cpp
UUtils_Signal_OnFoo::Broadcast(InHandle, Value);
```

**Unbind:**

```cpp
CK_SIGNAL_UNBIND(UUtils_Signal_OnFoo, InHandle, InDelegate);
```

Binding policies:

| Policy | Meaning |
|---|---|
| `FireIfPayloadInFlight` | If a payload was broadcast before this bind, fire immediately. |
| `IgnorePayloadInFlight` | Ignore in-flight payloads; only fire on future broadcasts. |

Post-fire behaviors:

| Behavior | Meaning |
|---|---|
| `DoNothing` | Delegate stays bound after fire. |
| `Unbind` | Auto-unbind after first fire. |

### Broadcast payload ordering (invariant)

`TUtils_Signal::Broadcast` must store the payload tuple BEFORE publishing, and `publish()` must source its arguments from the STORED tuple, never from the local `InArgs`. `forward<T_Args>()` moves for value-type `T_Args` deduced from rvalue call-site arguments, leaving `InArgs` moved-from. Repro: the GOAP autotests received empty plans because `FCk_Goap_Payload_OnPlanComplete` was broadcast as a temporary, which made `T_Args[N]` a value type, which made `forward()` move.

### Per-listener profiling

`ck.Signal.StatListeners 1` times each bound delegate invoked during a broadcast under `stat CkSignals_Listeners`, named `"ClassName::FunctionName"` — answers "WHICH listener of a hot signal (e.g. OnTimerUpdate) is expensive", which the per-signal-TYPE stat cannot. Off by default because the dynamic stat-id construction is not free.
### Request completion — NOT a signal

`Request/CkRequest_Completion.h` defines the ONE result enum and delegate type every feature uses to
report a deferred request's outcome, so features don't each grow a signal/delegate/enum triplet:

```cpp
enum class ECk_Request_OperationResult : uint8 { Succeeded, Failed, Failed_NotEnqueued, Failed_Cancelled };
DECLARE_DYNAMIC_DELEGATE_TwoParams(FCk_Delegate_Request_OnCompleted, FCk_Handle, InRequestOwner, ECk_Request_OperationResult, InResult);
```

**The transport is the request struct, not the signal system.** `FCk_Request_Base` carries a
non-reflected `mutable FCk_Delegate_Request_OnCompleted _CompletionDelegate` plus
`Set_CompletionDelegate` / `TryFireCompletion` / `Get_HasCompletionDelegate`. The Utils boundary
stores the caller's delegate on the request; the delegate then rides the queued struct (and any copy
of it the drain takes) to whichever site completes it. No request entity is created, nothing is bound,
and collisions are impossible because each request owns its own delegate. `TryFireCompletion` unbinds
after executing — that unbind is the exactly-once guarantee, so completion paths fire unconditionally
rather than testing whether some earlier path already did.

`ck::TCompletionGuard` / `ck::MakeCompletionGuard(InRequest, InOwner, InResult)` (same header) is the
handler-side RAII form: it holds the result BY REFERENCE and fires at scope exit, so it must be
declared after the result local and never reordered.

`ck::request::FireCancelledForPending(InOwner, InRequests)` (same header) is the teardown counterpart:
it fires `Failed_Cancelled` for every queued request, unconditionally. Every feature with requests
needs an `FGroup_EndPlay` processor (view: `TReadOnly<FFragment_X_Requests>` + `CK_IF_END_PLAY`)
calling it, and its `HandleRequests` view must exclude `FTag_DestroyEntity_Initiate` on top of
`CK_IGNORE_PENDING_KILL` — the Initiate tag is applied synchronously inside `Request_DestroyEntity`,
so excluding it makes destroy-before-drain deterministic instead of a same-frame race between
`Succeeded` and `Failed_Cancelled`. Reference: `ck::FProcessor_Timer_CancelPendingRequests`.

The signal-based path (`PopulateRequestHandle` + `CK_SIGNAL_BIND_REQUEST_FULFILLED` +
`ck::MakeRequestResultGuard`) remains for features with bespoke per-operation result signals —
`CkInventory` is the reference. New features should not reach for it.

Full call-site contract (Utils boundary, handler guard, the four results): root
[CLAUDE.md](../../CLAUDE.md) § Requests.

---

## Entity lifetime

All entity creation and destruction goes through `UCk_Utils_EntityLifetime_UE`:

```cpp
// Create — use Request_SpawnEntity or the EntityScript spawn flow
static FCk_Handle Request_SpawnEntity(...);

// Destroy
static void Request_DestroyEntity(FCk_Handle& InHandle,
    ECk_EntityLifetime_DestructionBehavior = ECk_EntityLifetime_DestructionBehavior::ForceDestroy);

// World-context (needed to resolve the UWorld)
static UWorld* Get_WorldForEntity(const FCk_Handle& InHandle);
```

Destruction is **deferred** until end of frame by default. Never delete fragments or components in a `ForEachEntity` body — fire a signal and let an EndPlay processor handle cleanup (see root `CLAUDE.md` section "Component Lifetime Management in ECS").

### `Request_SetupEntityWithLifetimeOwner` — what it stamps

- **Admission and transfer integrity.** Setup and transfer validate the complete proposed owner chain before
  mutation, rejecting invalid/stale entities and cycles through `CK_ENSURE_IF_NOT`. Transfer checks the
  current reverse link before removing it and publishes the forward and same-registry reverse links before
  inheriting destruction tags. Already-tearing-down owners are supported; all regular child mutations finish
  before Teardown is added. Generic ownership queries validate before invoking the predicate and again after
  it, so callback-driven reparenting is followed while invalidated matches and cyclic chains are rejected.
  A query also rejects any repeated visit before invoking the predicate again, even when callback-driven
  reparenting leaves each individual chain acyclic. The visited set and invariant checks follow the normal
  Shipping omission policy. World resolution includes pending-kill owners while following the chain,
  allowing entities to resolve their world through an owner already in Teardown.
- **`ck::FTag_ConstructSpawned` (save/load provenance).** Stamped when the lifetime owner is inside a construction window, meaning the child is part of the owner's deterministic build and is re-created by the owner's replayed construction on load — so the v3 capture ADOPTS it by identity (owner + label) rather than respawning a recipe. Two windows qualify: (1) an EntityScript still constructing — carries `FFragment_EntityScript` but not `FTag_EntityScript_HasBegunPlay`; (2) a definition-built entity mid-`Request_BuildAndReplicate`, marked `FTag_DefinitionBuild_InProgress` for the synchronous span of its ConstructionInfo execution. A definition-built entity has NO EntityScript fragment, so window (1) never fires for it; window (2) is what lets a Stackable item's labeled stack-count attribute child persist and re-hydrate instead of reverting to definition defaults. Owner already begun-play / build complete (child spawned by later runtime logic, e.g. an SM task) → no stamp → RuntimeSpawned by default. Both tags are TRANSIENT: the writer reads the LIVE tag at capture and records provenance as entity-table metadata, so the tags themselves must never round-trip.
- **The reverse dependent link — SAME-registry only.** A cross-registry child (e.g. a 2dGridSystem cell, which lives in the grid's private nested `FEcsWorld` yet is lifetime-owned by the main-registry grid) must NOT be added to the owner's `FFragment_LifetimeDependents`: that fragment and its serialization assume same-registry handles. Serialized, a foreign handle keeps only its bare entity-id; on restore it re-homes onto the load registry where its nested id aliases an unrelated entity — including the owner itself, forming a self-cycle that stack-overflows the lifetime-dependents walk. Such children are lifetime-managed by their own nested registry/world, so the forward owner link alone suffices.
- **Inherited context stamps.** `ck::FFragment_EditorSelectionOwner` and `ck::FTag_EditorOnlyEntity` are inherited by every lifetime-descendant at creation, the same strategy as ContextOwner.

### `ck::FFragment_EditorSelectionOwner`

Stamped (via `UCk_Utils_EditorSelectionOwner_UE::Request_SetupEntityWithEditorSelectionOwner`) on the root entity of an editor-world preview spawned on behalf of a placed actor (e.g. `ACk_EntitySpawner_UE`'s editor entity), then inherited by descendants. Consumers read it directly off their own entity — there is no chain walk. Editor-world visuals (ISM/ISKM instances, hosted scene components, world-space widgets, opted-in PMG shapes) use it to host on a per-owner proxy actor (`ACk_EditorSelectionProxyHost_Actor_UE`, spawned by `UCk_EditorEcsWorld_Subsystem_UE::Get_SelectionProxyHostActor`), so a viewport click on the visual redirects selection to the placed actor via the engine's selection-parent mechanism (`AActor::GetSelectionParent` — the pattern `ALevelInstanceEditorInstanceActor` uses). Helper actors hosting preview visuals are NOT attached to the owner, so the engine's attached-actor propagation cannot reach them: they register via `RegisterProxyActor` and the owner's `PushSelectionToProxies` override forwards the highlight through `PushOwnerSelectionToProxies`.

`FTag_EditorOnlyEntity` is consumed by editor-only processor view filters (the `CK_IF_EDITOR_ONLY_ENTITY` shorthand) and by `TIgnoreInEditor<>` dispatch in `TProcessor::DoTick` (the runtime view EXCLUDES the tag, the editor view REQUIRES it). It is stamped on the editor subsystem's transient entity in `CkEcsEditor_Subsystem.cpp`.

### A client's destroy cascade spares replicas

On a client, `Request_DestroyEntity` does not cascade into a lifetime dependent that is a replica with a live
driver (`ck::entity_replication_driver::Get_IsReplicaWithLiveDriver`): it carries
`ck::FFragment_EntityReplicationDriver_Replica` (stamped when its driver commits construction), that driver is
neither garbage nor unreachable and still names it, and the driver's host actor (`GetTypedOuter<AActor>()`) is
valid, not being destroyed, and has begun play. The server destroys every replicated entity through its own driver,
and that destroy (`PreDestroyFromReplication` / `BeginDestroy`) is what destroys the replica, so the cascade must not
kill an entity the server moved under another owner before this owner's destroy arrived. The host-actor terms exist
because a client-local `EndPlay` of that actor (streaming out, tear-off) leaves the child drivers alive with no destroy
coming, and each replica strong-roots its own driver, so a spared replica would leak. A driver whose host actor has
not begun play yet (its first notify runs before the actor's `PostNetInit` in the same Iris batch) is not spared,
which is the pre-change behaviour. Every other dependent cascades as before; the replica marker is only stamped by a
client OnRep, so a host or standalone cascade is unchanged.

Spared dependents are recorded on the dying owner (`ck::FFragment_EntityLifetime_SparedDependents`). In the owner's
Teardown phase (`FProcessor_EntityLifetime_DestructionPhase_Teardown`, before the Teardown tag is added, while the
owner is still a valid entity), each recorded dependent that still names it as owner and has not reached EndPlay is
moved with the ordinary `Request_TransferLifetimeOwner` to its published owner if this client has it and is not
destroying it, otherwise to the transient entity. A dependent already in EndPlay reaches Teardown in the same pass and
is destroyed with the owner. So no spared replica is ever left under an owner that is past Teardown.

`Request_TransferLifetimeOwner` publishes the move to clients when it runs on the host: see "Published lifetime owner"
under Networking.

### Destroy-entity replicated-object cleanup

`FProcessor_EntityLifetime_DestroyEntity` requires BOTH `FTag_Replicated` and `UCk_Utils_ReplicatedObjects_UE::Has`. The tag alone is not enough: a restored husk (e.g. an orphan SM-graph entity cascade-destroyed when its restored sub-SM is reconciled) can carry the tag without `FFragment_ReplicatedObjects_Params`, and a husk with nothing to clean up would trip the `Get<...>` ensure.

### Save/load entity tags

- **`FTag_Hydration_WasHydratedThisLoad`** is stamped by the load (`UCk_Snapshot_Subsystem::DoHydrate_Enqueue`) on every restored (saved-id-mapped) entity before the load gate opens, beside the hydration quarantine; its one sanctioned use is the restored-vs-replaced discriminator (adopt what the loader rebuilt, or spawn a second copy). Transient, so never captured, but it survives for the entity's whole lifetime — it records that a load touched this entity, NOT that anything is pending, so a consumer reading it to decide when a restored value is readable has to poll from a processor that ticks in the right window and carry its own once-per-feature dedup. `Promise_OnHydrated` is that question asked properly. Its reflected form is `UCk_Utils_Snapshot_UE::Get_WasHydratedThisLoad`; the old alias and its "just restored" accessor are deleted.
- **`ck::FTag_Hydration_Quarantine`** (`CkEcs/Tag/CkTag_HydrationQuarantine.h`) holds a restored entity out of sight while the load still owns its Durable state. Stamped on the whole mapped set at payload ENQUEUE and released on the whole set at once — never per entity, because the exclusion is a view filter rather than a memory barrier, so a released entity reading a still-quarantined sibling's fragment directly is exactly what a per-entity release would allow. It has two bounded escapes (the hydrate frame cap, and unconditionally at load finish), each naming what it forced in `FCk_Snapshot_LoadReport::_QuarantineForced`. **Entering destruction leaves the quarantine AND abandons whatever the entity still had queued** (`Request_DestroyEntity`): the tag is removed — which is why the destruction pipeline needs no exemptions and why an entity destroyed mid-load cannot keep it forever — and any outstanding `FFragment_PendingHydration` entries are counted into `ck::FCtx_HydrationOutcomes::_DestroyedWithEntries` and dropped. Counted because that is the last moment they are knowable; dropped so each is counted once, since the dispatcher's view carries `CK_IGNORE_PENDING_KILL` and would otherwise apply (or the load report would sweep) entries already written off. Its `FCtx_HydrationQuarantine` companion is the O(1) "is a load holding anything right now" answer, so the hot paths cost a context read rather than a pool lookup.
- **`FTag_Snapshot_SaveTransient`** marks DERIVED state whose owner's construction/redrive recreates it on load; the capture must never persist it as a respawnable row. Canonical case: the SM graph (states/tasks/conditions/transitions/sub-SMs, recreated by the SM hydration redrive). Without the stamp such entities are captured via their SpawnRecipe (RuntimeSpawned) and respawned as top-level duplicates that re-run their lifecycle outside the owning feature's context — the zombie-SmTask-with-destroyed-SM incident.

### The `Clear` contract

A registry-wide `FCk_Registry::Clear<T...>` (reached through `FCk_Handle::Clear`) **skips entities a snapshot load is still holding** — those carrying `ck::FTag_Hydration_Quarantine` — while a load is active, and behaves exactly as before when none is. It has to: the ~30 features that wipe their dirty marker registry-wide do it from a shadowing `DoTick` on the very pass whose view just SKIPPED those entities, so a plain wipe would destroy the setup marker or the queued request the entity is waiting to be processed with, and it would come back released but inert.

`Clear_Unconditional<T...>` is the opt-out, and the orientation is deliberate: the default skips, so a site nobody thought about preserves a marker rather than destroying one. Three kernel frame-boundary markers use it — `FTag_EntityScript_ConstructedThisFrame` (it DEFERS the hydration drain, so preserving it would wedge the drain against the quarantine that waits on the drain), `FTag_EntityJustCreated` and `FTag_Transform_Updated` (both are statements about the frame that just ended, not about the entity).

Not covered, and worth knowing: a per-entity `Remove<T>()` on a handle a non-excluded processor happens to hold is not blocked by any of this.

### What a persistence handler may wait for

A `HydrationApply` may return `NotReady` for **composition** — the feature is not on the entity yet — and for nothing else. In particular it may not wait on the feature's own `NeedsSetup`/`RequiresSetup` marker, nor on any other output produced outside the load kernel, because the quarantine is what holds the entity out of those processors' views until the payload applies: the wait cannot end, and the payload is dropped at the apply timeout instead. The ordering the old gates were reaching for is now a guarantee — the whole mapped set is released together, and Setup then runs with the restored Durable fragments as its inputs, exactly as it reads params on a fresh entity.

When the restore genuinely needs something Setup produces (a resolved render target, an allocated grid), the handler still applies immediately — it writes the payload onto the entity as a deferred `Request_*`, or parks it in a fragment a post-Setup processor consumes (`FFragment_Sm_HydrationResume`, `FFragment_RenderTarget_HydrationReplay`) — and returns `Applied`. The deferred-request form needs nothing extra: a feature's `HandleRequests` processor already runs after its `Setup` and excludes the setup marker, so the request lands on a set-up entity by construction.

### Private ECS worlds — `ck::FEcsWorld`

`CkEcs/World/CkEcsWorld.h` — RAII owner of an entt registry plus its `ck::registry_table` slot; `Get_Registry()` returns a non-owning `FCk_Registry` view bound to that slot. Used by editor-only engine subsystems that need a private ECS world (`UCk_EditorAssetLoader_SubSystem_UE`, `UCk_EditorToolbar_*`). The game-time `UCk_EcsWorld_Subsystem_UE` / `UCk_EditorEcsWorld_Subsystem_UE` do NOT use it — they own their registry directly. Its destructor frees the table slot BEFORE destroying the entt registry, so any outstanding handle fails safe (resolves to nullptr) instead of UAFing.

Fallible composition uses `FEcsWorld::TryCreate(ECreateResult&)`, returning a `TUniquePtr<FEcsWorld>`
only after successful registry allocation and transient-context initialization. `CapacityExceeded`
is an ordinary failure in every build configuration; `InvalidState` identifies a rejected allocator
invariant when checks are enabled. No world is published on failure. The existing constructor remains
available and logs failure while leaving an empty registry view. `registry_table::TryAllocate` exposes
the same result for direct registry owners; `Allocate` remains its handle-only compatibility wrapper.
`FScopedAllocationCapacityForTest` lowers admission capacity for a synchronous game-thread test scope
without replacing the table or invalidating pre-existing handles; never tick or pump within its scope.

---

## Registry

`FCk_Registry` is a **non-owning view** over a slot-table `FCk_RegistryHandle`. Provenance worth knowing:

- The transient entity used to be a per-view `_TransientEntity` field, which made `*Handle` return a view with no transient entity (a footgun). It now lives in `entt::registry::ctx()` as `FCtx_TransientEntity`, so the registry is the single source of truth.
- Slot resolution failures were previously a hard crash through a `TSharedPtr` deref; they are now `CK_ENSURE_IF_NOT` on mutating paths and silent defaults on read-only paths.
- The registry's `CK_DEFINE_CUSTOM_FORMATTER_INLINE` braces must stay escaped (`{{` → `'{'`, `}}` → `'}'`). An earlier `TEXT("{slot={},gen={}}")` made fmt parse `{slot=...}` as a NAMED field it could not resolve and throw `fmt::format_error`, crashing every ensure that formats a registry — observed on the tombstone-handle ensures fired during a CkSnapshot load.

### Slot table — why a module-static phoenix singleton

`ck::registry_table` (`CkRegistry_SlotTable.cpp`) is deliberately NOT a UEngineSubsystem.

1. **UObject lifecycle inversion.** Subsystems are torn down DURING editor shutdown, BEFORE the final GC purge that destroys the long tail of unreachable UObjects. Those late-purged UObjects can hold `FCk_Handle` fields whose destructors call into the slot table — a subsystem-owned table would already be gone. That is the exact bug the slot-table migration was built to fix; do not reintroduce it one level up.
2. **Module-static storage outlives the whole UObject lifecycle** (DLL unload happens after all UObjects are gone). The phoenix sentinel makes `Free()`/`Resolve()`/`TryResolve()` safe through DLL teardown regardless of caller order.
3. **Accepted trade-off:** the `FRegistryTable_State` bytes are intentionally leaked at process exit — `ShutdownTable()` flips the sentinel and never runs the destructor. A finite, process-lifetime leak, traded against a far worse class of crash. There is deliberately no `atexit` handler; `FCkEcsModule::ShutdownModule` calls `ShutdownTable()` explicitly.

- **Live Coding caveat.** Live-Coding-patching `CkEcs.dll` while a PIE session is live can leave the slot table inconsistent (the new DLL's table is empty; existing handles still point at the old DLL's storage). After such a patch, fully restart the editor before the next PIE session — there is no automatic recovery.
- **Symbol naming.** File-scope statics in that TU carry the `FRegistryTable_*` / `GRegistryTable_*` prefix so unity builds cannot collide them with same-named symbols in unrelated CkEcs .cpp files.
- **The slot's registry pointer is `std::atomic`** to give the Free-vs-Resolve race window explicit acquire/release ordering instead of relying on transitive publication via the Generation read (Free release-stores nullptr; Resolve acquire-loads). The parallel-region invariant still applies — no concurrent Allocate/Free with workers — but the atomic also defines behaviour for the cross-tick window where a game-thread Allocate/Free could overlap with a worker still draining a prior parallel region.
- **`Generation` is `int32`, not `uint32`,** to match the reflected `FCk_RegistryHandle::Generation` (UHT/BP does not reflect `uint32`). It is an opaque token; the only operation is increment-with-skip-zero on alloc/free, since 0 is the never-allocated sentinel.

---

## Archetypes

An **Archetype** is a NAMED amalgamation of features. CkEcs owns the storage + data model only; resolution is split by consumer:

- **FeatureIds** match through the DebugFeatureFlags bit cache when enabled — `(bits & required) == required`.
- **`RequiredLabel` / `NamePattern`** are carried as data and matched consumer-side by systems that can see them (the ECS debugger) — CkEcs cannot depend on CkLabel.
- **Native registrations** may supply a direct matcher (`CK_DEFINE_ARCHETYPE` wires its generated `TryCast` in).

Bulk matching over many entities should resolve the required mask once via `debug_feature_flags::Get_BitIndex` and test rows directly; `archetype_registry::Get_Matches` is the convenience path for BP/AS single queries.

### Typed archetypes (`CkArchetype_Typed.h`)

```cpp
struct FCk_Archetype_Shelf
{
    FCk_Handle_Transform Transform;
    FCk_Handle_Inventory Inventory;
    CK_ARCHETYPE_BODY(FCk_Archetype_Shelf);
};
CK_DEFINE_ARCHETYPE(FCk_Archetype_Shelf, "Rewind99.Shelf", Transform, Inventory);
```

Each listed name `X` is simultaneously the member name, the typesafe handle type `FCk_Handle_X`, and the utils class `UCk_Utils_X_UE`. The macros are purely textual — the utils classes resolve at the EXPANSION site (game code links its own features), so CkEcs stays feature-agnostic. `CK_DEFINE_ARCHETYPE` generates `TryCast(Handle) -> TOptional<StructType>` (all-or-nothing member casts) plus deferred `EndOfEngineInit` registration of the equivalent descriptor with `TryCast` wired in as the registry's native matcher. `USTRUCT`/`UPROPERTY` on the struct is optional (add it only for BP visibility). Max 8 features per archetype.

### DebugFeatureFlags cache

A per-registry bit table — one `uint64` row per entity index — maintained by EnTT `on_construct`/`on_destroy` sinks on each registered feature's MARKER fragment (the feature's stable membership anchor — its primary state fragment, e.g. `FFragment_Timer`; never a request/transient tag). Rows self-correct on entity destruction because a feature's `on_destroy` fires for fragment removal AND entity destruction alike. Zero cost until `Enable()` connects the sinks (the debugger opening); consumers then get O(1) per-entity feature queries and archetype matching compiles to `(bits & required) == required`. Feature→fragment registration is deliberately NOT in CkEcs (it must not see T4 feature modules): consumers that link the fragment types call `RegisterFlag<TFragment>(FeatureId)` at startup, BEFORE `Enable()`.

---

## Context ownership

Every entity has an optional context owner — another entity that "owns" it for scoping purposes (e.g., an ability's entity is owned by the character entity).

```cpp
UCk_Utils_ContextOwner_UE::Get_ContextOwner(InHandle)          // -> FCk_Handle
UCk_Utils_ContextOwner_UE::Request_Override(InEntity, InOwner) // change owner
UCk_Utils_ContextOwner_UE::Request_OverrideToSelf(InEntity)    // self-owned
```

Access pattern from EntityScript:

```cpp
auto SelfHandle  = Get_AssociatedEntity();               // on the EntityScript
auto OwnerHandle = UCk_Utils_ContextOwner_UE::Get_ContextOwner(SelfHandle);
```

(Root `CLAUDE.md` section 9 shows `ck::SelfEntity(this)` / `ck::GetOwnerEntity()` as shorthand — use the above UCk_Utils pattern if you can't find those symbols.)

---

## Retained UObject context

`UCk_Utils_ContextReceiver_UE::TryInjectContextIntoObject` follows normal injection semantics: a receiver already
holding the same entity coalesces the request. `RefreshContextIntoObject` is the C++ rebuild-completion path; it
clears and re-injects every receiver on one retained object so dependent presentation can rebuild even when the root
entity is unchanged. Keep refresh ownership explicit and narrow. UI traversal policy remains in CkUI rather than this
reflection utility.

---

## Networking / replication

Replication fragments and the Iris driver live in `Net/`. `CkNet_Fragment_Data.h` declares the replication enum and per-entity net config. `FFragment_Net_Current` holds authority/client flags. A separate processor (`Scheduler/`) orders net processors relative to gameplay processors.

Flag: `ECk_Replication` — set per-EntityScript's `_Replication` property. Defaults to `Replicates`.

Gate a processor by net mode with the `NetModeRequirement` trait, read in `Scheduler/CkProcessorTraits.inl.h`:
`static constexpr auto NetModeRequirement = ECk_ProcessorNetModeRequirement::AuthorityOnly;` (`All`, `CosmeticOnly`,
`AuthorityOnly`, `ClientOnly`; the enum is in `Processor/CkProcessor_NetModePolicy.h`).

### Published lifetime owner

The wire can only name an entity that has a replication driver, so the owner a client builds a replicated entity
under is `UCk_Utils_EntityReplicationDriver_UE::Get_PublishedOwningEntityDriver`: the driver of the nearest
driver-bearing entity on its CURRENT lifetime chain, excluding itself, or its own driver for "world" (the client uses
the transient entity). All three establishment paths (`Request_TryBuildAndReplicate`, `Request_TryReplicateExisting`,
`Request_Replicate`) write it, and the EntityScript replicate processor resolves it when it writes, not when the
entity was spawned. A client's lifetime owner is therefore the nearest REPLICATED ancestor and can differ from the
server's exact owner (an item under the player, not under the driverless inventory entity); code that needs the exact
parent on a client must read the feature's own replicated data.

On the host, `Request_TransferLifetimeOwner` ends by calling `Request_PublishLifetimeOwner` (skipped when the entity or
the new owner is being destroyed). It rewrites `_OwningEntityDriver` on the moved entity's driver, or on each first
driver-bearing descendant when it has none, and when `_IsOwningEntityDriverDependentOnThis` was set it clears it and
lowers the previous owner's expected dependent count only where the child was counted there: always for an
EntityScript (the bump taken while that owner was JustCreated), and for a Generic child only once the previous owner
had published its own data (its establishment walk). A client OnRep after construction (the driver's explicit
constructed state, `_ReplicationDataKind`) first reconciles its synced count, decrementing the owner it incremented
if the flag is now clear or the published owner changed (including an A -> B -> A change coalesced on the wire), and
then follows the published owner with `Request_TransferLifetimeOwner`; a null or not-yet-present owner is
unresolved, never the world, and the entity keeps its owner. If the lowered expected count reaches a client before
the child's rewrite, the previous owner's replication-complete can fire one dependent early. The re-parent path also
counts a child that is still flagged dependent on an owner driver it is not yet counted on, so an owner whose driver
was re-created (its host Actor returned to relevancy while a pinned child survived) still reaches replication-complete;
all three counting sites share one idempotent add (`DoTryAdd_SyncedDependentOf`).

A null owner at a driver's FIRST notify is an ordinary arrival order (the owner can be hosted on another root): the
driver waits without constructing and relies on Iris notifying again when the reference maps. The first wait logs
once at `Log`; there is no stall watchdog for it yet.

A replica never constructs, and never re-parents, under an owner driver that has not committed on this client
(`_ReplicationDataKind` still `None`). That owner's constructor-made entity has no lifetime owner yet, and an owner
hosted on another root can be notified after its child: a child set up under it ensured in `Get_LifetimeOwner` once
per construction script and was left with no ContextOwner (BusterBlock #3276, 2026-12-18). The child parks on the
owner (`_PendingChildEntityConstructions`, one list for all three notifies) and logs once per wait at `Log` with the
reason the owner is held. The owner resumes the children still parked on it at the end of its own notify, after it
has its lifetime owner, not from `DoCommit_Construction`, which runs before that. A resumed child re-runs the notify
it parked from, so every guard is read again; a committed child re-runs the re-parent. A park ends when the child
commits, re-parents, or its owner becomes unresolved (the null-owner wait above takes over). A child still parked
after 10 s is reported once at `Warning` by `FProcessor_ReplicationDriver_ReportOwnerCommitWait` (ClientOnly, counts
`DeltaT`), naming the owner and why it is held, and keeps waiting; the same pass ensures and resumes a child whose
owner committed without resuming it. Rows: the `OwnerCommitOrder` spec in CkTests. The ability notify shares the
code and has no row.

### Pinned replication host

A driver is a subobject of one Actor, chosen when the driver is created, and it stays there when the entity later
moves to another lifetime owner: destroying or culling that Actor takes the entity away from clients while the host
keeps it. `UCk_Utils_Net_UE::Request_PinReplicationHost(Entity, Actor)`, called before the entity's driver exists,
names the host Actor; the driver add resolves the nearest pin or bridged entity up the lifetime chain, so the entity's
children land on the same Actor. `Request_TryBuildAndReplicate` asks one optional registered provider
(`ck::replication_host::Register`, given the owner and the construction specs) for a host on the host machine and pins
a non-null answer of the owner's World; no provider and no pin keep the owner-derived host. The provider is asked
whatever the owner's replication is: an entity pinned under an owner that does not replicate is `Replicates` on that
host, so an entity built under a host-only owner (an item cut in an NPC's inventory) still reaches clients when it
later moves into a replicated container. Its driver names itself as owning driver while no ancestor replicates, and a
client parks it under the transient entity. No host returned, or a pin the request refuses, keeps the owner's
replication. `ck::replication_host::Exchange` swaps the provider and returns the previous one, for a test that
restores it. On a listen or dedicated
server, `UCk_EcsWorld_Subsystem_UE` ensures once per destroyed Actor that still hosts registered drivers of live
entities outside its own entity subtree, naming the count and the first entity and class: clients lose those entities
while the host keeps them. Rows: `Ck.EntityLifetime.Net.DestroyHostActor_ForeignMemberEnsures` and the
`PinnedDependentRecount` spec in CkTests.

### Messages on an entity's own driver (`ck::entity_relay`)

`UCk_Fragment_EntityReplicationDriver_Rep::Multicast_RelayToEntity[_Reliable]` carries one `FInstancedStruct` to
every machine that has the entity's driver. An RPC on an object cannot run on a client before that object exists
there, so the message cannot arrive before the entity's replica, which a shared relay actor cannot promise. A module
registers one handler per message struct at startup (`ck::entity_relay::Register`, a second registration for the
same struct ensures and keeps the first) and removes it at shutdown. The sender calls `Get_Target(Entity)` and
branches on its route: `NoDriver` (no driver, or the net driver is not Iris), `DriverNotReplicating` (the driver is
not registered with the replication system yet) and `Driver`, the only route on which the multicast may be called.
On receipt the driver looks the handler up by the message's struct and calls it with its entity; a message with no
handler, or on a driver without an entity, is dropped with a Warning. First consumer: CkCue
(`CkCue/Claude.md` section Transport).

### Replicated fragment containers — deferred dispatch

Server-side writes go through `UCk_Utils_Net_UE::TryAddContainerFragment` / `TryUpdateContainerFragment` (host-gated) into a FastArray on the entity's `UCk_Fragment_EntityReplicationDriver_Rep`. Client-side application is fully deferred:

1. **Net receive and driver link are pure bookkeeping.** `PostReplicatedAdd/Change` and `PostLink` only mark entries pending and tag the associated entity with `ck::FTag_RepFragments_PendingApply`; `PreReplicatedRemove` queues the removed entry. No handler runs inline during net receive.
2. **One dispatch site.** `FProcessor_ReplicatedFragments_Dispatch` (`FGroup_DeferredApply`, ClientOnly — moved there in Phase 2 from `FGroup_Gameplay_Script`) drains pending entries each tick by resolving `FCk_PersistenceHandlerRegistry` handlers. It skips entities tagged `FTag_EntityScript_ConstructedThisFrame` (so a just-composed entity's pending Setup drains first, no stomp); the sibling `FProcessor_Hydration_Dispatch` runs last in the group and clears that tag. `FProcessor_ReplicationDriver_FireOnDependentReplicationComplete` fire-gates the completion signal on any undrained replicated fragment across the lifetime-dependents tree.
3. **The handler contract is `NetApply(Entity, New, TOptional Old) -> Applied | NotReady`** (plus optional `NetRemove`), with a load-path twin `HydrationApply` of the same signature. `Old` is unset on the first application and otherwise holds the last APPLIED data — coalesced receives diff against what was actually applied (the load path never coalesces, so `HydrationApply`'s `Old` is always unset). Return `NotReady` while the targeted feature is not composed yet; the dispatcher retries each tick and, past a timeout (5s dev / 2s shipping), drops the entry with an ensure naming the type and entity. On the net path each drop also logs a `[RepFragmentDrop]` line at `Display` with a running count, at most 5 per fragment type per minute in one world, because a Shipping log prints the ensure once. A handler may also give `DescribeNotReady(Entity, New) -> FString`, read-only, which that net ensure prints as what the apply was waiting on. A feature composed on a client after the drop calls `UCk_Utils_Net_UE::TryReapplyContainerFragment<T>(Entity)` to make the received entry pending again (no-op on a host, a listen server and standalone included, or without an entry). Never compose the feature from inside `NetApply`/`HydrationApply` — composition belongs to construction / OnConstructed.

Registration lives in the feature's `_Fragment.cpp` on `FCk_PersistenceHandlerRegistry` (`CkEcs/Persistence/CkPersistenceHandlerRegistry.h`) — **prefer a named participation shape** (`Register_NetOnly` / `Register_SaveOnly` / `Register_NetAndSave_SharedApply` / `Register_NetAndSave_SplitApply`) over hand-building an `FHandler`. Each takes a **designated-init args struct** so every lambda is labeled at the call site (`.Produce =`, `.NetApply =`, `.HydrationApply =`), with required slots compile-enforced (an omitted required lambda does not compile). The primitives `RegisterLazyTyped<T>` / `RegisterLazy` / `RegisterFallback` (the last for runtime-typed payloads, e.g. dynamic fragments) are the low-level surface those forms wrap. The reference handler is Team (`CkRelationship/Team/CkTeam_Fragment.cpp`, `Register_NetAndSave_SharedApply<FCk_RepData_Team>`): `Has` check → `NotReady`, else assign → `Applied`. Save/load authoring recipe: [`../CkSnapshot/Claude.md`](../CkSnapshot/Claude.md).

### Two-signal client lifecycle contract

- **`OnConstructed`** (entity script) — the entity is COMPOSED. Replicated container values are NOT applied yet (the dispatcher runs after FinishConstruction in the same frame). Compose features here; do not read replicated values (team, attributes, SM state).
- **`OnReplicationComplete`** (`UCk_Utils_EntityReplicationDriver_UE::Promise_OnReplicationComplete`) — replicated values are applied. The dispatcher's group (`FGroup_DeferredApply`) precedes `FGroup_Replication`, where `FProcessor_ReplicationDriver_FireOnDependentReplicationComplete` broadcasts — so by the time the callback runs, the initial container data has been dispatched. Read replicated values here. The promise fires retroactively if bound late (payload-in-flight semantics).

Pinned by `Ck.Attribute.Net.Values_AppliedBefore_OnReplicationComplete`, `Float_InitialBakedValue_Replicates`, and `Float_PreComposition_StashedValue_Applies` in CkTests.

The **load path has the same split**, and its first half is the same statement: `DoConstruct` and `DoBeginPlay` observe **construct defaults**. A snapshot load hydrates a restored entity long after both have run, and neither is held for it — holding `DoBeginPlay` would deadlock every feature that composes a child or spawns from it. Restored values are observable in a quarantine-gated **Setup** processor, which the load provably cannot run early.

Its second half is **`UCk_Utils_Snapshot_UE::Promise_OnHydrated`** — the load-path twin of `Promise_OnReplicationComplete`, for a consumer that has no Setup processor to read from. It fires once per entity, at the load's global quarantine lift, so a callback may read its own entity and every sibling the same load restored; and it fires immediately when nothing is pending for that handle (a fresh spawn, a client, no load in flight, a bind made after the lift). The signal underneath is `ck::UUtils_Signal_Hydration_OnHydrated` (`CkEcs/Persistence/CkPersistenceHydration.h`); its per-TYPE sibling `Hydration_OnTypeHydrated` carries "this fragment type was hydrated" and is what a load broadcasts instead of `OnRepNotify`.

| | Composed, values NOT applied | Values applied |
|---|---|---|
| net | `OnConstructed` | `Promise_OnReplicationComplete` |
| load | `DoConstruct` / `DoBeginPlay` | quarantine-gated `Setup`, or `Promise_OnHydrated` |

Pinned by `Ck.Snapshot.Ordering.BeginPlayObservesConstructDefaults` and `Ck.Snapshot.Ordering.OnHydratedFiresAfterAllPayloads`.

### Actor entities

An Actor gets its entity through one door, the Ck Entity Bridge (`CkEcs/EntityBridge/`): the component
`UCk_EntityBridge_ActorComponent_UE`, the fragment `ck::FFragment_EntityBridge` (holds only the bridge; its
`Get_Actor()` is the bridge's owner) and the outside-in utils `UCk_Utils_EntityBridge_UE` (AngelScript
`utils_entity_bridge::`). Authoring rules:

1. To give an Actor an entity: add `UCk_EntityBridge_ActorComponent_UE`, write a script class deriving from
   `UCk_EntityScript_WithActor_UE` (CkEcsExt; an Actor whose entity composes nothing requests that class itself), and call `Request_SpawnLinkedEntity(Class)` (or
   `Request_SpawnLinkedEntity_WithParams(Class, FInstancedStruct)`) once, from `BeginPlay` or any time later, on
   every machine. Nothing else links an Actor to an entity: the spawn processor refuses an actor-bound script
   (`Get_IsActorBound()`) that did not come through a bridge, `Request_SpawnEntity` and `Add` refuse one up front
   (before the caller's entity is touched), and a bridge refuses a script that is not actor-bound. An Actor has one
   bridge: a request on an Actor carrying two is refused. The entity is linked only once its script object exists, so
   a spawn whose script cannot be created (an exhausted pool) links nothing and the bridge accepts a new request.
2. The script's `DoConstruct` composes the entity. It runs on every machine that has the entity. It reaches its
   Actor with `DoGet_Actor()`; the Actor is resolved from the link in `Construct`, it is not a spawn param.
3. `Promise_OnEntityReady`: cache the handle, bind signals, read replicated state, show UI. Do not add features to
   the entity from it: on a client replica Ready waits for replicated values, and those wait for the feature they
   belong to, so a feature added there would stall the entity (composition belongs in `DoConstruct`, rule 2).
4. An Actor entity replicates when the Actor replicates and the script's `_Replication` is `Replicates` (the
   default). For a local entity on a replicated Actor, set `_Replication = ECk_Replication::DoesNotReplicate` on
   the script.
5. A value clients need at construction travels in spawn params (the authority's copy is the one clients receive)
   or is a replicated Actor property. A generated params struct is passed as `FInstancedStruct::Make(X::Params(...))`.
6. Another Actor's entity: `UCk_Utils_EntityBridge_UE::Promise_OnEntityReady(OtherActor, Delegate)`. The other
   Actor must have a bridge; promising on an Actor without one is an ensure.

The promise fires once per machine, immediately when bound after the fact, and is discarded with the Actor. What
each machine sees:

| Machine | `Promise_OnEntityReady` |
|---|---|
| Host / standalone | After the script's `BeginPlay`. |
| Client replica | Script `BeginPlay` + `OnReplicationComplete`, whichever is later. |
| Client, local entity | After the script's `BeginPlay`. |

It runs synchronously inside the processor that reaches the moment. A script whose `Construct` returns
`Continue` and never calls `DoFinishConstruction` never reaches `BeginPlay`, so its Actor is never Ready;
`ck.EntityBridge.DumpNotReady` logs every bridge in a game world whose entity is not Ready, with its
`ECk_EntityBridge_State` (`NotRequested`, `AwaitingSpawn`, `AwaitingReplica`, `Linked`, `Ready`) and construction
stage. `AwaitingSpawn` is this machine's own queued spawn (the authority, or a local entity); `AwaitingReplica` is a
client waiting for the authority's entity. The state is per machine; the bridge does not replicate.
For a poll, `Get_HasEntity` means linked and `Get_IsEntityReady` means Ready; a poll that must not wait on
anything a load freezes reads `Get_HasEntity`. `Promise_OnEntityLinked` (C++ only, framework-internal) fires at
the link itself, before the script's `Construct`, for code that must stamp the entity before anything observes it.
When the entity dies first, `ck::FProcessor_EntityBridge_Destroy` destroys its Actor, so a bridge never outlives
its entity in normal play. Under the `Teardown` hold it leaves the Actor alone: the world disposes of its own
Actors, and seamless travel carries some of them (GameState, PlayerControllers, PlayerStates) into the next world.

**Replication.** An Actor entity replicates when its Actor replicates AND its script's `_Replication` is
`Replicates`; the bridge makes that decision from the real Actor and writes the entity's net params itself. A
client-authoritative Actor gets a local, non-replicated entity. Clients never request a replicated Actor entity:
on a client the call only moves the bridge to `AwaitingReplica` (its spawn params are discarded), and the replica
links through the driver's bound Actor (the authority sends the Actor in the EntityScript replication data; the
client resolves its bridge and spawns through the same admission gate and `DoLink`). The client's own call may
come before the replica, after it, or never.

**Load.** The request does not consult the snapshot load gate: an Actor that exists gets its entity, also during a
rebuild, and under the `Teardown` hold the call is a quiet no-op. Save keys and spawn intents are stamped by the
script's `Construct`, so the `BeginPlay` a load re-runs on a level Actor gives the loader the fresh entity it maps
the saved row onto.

**Host collapse is mandatory, not an optimisation.** `DoGet_ShouldDeferUntilReplicationComplete` must NOT defer on the host: replicated values are written locally there, so there is nothing to await and OnReplicationComplete timing is purely a client-convergence concern. Deferring anyway coupled every authority-side consumer (e.g. a HUD's context injection) to the fire processor's schedule, which a v3 load starves for the restored pawn — its OnReplicationComplete never re-fires in the loaded world, so the promise hung forever awaiting a signal with nothing left to signal. Netmode gotcha: gate with `Get_IsEntityNetMode_Host`, NOT `Get_HasAuthority` (which admits clients).

### EntityScript replication pipeline

**Server:** `Request_SpawnEntity` → `Request_CreateEntity(Owner)` → SpawnProcessor (the ReplicationDriver is created pre-Construct, `Construct()` fires, and `FRequest_EntityScript_Replicate` is added on a host) → ReplicateProcessor populates the driver's replicated properties and marks them dirty. An Actor entity enters through `Request_SpawnLinkedEntity` instead, which creates the entity and writes its net params (§ Actor entities); the SpawnProcessor links it to its Actor before adding the driver, and `Request_Replicate` sends the bound Actor with the EntityScript replication data.

**Wire:** `UCk_Fragment_EntityReplicationDriver_Rep` is a replicated UObject registered via `AddReplicatedSubObject()` as a sub-object of the outermost remote-authority Actor of the nearest bridged entity in its ownership chain.

**Client (actorless scripts only; an Actor entity links through its bridge, § Actor entities):** the spawn call detects Replicated + Client net mode, creates a PENDING entity on the owner and returns a PendingEntityScript handle the caller binds `Promise_OnConstructed()` to. On receive, `OnRep_ReplicationData_EntityScript()` picks the lifetime owner (self-referencing → the transient entity, otherwise the replicated parent), adds `TWeakObjectPtr<UWorld>` directly (the ownership chain may not resolve to a World yet) and calls `UCk_Utils_EntityScript_UE::Add()`. The client SpawnProcessor then runs with the replication block skipped, and the FinishConstruction processor broadcasts OnConstructed on the real entity, checks the lifetime owner for `FFragment_PendingReplication`, consumes the matching pending entity (FIFO by class), re-broadcasts OnConstructed on it with the real handle as payload, and destroys it.

- **Matching is within replication precision, not bit equality.** A spawn param the client derives from replicated inputs (a shelf transform composed from its replicated gondola's) and the authority's value after its own trip through Iris differ in the last bits: `FUnitQuatNetSerializer` rebuilds W from X/Y/Z, measured at 2-3e-16 on a quaternion component. `Get_AreSpawnParamsMatching` compares through `UCk_Utils_Reflection_UE::Get_ArePropertyValuesNearlyEqual` at `UE_KINDA_SMALL_NUMBER`: floats nearly equal, `FVector`/`FQuat` (sign-insensitive)/`FRotator`/`FTransform` through their tolerant `Equals`, other structs without a native `Identical` and arrays element-wise, everything else exactly. A value a quantizing type carries (`FVector_NetQuantize`) is still compared exactly and can still miss.
- **Inside the callback the payload is the REAL entity, not the one the spawner was handed.** A consumer that keyed per-spawn data on `Get_EntityUnderConstruction()` looks it up with `UCk_Utils_PendingEntityScript_UE::Get_PendingHandle_ForConstructed(InConstructed)`: the matched pending entity on a client (read from `FFragment_EntityScript_MatchedPendingEntity`, stamped only for the re-broadcast), the entity itself elsewhere.
- **A failed match is reported, not waited on forever.** When `FProcessor_EntityScript_PendingReplicationRetry` gives up (10s, 2s Shipping) and the lifetime owner still holds pending spawns of the class, it warns once per owner and class, naming the owner, class and each pending spawn's first differing param with both values. It is a Warning rather than an ensure only because BusterBlock had known failed matches (spawner-injected values that never reached a client, multiplayer follow-up 38); archetype spawns now send their spawn params (below), and that the known failures are gone is not yet confirmed. With no pending spawn of the class it is the ordinary unpredicted spawn and logs at `Verbose`. Pending entities are not destroyed and the promises are not failed there: `Promise_OnConstructed` has no failure channel.

**An archetype spawn sends the archetype's spawn params.** A client rebuilds a replicated script from its class default plus the spawn params, never from the archetype the authority spawned (a placed `ACk_EntitySpawner_UE`'s instanced script, an editor-built archetype). So `Request_SpawnEntity_Archetype`, called with no params for a `Replicates`, per-entity-instanced archetype outside the editor preview, derives them on the host and in standalone alike: it finds the class's generated params struct by path (`/Script/Angelscript.<ClassName>_SpawnParams`, walking up past Blueprint classes to the nearest code ancestor) and copies each member the struct names from the archetype, strong object members into the struct's weak fields. Explicit params are never replaced, and a `NotInstanced` script is never derived. Nothing is sent, and the archetype spawn behaves as before, when the class has no struct, when the struct cannot be retained (`ck::Analyze_UntracedStructSafety`), when a member it names has another type on the script (a stale generated struct), or when any object it would carry is not `IsSupportedForNetworking` (all or nothing: a partial struct would replace a working class default with null). Every case that sends nothing, and every instance-edited member the struct does not carry, is reported once per class and member per world, at `Warning`, only on a listen or dedicated server (the latch lives in the registry ctx, `FCtx_EntityScript_ArchetypeSpawnParamsReports`); the instance-edit report reads property metadata, so it runs in editor builds only. `ACk_EntitySpawner_UE::CheckForErrors` raises the same instance-edit report as a Map Check warning. A member that a feature carries by its own replicated state, or that is host-only by design, opts out with `meta = (CkNotSpawnParam)`.

**Link the Actor BEFORE any path that can add a driver.** A ReplicationDriver's Outer is chain-walked to a replicated actor AT ADD TIME, so a driver added before this entity owned an actor would be Outer'd to an ancestor's actor. The spawn processor's admission gate links an Actor entity (`DoLink`) before its pre-Construct `TryAdd`, so the order holds by construction. The client receive path still uses pending-entity matching for actorless scripts; an Actor entity never does (`FProcessor_EntityScript_FinishConstruction` returns before the pending-replication block for a bridged entity).

### Replicated-object strong ownership

`FCk_ReplicatedObjects` is the GC anchor for its replicated objects, mirroring how `FFragment_EntityScript` owns its `UCk_EntityScript_UE`. The actor's `FSubObjectRegistry` holds them weakly (`UE_NET_SUBOBJECTLIST_WEAKPTR`) and the entity-fragment back-ref is GC-untraced, so without the strong ref GC reclaims the object whenever there is no active netdriver+channels (standalone / `-nullrhi`), cascading `Request_DestroyEntity` into actor teardown. It is not a UPROPERTY because `TStrongObjectPtr` is not UHT-reflectable; the wire format (`FCk_EntityReplicationDriver_ReplicateObjects_Data::_Objects`) stays weak and converts at the boundary via `ToWeak`/`ToStrong`.

### Replication-driver failure modes worth naming

1. **Driver constructed with no UWorld.** `UCk_Fragment_EntityReplicationDriver_Rep::_AssociatedEntity` is created ONLY in the constructor, so a driver built on a client before its outer Actor had a UWorld stays permanently invalid: it can never commit, so every child driver naming it as owner stays parked on it (`_PendingChildEntityConstructions`) for good. Symptom: a silently-missing replicated subtree followed ~10s later by PendingReplicationRetry timeouts. Investigated 2026-06 — never reproduced across same-actor + cross-actor burst stress (see the EntityReplicationDriver.Net tests). The three OnRep sites for an owner WITHOUT an entity therefore warn rather than treating the state as a wait. An owner that has its entity and has not committed yet is the ordinary wait (§ Published lifetime owner).
2. **OnReplicationComplete fire-gate stall.** The dispatcher's 5s dev / 2s shipping timeout only bounds entries some dispatcher on this net mode actually drains. An entry NOTHING drains (e.g. `FTag_RepFragments_PendingApply` stamped on a world whose ClientOnly dispatcher never runs) held the gate FOREVER and silently hung every OnReplicationComplete consumer, including a client replica's `Promise_OnEntityReady` — found via the post-v3-load HUD hang, 2026-07-14. `FFragment_RepDriver_FireGateStall` now accumulates the held time and, past 10s, ensures naming the blocking entity.

### Net ↔ Persistence split

The load-path hydration dispatcher (`FProcessor_Hydration_Dispatch`) and `ck::persistence_apply::ApplyOne` were split out of `Net/ReplicatedFragmentContainer/` into `CkEcs/Persistence/`. `Net/` keeps ONLY the net-side `FProcessor_ReplicatedFragments_Dispatch`; the hydration dispatcher forward-declares it and `RunAfter`s it (scheduling-order dependency only). **Net → Persistence is the only permitted dependency direction.** `ck::PendingApplyTimeoutSeconds` is defined in `CkPersistenceHydration_Processor.h` so one header definition serves both dispatcher TUs (unity-build safe); it mirrors the EntityScript pending-replication timeout.

Scheduling contract: `FProcessor_ReplicatedFragments_Dispatch` lives in `FGroup_DeferredApply`, which runs after `FGroup_Gameplay_Script` (home of `FProcessor_EntityScript_FinishConstruction`), so OnConstructed-driven composition exists before the first dispatch — no per-processor `RunAfter` needed. `FGroup_DeferredApply` precedes `FGroup_Replication` globally, so applied values are visible before `FProcessor_ReplicationDriver_FireOnDependentReplicationComplete` broadcasts in the same frame (fire-gating additionally waits on the drain).

### Participation-shape design notes

- `SharedApply` / `SplitApply` are two distinct names rather than an overload set: the variants differ only by which lambdas they carry, which would make overload resolution on the args struct fragile.
- `FRequired*` wrappers are implicitly constructible from any compatible callable (raw lambda, `FApplyFn`/`FProduceFn`, or a named local) as a single user-defined conversion. Optional `NetRemove` defaults to an empty `TFunction`; a save-only handler's args struct cannot even name `.NetApply`.
- A `Produce` with no `HydrationApply` is excluded from `Get_SaveHandlerTypes` (the registration ensure has already fired), keeping the save free of state that could never load back. The capture writes one payload per (entity, type).

---

## Production preview worlds

An editor tool can run the production ECS and Jolt pipelines in a preview scene. Create the world as
`EWorldType::GamePreview` with `InitWorld` skipped, call `UCk_EcsWorld_Subsystem_UE::Mark_ProductionPreviewWorld(World)`,
then initialize it. The mark is a tag on the world's `AWorldSettings`; `Is_ProductionPreviewWorld` reads it.
`UCk_EcsWorld_Subsystem_UE` and the CkJolt subsystem create themselves in a `GamePreview` world only when it is
marked; every other world type keeps the existing Game/PIE policy. `Mark_ProductionPreviewWorld` returns `false` for
a world that is not `GamePreview`, is already initialized, or has no world settings.

## Anti-patterns

1. **Don't put game logic outside processors.** Timers, attribute math, state transitions — all belong in `ForEachEntity`.
2. **Don't hold `FCk_Entity` in fragments or outside the processor tick.** Always store `FCk_Handle` or `FCk_Handle_TypeSafe`. Raw entities are invalidated on entity destruction.
3. **Don't call `ck::IsValid` with UE's `IsValid`.** Handle validators are registered in `CkEcs`; only `ck::IsValid` routes to them.
4. **Don't destroy components or fragments in `ForEachEntity`.** Use the EndPlay processor pattern.
5. **Don't ignore deferred creation.** Entity creation inside `ForEachEntity` must use the deferred API (`DeferredEntity/`), not synchronous spawn — the registry is locked during iteration.
6. **Don't put TypeSafe handle declarations in `_Fragment.h`.** They belong in `_Fragment_Data.h` to avoid UHT circular dependency issues.

---

## See also
- `CkEcsExt/Claude.md` — higher-level ECS utilities (EntityHolder, SceneNode, Transform helpers, EntityScript extensions).
- `CkRecord/Claude.md` — entity-to-entity parent/child record system.
- `CkProvider/Claude.md` — data-asset-driven value providers.
- `CkLabel/Claude.md` — per-entity named label fragments.
- `CkCore/Claude.md` — the Validation, Ensure, Format, Chrono, and Time utilities used throughout processors.
- Root `/Source/CLAUDE.md` section 9 "ECS Framework Patterns" — naming conventions and signal binding boilerplate.
