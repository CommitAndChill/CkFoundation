# CkGrid

**Purpose:** 2D spatial grid — grid cell entities forming a grid on a parent entity. Used for inventory grids, tactical maps, tile-based systems.

**Depends on:** `CkCore`, `CkEcs`, `CkEcsExt`, `CkLabel`, `CkLog`, `CkRecord`, `CkSettings`.
**Used by:** `CkInventory` (inventory slot grid).

---

## Key API

- `UCk_Utils_2dGridCell_UE` — add cells, query by grid coordinate, enumerate cells.
- `FCk_Handle_2dGridCell` — handle type for individual grid cells.

---

## Pattern

Create a grid entity on a container (inventory, map), then add rows×cols GridCell entities. Each cell is a Record entry labeled by grid coordinate.

---

## Anti-patterns

Don't flatten the grid into a plain array in a fragment — the Record pattern enables per-cell fragment composition (item stacking, cell states).

---

## Implementation notes

### Occupancy reconcile

The occupancy layer is record-driven: placements live as child entities in the grid's
`FFragment_RecordOf_GridPlacements`, and `FProcessor_2dGridOccupancy_StampCells` reconciles the
cells from that record. It is **dirty-gated** by `FTag_2dGridOccupancy_NeedsStamp` on the grid, and
only a marked grid's record is walked. The valid placement set changes in exactly two ways, and both
mark the grid:

- an add: `Request_AddPlacement` marks it synchronously. Every add path goes through it (`Request_Place`,
  load `HydrationApply`, client `SyncReplication`).
- a removal: a placement stops being valid when it reaches Teardown, whatever destroyed it
  (`Request_RemovePlacement`, the occupant death-watch, a raw `Request_DestroyEntity`).
  `FProcessor_2dGridOccupancy_MarkGridOnPlacementEndPlay` marks its grid in the placement's EndPlay
  window, which is the same tick, before Teardown. CkRecord's reverse-link prune
  (`FProcessor_RecordEntry_Destructor`) runs in that same EndPlay window, so it never changes the set
  of an unmarked grid. The marker reads only the placement's own params, so the two need no ordering.

The un-stamp therefore lands on tick N+1 for a placement destroyed on tick N, as it did when the
processor ran on every grid every tick. StampCells is `SkipPump`, so stamping also keeps its
main-pass-only timing. The marked walk still compares the valid entries with the list the stamps
were built from, and stops when they are equal. All of this is only sound because a placement's cells
are written once, at creation: a move or rotate is a new placement entity. Code that edits
`FFragment_2dGridPlacement_Params` cells in place would never be re-stamped.

The bounded escape is `FProcessor_2dGridOccupancy_AuditStamps`. Every 2 s it runs the same compare on
each unmarked grid. A difference means some path changed the placement set without marking the grid.
It ensures, naming the grid, and re-marks it, so the cells converge on the next tick.

Consequence for readers: the `FTag_2dGridCell_Occupied` stamp and the cell's back-ref lag one
reconcile tick behind a placement's destruction. `Get_PlacementAt` therefore treats a
pending-destroy placement as already gone, and `Get_CanPlace` must query
`UCk_Utils_2dGridOccupancy_UE::Get_OccupantAt` rather than reading the raw `Occupied` tag —
otherwise a same-tick remove + re-place is falsely rejected until the reconcile catches up.

The whole replication path (`MayRequireReplication` dirty tag → authority `Replicate` rebuilds
`FCk_RepData_2dGridPlacements` → client `SyncReplication` diffs current-vs-previous by occupant
identity) mirrors CkInventory's spatial-inventory replication.

### Occupancy persistence

The save/load handlers (`Ck2dGridOccupancy_Fragment.cpp`) are all keyed on the **grid** entity —
that is where the replicated container entry lives — so there is no record indirection between the
payload and the entity it applies to. The load path needs its own `HydrationApply` because the
`SyncReplication` processor is ClientOnly and never runs on the authority host.

`HydrationApply` deliberately does **not** gate on occupant validity. A restored placement's
occupant is deterministically invalid (an unlabeled ConstructSpawned child is save-transient and
comes back as `entt::null`), and `Request_AddPlacement` adds the placement and its Cells regardless
— the Cells are the authoritative data, and an invalid occupant only skips the death-watch. A
`NotReady` gate on the occupant would never flip and would drop the whole payload once the
dispatcher timeout expired.

What survives a load is the placement — grid, anchor, rotation, cells — and
`UCk_Utils_2dGridPlacement_UE::Get_Grid` / `Get_Anchor` / `Get_Rotation` read those back off a live
placement handle (pair them with `UCk_Utils_2dGridOccupancy_UE::Get_PlacementForOccupant` to go
occupant → placement → args). They store nothing; they exist so a consumer whose own DERIVED state is
`Session` — a navmesh cut, a footprint outline — can rebuild it from the placement after a load
instead of re-running the spatial resolve that produced the anchor, which would be a second
implementation of placement math free to drift from this one.

Branch on `Get_Grid` **before** reading anchor or rotation:
those two answer `(0,0)` and `None` for an invalid placement, which is exactly what a real placement at
the grid origin answers. There is no `TryGet` variant on purpose — the grid read already separates
"no placement" from every possible anchor, and a second way to ask one question is how the two drift.

**From AngelScript `Get_Grid` is the only option, not a preference.** `FCk_Handle_2dGridPlacement` is not
a registered script handle type, so script has neither `ck::IsValid` nor `.H()` for it; an invalid
placement reads back an invalid grid, which is what a script consumer branches on.

---

## See also

- `CkInventory/Claude.md` — primary consumer of the grid system.
- `CkRecord/Claude.md` — Record pattern underpinning the grid.
