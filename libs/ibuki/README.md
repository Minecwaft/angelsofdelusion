# Ibuki · math, transforms, collision and spatial indexes (Hoshino only)

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Vector, quaternion, basis, angle wrap | [1](#1-partitions) `:math` `vec3` · `quat` · `axis_angle` · `shortest_arc` |
| Interpolated pose, 3x4 matrix, batch of 16 | [1](#1-partitions) `:affine` `interpolate` · `:affine16` `expand16` |
| Overlap, crowd push, rewind hitboxes | [1](#1-partitions) `:collision` `overlaps3` · `separation` · `hitbox_history` |
| Grid or hash spatial index | [1](#1-partitions) `:spatial` `PackedGrid` · `SpatialHashGrid` · `SpatialHashGrid3D` |
| Replaying original game arithmetic | [2](#2-rules) written float order |
| Paths, flow fields, spatial hash | [3](#3-navigation) `GridPathfinder` · `FlowFieldGrid` · `ParallelFields` |
| Detour navmesh, moving obstacles | [4](#4-navmesh-miyako_navmesh) `nav_mesh` · `nav_world` |

## 1. Partitions

| Partition | Contents |
|---|---|
| `:math` | `vec3` (`hoshino::wire_record`) · `quat` · `mul` · `axis_angle` · `basis3::from_zyx` · `wrap_degrees` · `shortest_arc` |
| `:affine` | `affine::pose` · `expand` · `interpolate` (short-arc nlerp → 3x4 row-major) |
| `:affine16` | `affine::expand16`: 16 interpolations per AVX-512 pass over SoA `columns` · checked against scalar `interpolate` by Aria tests and bench |
| `:collision` | `separation` (Q8 crowd push) · `overlaps3` (X sweep) · `bounds3` · `capsule3` · `hitbox_history` |
| `:spatial` | `PackedGrid` (bounded 2D/3D) · `SpatialHashGrid3D` (unbounded integer) · `SpatialHashGrid` (float 2D, slab columns) · `GridCoord` · `cell_hash` |

## 2. Rules

- Written float operation order, no reassociation → identical bits when replaying original arithmetic · angles in radians, titles convert at the boundary:
  `return ibuki::axis_angle(axis, degrees * std::bit_cast<float>(0x3c8efa35u));` (Mojo's single-precision factor)
- Containers take any id modelling `ibuki::entity_id` (`index()`, `generation()`, `is_null()`, ordering) · failures are `ibuki::error`
- `ibuki::SpatialHashGrid<reisa::entity,4096>::open(4.f)??` · Miyako re-exports under old names (`miyako::SpatialHashGrid<N>`, `miyako::bounds3`)
- Depends only on Hoshino, so Aria, Reisa, Miyako and titles import it without importing each other · shared from its first consumer

Build · test: `cmake --build --preset ibuki-tests` · `ctest --preset ibuki`

## 3. Navigation

| Type | Rule |
|---|---|
| `SpatialHashGrid` + packed grids, `separation`, `overlaps3`, `hitbox_history` | caller-supplied entity key · slot coords in `grid.points[i]` (16-byte record) · cell extent at `open()` · `clear()` resets bounds · never rely on callback order for ties |
| `GridPathfinder` | writes into a caller buffer · `find_stamped` for repeated short searches with one value-initialized `stamps` per concurrent search (two 32-bit generations per cell) · regular search clears work arrays each time |
| `PackedGrid<Id,2>` · `PackedGrid<Id,3>` | stable insertion order · integer positions, min corner, positive cell width · budget offsets and cursors for every cell + row capacity · prefer projected XY + exact XYZ filter; stacked cells only for dense vertical overlap · compare rebuild + query at real radius and population |
| `FlowFieldGrid` | deterministic weighted Dijkstra, double-buffered · `miyako::steer_flow` AVX-512 gather · `rebuild_bucketed` with `Buckets<MaxCost>` · check `sample`/`miyako::steer_flow` results; mismatched spans → `invalid_argument` before writes |
| `ParallelFields<Grid,N>` | `stage(index,grid)` on the loader while idle, then a small request · saturated/zero workers → `queue_full` · `publish` at the due tick may be `not_ready`, later `expired`, previous output kept · authority records accepted results + publication ticks, replay consumes them · never poll in a loop on the sim thread · `open(workers, cells_per_tick)`: each due request costs `Grid::cell_count`, excess → `capacity_exhausted`, publication closes admission · `statistics()` diagnostic only |

- `SpatialHashGrid3D` signed positions, fixed resident budget · `PackedGrid` strict bounds by default, `outside::skip` + `skipped()` · separation returns Q8 impulses · `hitbox_history<Ticks,Slots,Shapes,capsule3>` keeps supplied per-actor order

## 4. Navmesh (`MIYAKO_NAVMESH`)

- `nav_mesh` from quantized tile coords, float origin, positive cell scale · one `worker()` query per thread, destroyed before unloading · `set_classes` only at a barrier (mask 0 blocks the face) · partial route ends at the last reachable corridor point: request continuation before treating the goal as reached
- `ibuki.nav` `nav_world<Tiles,Obstacles,Workers>` stays put · `open(tiles, origin, width, cell, max_polys)` (default budget = densest opening tile; `replace` over budget → `capacity_exhausted`) · `Workers` queries reserved per copy, `acquire` never allocates
- Loader: `insert`/`move`/`remove`/`expire`, `replace` tiles (updates border links) · obstacles conservatively block whole faces · stage on the loader, publish at a quiescent barrier · two copies with independent dirty sets · workers pin a copy, compare revisions before accepting results, finish before the world dies · `platforms::next` at docking and again at boarding
