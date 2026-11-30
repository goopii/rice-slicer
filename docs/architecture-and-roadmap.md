# `rice-slicer` — Architecture & Implementation Roadmap (PrusaSlicer 3.0 Fork)

*Base: `prusa3d/PrusaSlicer` `upstream/master` (`3.0.0-alpha15`, commit `a765244dc`)*
*Branch: `rice-slicer`*

---

## 1. Design Principle: Isolated Core + Surgical Hooks

Because PrusaSlicer 3.0 is actively evolving upstream, we keep `rice-slicer` maintainable by separating our work cleanly:

1. **`src/slic3r-rice-workspace/` (Dedicated C++20 Static Library — Zero GUI Coupling)**
   - Owns the workspace directory model, SQLite index, `inotify` watcher, content-addressed model version store, dual hashing (`file_sha256` + canonical `mesh_hash`), `.3mf` lineage JSON codec, and `.bgcode`/`.gcode` metadata extractor.
   - Fully unit-tested with Catch2 independently of the GUI.
2. **Surgical Hooks into PrusaSlicer 3.0 (`src/slic3r-shared/` & `src/slic3r-app-desktop/`)**
   - `MainFrame.cpp`: Relax `update_min_size()` so narrow/split-screen window widths work comfortably; isolate window title/config directory (`RiceSlicer`).
   - `TopBar.cpp` / `ProjectButton`: Cap tab widths with ellipsis + compact overflow navigation so open tabs never become unreachable at narrow widths.
   - `AbstractRenderLayout.cpp` + `src/slic3r-shared/.../Rice/`: Add the collapsible, resizable Godot/Blender-style **Workspace Explorer + Preview Inspector** sidebar inside PrusaSlicer 3.0's native Yoga `SplitLayout`.
   - `MainFrameDropTarget.cpp`: Route OS file drops by `(x, y)` drop region (Sidebar → ingest into `./models`; Main 3D Plate → ingest into `./models` AND add to active bed).
   - `ProjectSaver.cpp`: When a workspace is configured, replace the OS Save dialog with a name-only prompt that always saves into `<workspace>/projects/<name>.3mf` with embedded `Metadata/rice_slicer.json`.
   - `ExportPathSelect.cpp` / G-code export hook: Default local slice export into `<workspace>/sliced/` and attach lineage metadata linking back to the parent project and models.
   - `3mf.cpp`: Read/write `Metadata/rice_slicer.json` alongside `Metadata/PrusaSlicer3_project.json` on save/load.

---

## 2. Workspace Directory & Data Model

```text
<workspace_root>/             # e.g. /home/malte/3D printing/
├── models/                   # Source meshes (.stl, .step, .obj, .3mf-models) — never mutated
├── projects/                 # Saved .3mf slicer projects (saved by name only)
├── sliced/                   # Exported .bgcode / .gcode files
└── .rice-slicer/
    ├── index.sqlite          # Fast queryable graph + parsed metadata cache
    ├── thumbnails/           # Cached PNG thumbnails keyed by content SHA-256
    └── versions/             # Immutable content-addressed model snapshots (<sha256><ext>)
```

### Core SQLite Tables (`index.sqlite`)
- `models(id, rel_path, current_sha256, current_mesh_hash, current_version, vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, mtime, missing)`
- `model_versions(id, model_id, version_num, file_sha256, mesh_hash, snapshot_rel_path, vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, created_at, note)`
- `projects(id, rel_path, project_uuid, file_sha256, bed_count, printer_name, filament_summary, thumbnail_path, mtime)`
- `project_model_links(project_id, object_id, volume_id, model_id, source_rel_path, imported_file_sha256, imported_mesh_hash, imported_version, is_outdated)`
- `slices(id, rel_path, file_sha256, format, project_id, project_uuid, print_time_sec, material, filament_grams, layer_height, printer_model, thumbnail_path, mtime)`
- `slice_model_links(slice_id, model_id, model_file_sha256)`

---

## 3. Phased Implementation Milestones

### Phase 0: Fork & Baseline Build *(Completed)*
- [x] Fork `prusa3d/PrusaSlicer` `upstream/master` (`3.0.0-alpha15`) on branch `rice-slicer`.
- [x] Complete `deps/build` (with Boost 1.86 CMake 4.x patch) and baseline `build/` compilation of PrusaSlicer 3.0.
- [x] Verify clean launch with an isolated `RiceSlicer` data directory (`~/.config/RiceSlicer`) so existing Flatpak PrusaSlicer configs are untouched.

### Phase 1: Window & Tab Ergonomics + Workspace Foundation *(Completed)*
- [x] Relax `MainFrame::update_min_size()` and Yoga column min-widths for comfortable narrow/tiled widths.
- [x] Fix `TopBar` project tabs overflow (tighter tab padding, UTF-8 ellipsis truncation, and an All Open Projects dropdown menu).
- [x] Implement `src/slic3r-rice-workspace/` core: `WorkspaceConfig`, `WorkspaceIndex` (SQLite), dual hashing (`file_sha256` + canonical `mesh_hash`), `inotify` watcher, automatic version snapshotting (`.rice-slicer/versions/`), `.3mf` & `.bgcode`/`.gcode` metadata/lineage codec, studio isometric `ThumbnailRenderer` + version diff renderer, and Catch2 unit tests.

### Phase 2: Godot/Blender-Style File Explorer Sidebar & Preview Inspector *(Completed)*
- [x] Add collapsible, resizable `RiceWorkspaceSidebar` to `AbstractRenderLayout` (Yoga `SplitLayout`, visible in Prepare & Preview).
- [x] Tabs for **Models**, **Projects**, and **Sliced**, with Grid/List toggle, subdirectory browsing, search filter, and status badges.
- [x] Thumbnail pipeline: embedded PNG extraction for `.3mf`/`.bgcode`/`.gcode` + background z-buffered isometric 3D thumbnail renderer for `.stl`/`.obj` cached in `.rice-slicer/thumbnails/`.
- [x] Dedicated resizable **Preview Panel** showing high-res visual preview + file-specific metadata (print time, material, filament weight, printer, layer height for slices; vertex/triangle count, dimensions, version history for models; linked models & outdated status for projects).

### Phase 3: Drag-and-Drop Ingestion & Opinionated Save/Export *(Completed)*
- [x] Route OS drag-and-drop in `MainFrameDropTarget`:
  - Drop on Sidebar → copy/ingest into `./models` (or `./projects` / `./sliced`), auto-versioning models on overwrite.
  - Drop on Main 3D Plate → copy/ingest into `./models` AND add to active plate.
- [x] Internal drag-and-drop from Sidebar → Main 3D Plate (models onto plate, projects open tab, slices open G-code preview) with live floating drag ghost.
- [x] Replace `ProjectSaver::save_project_as()` with a name-only dialog always saving into `./projects/<name>.3mf` with embedded `Metadata/rice_slicer.json`.
- [x] Default local G-code/bgcode export into `./sliced/` and embed lineage metadata before file move.

### Phase 4: Bidirectional Lineage, Mismatch Detection & Model Version Diffing *(Completed)*
- [x] Bidirectional sidebar highlighting: clicking a project highlights its models & slices; clicking a model highlights dependent projects & slices; clicking a slice highlights its project & models.
- [x] Stale-model detection: detect when `./models/<file>` differs from what a `.3mf` embeds (via SHA-256 and canonical mesh hash) and surface an amber alert + 1-click **"Update Outdated Models (Keep Settings)"** in-place mesh reload (`VolumeReloadLogic::replace_volume_by_ref`).
- [x] Model version browser & visual comparison: inspect `v1/v2/v3` dimensions/triangle counts, toggle an orange-vs-cyan 3D visual diff overlay right in the preview panel, and restore any older version.
