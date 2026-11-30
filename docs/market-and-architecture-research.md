# `rice-slicer` — Market Research, Architectural Starting Point & File Lineage Design

*Date: 2026-11-26*

This document captures primary-source research on existing 3D printing slicers and asset managers, evaluates the architectural starting points for `rice-slicer`, and designs the file-linking, mismatch-detection, and model-versioning system.

---

## 1. Market Research: Does Anything Consolidate This Workflow?

**Short answer: No.** As of late 2026, **no desktop or web slicer combines slicing with a built-in local workspace explorer (models / projects / slices), cross-file lineage highlighting, stale-model detection, and automatic model version retention.**

The market is split into two disconnected categories:

### 1.1 Slicers (Strong Toolpaths, Weak/Absent Local File Management)

| Software | License & Stack | What It Does Well | Why It Falls Short of `rice-slicer`'s Vision |
| :--- | :--- | :--- | :--- |
| **PrusaSlicer 3.0** *(currently `3.0.0-alpha15`, Nov 2026)* | AGPLv3; C++20 (`libslic3r`), **Dear ImGui 1.92 + Meta Yoga** flexbox UI on OpenGL, wxWidgets window/WebKit2GTK host, JSON-based `.3mf` (`Metadata/PrusaSlicer3_project.json`), Lua Plugin API ([prusa3d/PrusaSlicer](https://github.com/prusa3d/PrusaSlicer), [`Plugin_API.md`](https://github.com/prusa3d/PrusaSlicer/blob/master/doc/Plugin_API.md), local Flatpak binary inspection) | Live settings alongside the 3D viewport without difficulty tiers, multi-bed / multi-project tabs, first-class Prusa CORE One / MK4 profiles, `.bgcode`, full `source.filepath` stored in `PrusaSlicer3_project.json`. | Zero local file explorer; high minimum window width; overflowing top tabs at narrow widths; modal OS Save/Open dialogs; "Reload from disk" is manual/passive with no change detection, no project↔model↔slice linking, and no model version archive. Its Lua Plugin API (`project.plugin`) only exposes menu commands and basic form inputs—no custom panels or sidebars. |
| **OrcaSlicer / Bambu Studio** | AGPLv3; C++ (`libslic3r` fork), **wxWidgets + OpenGL** ([SoftFever/OrcaSlicer](https://github.com/SoftFever/OrcaSlicer), [bambulab/BambuStudio](https://github.com/bambulab/BambuStudio)) | Multi-plate `.3mf` project management, in-project object/part tree, calibration tools, printer/device file tabs. | The sidebar only shows objects *inside the currently open project*, not a local filesystem browser. No local `./models` ↔ `./projects` ↔ `./sliced` lineage, no stale-model detection, no model versioning. Legacy wxWidgets UI is rigid at narrow widths. |
| **UltiMaker Cura** | LGPLv3; **Python + Qt/QML (`Uranium`)** frontend + decoupled **C++ (`CuraEngine`)** backend via `libArcus` Protobuf ([Ultimaker/Cura](https://github.com/Ultimaker/Cura)) | Cleanest frontend/backend decoupling among mainstream slicers; plugin ecosystem; enterprise cloud Digital Library. | No local asset explorer or lineage/versioning; weaker Prusa hardware/profile support and not native to Prusa's `.bgcode` workflow. |
| **SuperSlicer / Creality Print / Anycubic Slicer Next / QIDI Studio** | Mostly AGPLv3 PrusaSlicer/OrcaSlicer forks | Vendor integrations, Fluidd/Mainsail printer file tabs (for already-uploaded G-code), cloud portals (Creality Cloud). | Same modal-dialog local file workflow as OrcaSlicer; cloud-centric rather than local-workspace-centric. |
| **ideaMaker / Simplify3D / Lychee Slicer / Chitubox / Elegoo SatelLite / Formlabs PreForm** | Proprietary (free or paid) | ideaMaker Library (cloud profiles), Lychee/Chitubox resin tools, Simplify3D's classic local-only approach. | All rely on external OS dialogs for local STL/project/slice files; none provide a Godot/Blender-style local file browser with cross-file lineage and model versioning. |
| **Kiri:Moto** | MIT; **JavaScript + HTML5/WebGL** client-side engine ([GridSpace/grid-apps](https://github.com/GridSpace/grid-apps)) | Fully modular web-native codebase; easy to customize UI; multi-modal (FDM/SLA/CNC/Laser). | Slicing engine trails PrusaSlicer/OrcaSlicer significantly on modern FDM features (Arachne, organic supports, scarf seams, input shaper, Prusa CORE One profiles, `.bgcode`). |
| **Newer Rust Slicers** *(GladiusSlicer, Mica Slicer, Encrust, Karasu)* | Open-source Rust (`egui`/`wgpu` in resin tools) | Clean modern codebases, memory safety, fast UI toolkits. | Early-stage / niche or SLA-focused; nowhere near production parity with PrusaSlicer 3.0's FDM engine or printer profile ecosystem. |

### 1.2 Companion 3D Asset Managers & Version Tools (Files Without Slicing)

Because slicers ignore local file workflows, a wave of standalone tools emerged to fill parts of the gap:

- **Meshory** ([meshory.com](https://meshory.com)): Fast local-first desktop 3D model manager (STL, 3MF, STEP, archives) with 3D thumbnails and **geometry-aware duplicate detection**. Pure library layer—no slicing.
- **Printventory** ([printventory.com](https://printventory.com)): Open-source local model indexer (read-only over existing folders) with thumbnails, print history, and filament/Spoolman tracking. Still launches external slicers.
- **Manyfold** ([manyfold.app](https://manyfold.app)): Self-hosted web app for organizing and tagging large 3D model libraries (with ActivityPub federation). Server-oriented, not a local slicer workspace.
- **PrintStash** ([printstash.org](https://printstash.org)): Attempts to connect models, sliced G-code revisions, and Klipper/Moonraker print history. Still external to the slicer.
- **3MFControl** ([3mfcontrol.com](https://3mfcontrol.com)): Specialized `.3mf` version control and slicer-settings diffing. Standalone tool outside the slicing loop.

**Market Gap Summary:** Every existing solution forces the exact split-screen workflow Malte hates (a file manager or asset-manager app in one window, a slicer in another). Treating 3D printing like a game engine / 3D studio (**single workspace directory + asset browser + preview inspector + automatic dependency/version graph + integrated slicer**) is genuinely unserved.

---

## 2. Starting Point Analysis: Scratch vs. Fork vs. Hybrid Frontend + Engine

Four concrete architectural paths exist:

### Option A: Build a Slicer Completely from Scratch — **Not Recommended**
- Re-implementing a production-quality FDM slicing engine (robust manifold repair, Arachne variable-width walls, overhang/bridging heuristics, organic tree supports, seam hiding/scarf seams, pressure advance, input-shaper acceleration planning, multi-extruder wipe towers, `.bgcode` Heatshrink/MeatPack compression, plus Prusa CORE One / MK4 profile maintenance) is multi-year computational-geometry R&D.
- **Verdict:** Hard no. It would consume 95% of development time before `rice-slicer` could print as well as PrusaSlicer already does today.

### Option B: Fork **PrusaSlicer 3.0** (`prusa3d/PrusaSlicer` `master`) — **Best if You Want 100% Native Advanced Editing Tools in One Binary**
Primary-source inspection of `prusa3d/PrusaSlicer` (`master` = `3.0.0-alpha15`) and the installed Flatpak binary revealed major advantages over old PrusaSlicer 2.x:
- **Modernized modular layout:** `src/` is now split cleanly into `libslic3r`, `slic3r-domain`, `slic3r-render`, `slic3r-app-cli`, `slic3r-app-desktop`, `slic3r-platform-wx`, etc.
- **Dear ImGui 1.92 + Meta Yoga layout engine** running directly in OpenGL (`slic3r-app-desktop`), rather than legacy wxWidgets controls. That makes building a Godot/Blender-style collapsible left file-explorer sidebar, preview pane, compact tabs, and flexible narrow-window layout dramatically cleaner than in PrusaSlicer 2.x or OrcaSlicer.
- **Instant 100% slicing feature parity:** Paint-on supports, paint-on seams, cut-with-connectors, modifier meshes, negative volumes, live settings beside the model, multi-bed projects, Prusa CORE One / MK4 profiles, `.bgcode`, and `PrusaSlicer3_project.json` all work out of the box.
- **Same OpenGL engine** can render crisp 3D thumbnails for models, projects, and G-code previews natively.
- **AGPLv3 open source:** Prusa explicitly kept 3.0 AGPLv3.

**Tradeoffs / Risks:**
- **Heavy C++20 build & dependency chain:** Per [`doc/Build.md`](https://github.com/prusa3d/PrusaSlicer/blob/master/doc/Build.md), building `deps/` (Boost, CGAL, OCCT, OpenVDB, TBB, wxWidgets, WebKit2GTK) takes hours the first time (cached afterward; incremental rebuilds with `ninja` + `ccache` are tolerable but still slower than web/Rust).
- **Upstream alpha churn:** PrusaSlicer 3.0 is releasing new alphas roughly every 2–4 weeks (`alpha11`–`alpha15` in Sep–Nov 2026). Maintaining a fork requires isolating `rice-slicer` workspace code into a dedicated module (`src/slic3r-rice-workspace/`) with minimal surgical hooks into `slic3r-app-desktop` so rebases stay sane.
- **UI iteration speed:** Polishing a Godot/Blender-level file browser + rich preview inspector in C++/ImGui takes more effort than in HTML/CSS/TypeScript.

### Option C: Custom Modern Frontend (**Tauri + Rust + React/TypeScript + Three.js/WebGPU**) + **PrusaSlicer 3.0 Headless CLI Backend** — **Best for Rapid UX Polish, Zero Upstream Merge Pain, and Clean Architecture**
Primary-source inspection of `flatpak run com.prusa3d.PrusaSlicer --help` revealed that **PrusaSlicer 3.0's CLI is unusually frontend-friendly**:
- `--query-printer-models` → dumps installed printers as JSON.
- `--query-print-tool-filament-profiles` → dumps print, tool, and filament presets as JSON.
- `--export-config-schema FILE` → dumps the full preset/setting schema as JSON (enabling a dynamic, always-up-to-date live settings sidebar!).
- `--load FILE` → loads a single JSON config matching `Metadata/PrusaSlicer3_project.json` inside `.3mf`.
- `--slice` / `--export-gcode` / `--export-3mf` → runs the exact PrusaSlicer 3.0 slicing engine headlessly, outputting `.gcode`/`.bgcode` and `.3mf` with official Prusa profiles.

**Advantages:**
- **1-second UI iteration** and web-grade polish (responsive down to any narrow window width, smooth drag-and-drop from Dolphin/system, keyboard-driven Godot/Blender-style asset browser, instant visual diff views, zero wxWidgets/ImGui quirks).
- **Zero upstream merge conflicts:** PrusaSlicer 3.0 stays an external dependency (system/Flatpak binary). When Prusa ships `3.0.0-final` or new CORE One profiles, `rice-slicer` inherits them immediately with zero rebasing.
- **Rust backend** is ideal for the filesystem watcher (`notify`), SQLite index, content-addressed version store, fast `.3mf` / `.bgcode` / `.stl` parsing, and background thumbnail generation.
- **Clean escape hatch:** Because `rice-slicer` reads and writes standard PrusaSlicer 3.0 `.3mf` files, an **"Open in PrusaSlicer"** button handles rare advanced mesh-editing operations (e.g. hand-painted organic supports or dowel cuts), and the watcher seamlessly picks up the saved `.3mf`.

**Tradeoffs / Risks:**
- **Must build our own 3D build-plate viewport & G-code/bgcode toolpath viewer** (Three.js/WebGPU). Basic plate manipulation (place, translate, rotate, scale, lay-on-face, duplicate, arrange, layer-slider G-code preview) is very achievable in Three.js; however, *interactive mesh-editing tools* (paint-on supports/seams, Boolean cut with connectors, variable layer height curves, negative-volume modifiers) are substantial work to re-implement.
- **Slightly slower live-slicing feedback loop** than in-process `libslic3r` (spawning CLI per slice vs keeping engine state warm in memory—though PrusaSlicer CLI is still fast for typical parts, and linking `libslic3r` directly via C++/Rust FFI is a future upgrade path if ever needed).

### Option D: Fork **OrcaSlicer** or **UltiMaker Cura** — **Not Recommended**
- **OrcaSlicer:** Legacy wxWidgets UI, heavy Bambu Studio merge churn, behind PrusaSlicer 3.0 on Prusa CORE One support and JSON project format.
- **Cura:** Good frontend/backend separation (`Uranium` + `CuraEngine`), but gives up PrusaSlicer's slicing engine, Prusa CORE One/MK4 profiles, and native `.bgcode` pipeline.

### Architectural Recommendation Summary

| Priority | Best Choice |
| :--- | :--- |
| **Fastest path to a daily-driver dream UI, zero C++ rebase hell, full workspace/lineage/versioning + everyday slicing (with 1-click PrusaSlicer fallback for exotic paint-on tools)** | **Option C: Tauri (Rust) + React/TS + Three.js/WebGPU wrapping PrusaSlicer 3.0 CLI** |
| **Must have every single PrusaSlicer 3.0 interactive mesh tool (paint-on supports, cuts, modifiers) natively inside one single binary, willing to maintain a C++20/ImGui fork** | **Option B: Fork PrusaSlicer 3.0 (`src/slic3r-rice-workspace/` module + surgical hooks in `slic3r-app-desktop`)** |

---

## 3. File Linking, Mismatch Detection & Model Versioning Design

Malte asked whether **file metadata** can power project↔model↔slice linking, mismatch detection, and version history, or if there are better options.

### 3.1 What Metadata Works (and Fails) by File Format

| File Type | Native Metadata Support | Verdict |
| :--- | :--- | :--- |
| **`.stl` / `.obj` / `.step`** | Binary STL has only an unstructured 80-byte header; ASCII STL has only `solid <name>`. Linux `xattrs` (`user.*`) are silently lost on atomic CAD re-exports (write-temp + rename), copies across filesystems, or backups. | **Do NOT store metadata in or on model files.** Treat `./models/` as pure, untouched user files. |
| **`.3mf`** | Standard OPC ZIP archive. The 3MF core spec supports custom namespaced XML metadata (`preserve="1"`), and PrusaSlicer 3.0 already stores `Metadata/PrusaSlicer3_project.json` (which already contains `source.filepath` per volume!). Custom files under `Metadata/` (e.g., `Metadata/rice_slicer.json`) are ignored by other slicers and stay safely packaged. | **Works well** as portable, self-describing project lineage. |
| **`.gcode`** | Plain text; `;` comment headers/footers are ignored by all firmware. PrusaSlicer already appends a `; prusaslicer_config = begin ... end` block. | **Works well** for embedding lineage (`project_id`, model hashes, version IDs). |
| **`.bgcode`** | Per [`prusa3d/libbgcode` `doc/specifications.md`](https://github.com/prusa3d/libbgcode/blob/main/doc/specifications.md), binary G-code consists of typed blocks (`0=FileMetadata`, `1=GCode`, `2=SlicerMetadata`, `3=PrinterMetadata`, `4=PrintMetadata`, `5=Thumbnail`). Metadata blocks store key-value pairs; custom comments can also be injected via slicer metadata/post-processing, or a `FileMetadata` key written with CRC32 recalculated. | **Works well** for embedding lineage + instant thumbnail/print-time/material extraction without decompressing G-code blocks. |

### 3.2 Recommended Hybrid Architecture: Local Index + Content-Addressed Version Store + Embedded Portable Lineage

Rather than relying on *only* file metadata or *only* a database, combine both:

```text
/home/malte/3D printing/
├── models/                   # Clean, latest version of each model (never mutated)
├── projects/                 # .3mf project files (always saved here by name)
├── sliced/                   # .gcode / .bgcode outputs
└── .rice-slicer/             # Hidden workspace metadata & version store
    ├── index.sqlite          # Fast queryable graph: models ↔ projects ↔ slices + cached metadata
    ├── thumbnails/           # Cached PNG thumbnails keyed by content SHA-256
    └── versions/             # Content-addressed immutable snapshots (<sha256>.stl / .step)
```

#### How Each Requirement Works

1. **Identity & Automatic Model Versioning (Zero Clutter in `./models/`):**
   - A filesystem watcher monitors `./models/`, `./projects/`, and `./sliced/`.
   - When a model is imported or overwritten at `models/body.stl`, `rice-slicer` computes:
     1. **`file_sha256`**: Exact cryptographic hash of the raw file bytes.
     2. **`mesh_hash`**: Canonical geometry hash (e.g., quantized sorted triangle/vertex fingerprint + triangle count + bounding box).
   - If `models/body.stl` already existed with a different `file_sha256`, the previous file is preserved in `.rice-slicer/versions/<old_sha256>.stl` (deduplicated) and recorded as `v1` → `v2` → `v3` in `index.sqlite` (along with timestamp, vertex/triangle count, dimensions, and optional note).
   - `./models/` stays clean with a single `body.stl` (always the latest), while the sidebar preview inspector lets you browse older versions, compare two versions side-by-side / overlaid in 3D, or roll back.

2. **Why Both `file_sha256` AND `mesh_hash` Matter:**
   - When a model is placed into a `.3mf`, the slicer converts STL triangles into 3MF XML mesh data, so raw bytes no longer match the `.stl`.
   - Storing `imported_file_sha256` + `imported_mesh_hash` inside `Metadata/rice_slicer.json` (and `index.sqlite`) handles **every case**:
     - Normal `rice-slicer` workflow → exact match via `model_id` + `imported_file_sha256`.
     - Existing `.3mf` files saved by vanilla PrusaSlicer (before `rice-slicer` existed!) → auto-linked via `PrusaSlicer3_project.json`'s `source.filepath` AND verified via `mesh_hash` against `./models/`!
     - Renamed files → still recognized by `mesh_hash` / `file_sha256`.

3. **Bidirectional Highlighting & Mismatch Detection:**
   - Click a **project** in the sidebar → `index.sqlite` immediately returns all linked `models/*` and `sliced/*` files and highlights them in the sidebar.
   - Click a **model** → highlights every project and sliced file that includes it (and flags which ones are using an older version!).
   - Click a **sliced file** → highlights the parent `.3mf` project and its source models, and displays embedded `.bgcode`/`.gcode` metadata (thumbnail, print time, filament weight/type, printer, layer height) in the preview panel.
   - **Stale-model alert + 1-click update:** When `models/body.stl` moves from `v1` to `v2`, every project referencing `v1` gets an `"Updated model available"` indicator. Clicking **"Update model"** swaps the geometry inside the `.3mf` while keeping object placement, rotation, scale, per-object overrides, and print settings intact—ready to re-slice immediately.

4. **Portability & Recovery:**
   - Because `Metadata/rice_slicer.json` inside `.3mf` and lineage keys inside `.gcode`/`.bgcode` carry the `project_id`, `model_relative_path`, `imported_file_sha256`, and `imported_mesh_hash`, deleting `.rice-slicer/index.sqlite` or moving `/home/malte/3D printing/` to another machine lets `rice-slicer` rebuild the entire graph automatically on startup.

---

## 4. Primary Sources Referenced

- PrusaSlicer repository & 3.0 architecture (`master` / `3.0.0-alpha15`): https://github.com/prusa3d/PrusaSlicer
- PrusaSlicer 3.0 Lua Plugin API: https://github.com/prusa3d/PrusaSlicer/blob/master/doc/Plugin_API.md
- PrusaSlicer Build Guide: https://github.com/prusa3d/PrusaSlicer/blob/master/doc/Build.md
- Prusa Binary G-code (`libbgcode`) specification: https://github.com/prusa3d/libbgcode/blob/main/doc/specifications.md
- 3MF Core Specification (OPC ZIP & custom XML namespaces): https://github.com/3MFConsortium/spec_core
- Local verification against `com.prusa3d.PrusaSlicer` (`3.0.0-alpha12+flathub.org`) CLI flags, binary linkage, and `Metadata/PrusaSlicer3_project.json` inside `/home/malte/3D printing/toothpaste.3mf`.
- Companion / ecosystem tools: [OrcaSlicer](https://github.com/SoftFever/OrcaSlicer), [UltiMaker Cura](https://github.com/Ultimaker/Cura), [Kiri:Moto](https://github.com/GridSpace/grid-apps), [Meshory](https://meshory.com), [Printventory](https://printventory.com), [Manyfold](https://manyfold.app), [PrintStash](https://printstash.org), [3MFControl](https://3mfcontrol.com).
