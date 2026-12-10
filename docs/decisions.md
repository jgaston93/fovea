# Decisions

This file records design choices. Each entry is **Accepted**, **Proposed** (awaiting review) or **Superseded** (with a link to the entry that replaces it). Add new entries at the bottom and never renumber.

## D-001 Windowing and input: SDL3

**Status:** Accepted

SDL3 creates the windows, enumerates monitors and handles input in `libs/platform`. It gives finer control over displays and display modes than GLFW (per-display bounds, borderless fullscreen placed on a specific monitor), and it also covers gamepad and joystick input for later test tools. SDL is used only inside `libs/platform`. Other libraries see the platform layer's own types. It is SDL 3.4.18, built static. On Linux it uses only XRandR beyond libX11/libXext, so it needs `libx11-dev libxext-dev libxrandr-dev`. Wayland is built out: compositors ignore client window positions, so a window can't be put on a chosen monitor. Wayland desktops run Fovea through XWayland. Windows are "fullscreen desktop": borderless, covering the monitor at its desktop resolution, with no display-mode switch.

## D-002 Configuration format: TOML (toml++)

**Status:** Accepted

People edit channel and runtime config by hand, and TOML allows comments and is easy to read. Parsing uses toml++ (header-only). Config is parsed once at startup into plain structs, and nothing reads TOML at runtime.

## D-003 Shader toolchain: Slang to SPIR-V

**Status:** Accepted

All shaders are written in Slang and compiled ahead of time to SPIR-V with `slangc`, run as a CMake build step, and embedded in the binary as word arrays (`cmake/FoveaShaders.cmake`), so nothing is read from disk at run time. The build fetches Slang 2026.17.1's official prebuilt release, pinned by SHA-256 like the other dependencies and matching the SDK's Slang. `-DFOVEA_SLANGC=<path>` substitutes another `slangc`. Matrices use column-major layout, like glm. Slang modules and generics fit the per-view post-processing chains and the future sensor modes. `slangc` ships with the Vulkan SDK, so there's no extra toolchain to install. The runtime compiles no shaders.

## D-004 Repository license: Apache-2.0

**Status:** Accepted (2026-11-10). `LICENSE` is the license's text and `NOTICE` names the copyright holder; `THIRD_PARTY_NOTICES.md` lists the libraries Fovea builds with, each checked as compatible.

Apache-2.0 is permissive like MIT and also includes an explicit patent grant, which matters for simulation and defense-adjacent users. Third-party data has its own licenses, which are tracked separately in the attribution file.

## D-005 Build and dependencies

**Status:** Accepted. Compiler and CI details are in D-008.

- C++20, CMake ≥ 3.24, Vulkan 1.3. The Vulkan SDK must be installed on the build machine once rendering work starts. It provides headers, validation layers and `slangc`.
- Third-party libraries are fetched with CMake `FetchContent`, pinned by version and SHA-256, in `cmake/FoveaDependencies.cmake`. A library is added there when the first code that uses it lands. Today that's only GoogleTest. SDL3, toml++, glm, and for Vulkan the headers, volk, vk-bootstrap and VMA, followed with milestone 1. The Vulkan pieces are pinned to the SDK 1.4.363 release (VMA 3.4.0), so building needs no Vulkan SDK. The SDK only supplies the validation layers and `slangc`. There's no package manager. GDAL is the exception: it's large, so the compiler finds a system or package-manager install of it. The runtime doesn't use GDAL.

## D-006 Debug overlay: Dear ImGui

**Status:** Accepted (2026-11-06). Dear ImGui 1.93.0 is pinned, with the core and the Vulkan backend (on volk, with dynamic rendering) built as `fovea_imgui`. It has no platform backend: the overlay takes no input and runs on the render thread. It uses no files (no `.ini`, built-in font) and allocates through `operator new`, so the zero-allocation test covers it. `fovea --overlay` shows it on the first channel.

The frame-timing overlay and future debug panels use Dear ImGui with its Vulkan backend. ImGui renders only in a final overlay pass on the debug channel and never in sensor or offscreen views. It's a development tool, not the operator control UI, which lives outside the process (see `architecture.md`, "Control plane").

## D-007 Unit test framework: GoogleTest

**Status:** Accepted

GoogleTest 1.15.2 is used for CPU-side unit tests (math, config parsing, containers, terrain queries), discovered and run through CTest (`gtest_discover_tests`). It matches the flight-model repo Fovea was set up beside, so the two share tooling and habits. GPU and image tests go through the headless and replay harness instead.

## D-008 Compilers, warnings and CI (adapted from a sibling repo)

**Status:** Accepted

- **Compilers:** GCC ≥ 11 and Clang ≥ 14, and both must build without warnings. `cmake/FoveaCompilerFlags.cmake` rejects any other compiler. Every Fovea target calls `fovea_target_defaults()`, which turns on strict warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion …`) with `-Werror`. Third-party headers are SYSTEM includes, so their warnings can't fail the build.
- **Floating point:** no fast-math, and `-ffp-contract=off`. Configuring with fast-math flags is a hard error. CPU-side math (ECEF, terrain queries, replay) is then repeatable for a given compiler and configuration, which the headless regression tests depend on.
- **Debug optimization:** Debug builds use `-Og` (`FOVEA_DEBUG_OPTIMIZATION`). The `asan-fast` preset uses `-O1`.
- **Presets:** `debug`, `release`, `relwithdebinfo`, `asan` (ASan+UBSan, strict -Og) and `asan-fast` (-O1, used on PRs).
- **CI** (`ci.yml`, on every PR and push to main): GCC debug, release and asan-fast; Clang debug; Rocky Linux 9 with its system GCC 11 in release; clang-format and clang-tidy 18. ccache is used throughout. **Nightly** (`full-verification.yml`): strict ASan, Clang with every test, and clang-tidy on every file. A failed scheduled run opens or updates a GitHub issue.
- Windows builds with MSVC (D-009).

## D-009 Windows toolchain: MSVC (Visual Studio 2022)

**Status:** Accepted

Windows is the primary target, and MSVC is the native toolchain for Vulkan development, the Visual Studio debugger and GPU tools there. `fovea_target_defaults()` has an MSVC branch that is as close to the GCC/Clang rules as MSVC allows. It uses `/W4 /permissive- /WX`, plus the opt-in warnings that match `-Wconversion`, `-Wsign-conversion`, `-Wnon-virtual-dtor`, `-Woverloaded-virtual` and `-Wimplicit-fallthrough`. It uses `/fp:precise`, which in VS 2022 does no FMA contraction, and `/fp:fast` is rejected the same way as `-ffast-math`. Third-party headers are compiled at `/external:W0`. `_CRT_SECURE_NO_WARNINGS` is defined, because MSVC deprecates standard C functions (`sscanf`, `fopen`) in favor of its non-portable `_s` versions. MSVC Debug builds keep `/Od`, since `-Og` has no MSVC equivalent. clang-cl is rejected for now, because it interprets the GCC-style flags differently. The ASan presets apply to GCC and Clang only. CI builds the `debug` and `release` presets on `windows-2022` with Ninja.

## D-010 Math library: glm

**Status:** Accepted

glm 1.0.1 is header-only and fetched pinned like the other dependencies. It provides the vector, matrix and quaternion types on both the CPU and the GPU side: `glm::dvec3`/`dquat`/`dmat4` for ECEF positions and attitudes, and `float` types for camera-relative data sent to the GPU. Its conventions match the shader code. glm is compiled with `GLM_FORCE_DEPTH_ZERO_TO_ONE` (Vulkan depth range) and `GLM_FORCE_INTRINSICS` off, so results don't depend on the build machine's SIMD support. Geodesy (WGS-84) and the CIGI attitude conventions are Fovea's own code in `libs/core`, built on glm types.

## D-011 General purpose, with flight simulation as the first application

**Status:** Accepted

Fovea is a real-time renderer for geographic scenes, not only an image generator for one aircraft. Flight simulation over CIGI, around KHSV, is the first application and still drives milestone priorities, but the core doesn't assume it:

- **No special entity.** The scene is a table of entities. Nothing marks one as "the ownship". A view's viewpoint rides on any entity, at an offset and rotation in that entity's body axes, or is fixed in the world. A config channel names its entity (default 0, the host's main entity, which is CIGI's ownship).
- **Neutral terms in core and render.** Viewpoint, entity, body axes. Not ownship, pilot or design eye point.
- **Protocols are adapters.** CIGI is the first `HostAdapter`. Others (DIS, a simple generic protocol, a direct in-process API) can sit beside it without renderer changes.
- **Domain features are modules or data.** Runway and approach lights, rotor downwash and brownout belong in modules (`Module`) or the terrain database's layers, not in core or the main render path.
- The yaw-pitch-roll body-axis convention stays: it is the common convention for anything with a forward direction (vehicles, vessels, camera mounts), not an aircraft-only one.

## D-012 stb_image for PNG files

**Status:** Accepted (2026-11-06)

Headless dumps and golden-image tests read and write PNG. `stb_image` 2.30 and `stb_image_write` 1.16 are two public-domain headers with no dependencies, pinned by commit and SHA-256 and built with only PNG enabled. They are used by `libs/core/src/image_file.cpp`, which is file I/O and never on the render path. libpng plus zlib would add two libraries to build on three platforms for the same job. When the runtime needs to load textures (KTX2 and compressed formats, from the terrain database and glTF), that is a separate choice, made by the paging work. (Since D-024, JPEG is built too, for model textures.)

## D-013 CIGI 3.3 first

**Status:** Accepted (2026-11-06)

The first host protocol is CIGI 3.3. It is the version most hosts and IGs implement, and its interface control document is freely available. CIGI 4.0 (SISO-STD-013-2014) changes packet sizes and IDs and is less widely supported. Version-specific packet layouts stay in one part of the codec, so 4.0 can be added beside 3.3 later.

## D-014 Fovea's own CIGI codec

**Status:** Accepted (2026-11-06)

The codec is Fovea's own: fixed-size encode and decode of the packets in use, with no allocation, tested byte for byte against the ICD's layouts and fuzzed nightly. The Boeing CIGI Class Library is LGPL, older C++, and allocates per packet; only a handful of packets are needed for milestones 2 and 6.

*Amended 2026-11-07:* the milestones were renumbered (`fovea-plan.md`): "milestones 2 and 6" above are the eyepoint and the entities, now milestones 2 and 9. The environment milestone (6) adds the packets that set time of day, the atmosphere and the weather; its plan amends this decision with them, from the ICD. UDP sockets are a thin non-blocking wrapper in one file of `libs/net`, with no networking library.

*Amended 2026-11-08 (milestone 6's plan):* the environment adds Celestial Sphere Control (ICD 4.1.9, p. 82), Atmosphere Control (4.1.10, p. 85) and Weather Control (4.1.12, p. 100, global layers). Environmental Region Control (4.1.11, p. 88), regional layers and weather entities are accepted and ignored for now, counted in the stats.

Packet layouts come from the ICD itself, never from memory: `tools/fetch-cigi-icd.sh` downloads the CIGI 3.3 ICD (Boeing document TST08I016, 3 Nov 2008) and its errata (Appendix C, 4 May 2009) into the git-ignored `docs/reference/`, checked against pinned SHA-256 hashes. The ICD calls itself "intended to be a public domain document" but asks not to be reproduced for modifying the interface, so it isn't committed. Codec code cites the ICD section and page for each packet. One ICD quirk: the 3.3 document gives Minor Version = 2 in IG Control and Start of Frame, and the errata don't change it. Fovea sends 2, as written, and accepts any minor version on receive, checking only Major Version = 3.

## D-015 Tiling: a geographic quadtree

**Status:** Accepted (2026-11-06)

Terrain tiles split latitude and longitude in half at each level, from two root tiles (east and west hemispheres). The scheme covers the whole Earth, matches how sources are indexed, and has no zone seams (UTM grids, simpler for one small area, do). Each tile holds a square grid of heights with edges shared with its neighbours and an imagery texture; its vertices are relative to the tile's own ECEF origin, so the GPU stays camera-relative. Tiles shrink in longitude toward the poles; that is a cost only far from any likely database.

## D-016 Terrain level of detail: chunked quadtree by screen-space error

**Status:** Accepted (2026-11-06)

Each frame a tile splits into its children where its geometric error (recorded by the compiler) would show as more than about a pixel. Skirts hide cracks between levels. Popping is measured on the desk; morphing between levels (CDLOD-style) follows if it shows. Clipmaps are smoother but harder to combine with paging mixed-resolution sources.

## D-017 Terrain imagery: compressed, the format chosen per database

**Status:** Accepted (2026-11-06)

Imagery is stored as GPU-compressed textures with full mip chains, in a format chosen per database: BC7 (sRGB) by default, about 1 byte per texel, so 0.6 m imagery is 3-4 MB per km² with mips; BC1 at half that, blockier up close; uncompressed RGBA8 for exact colour at four times BC7's size. The compiler takes the format as a build setting and the manifest and each tile's imagery layer record it, so the runtime reads whichever it finds and one database can mix formats by region (detail where a deployment needs it, size elsewhere). Close-range and wide-area uses are both first-class (D-011), so neither format is assumed. Encoders come from a pinned library, chosen and licence-checked in milestone 3 step 4: bc7enc_rdo's `bc7enc` (BC7) and `rgbcx` (BC1), MIT or public domain, built only with the compiler (docs/milestone-3.md, step 4).

## D-018 Terrain database: a manifest and one file per tile

**Status:** Accepted (2026-11-06)

`manifest.toml` holds the schema version, area, layers and sources. Each tile is one binary file: a header (magic, schema version, tile key) and a table of named layers (elevation and imagery first; materials, placements and lights later), so a new layer needs no rebuild of the others (foundational decision 2). Binary, little-endian, with a checksum per layer.

Alternatives considered: one pack file per database (fewer files, but rebuilds and new layers rewrite it, and one damaged file loses everything); existing formats (Cesium 3D Tiles and quantized-mesh, KTX2, MBTiles), which don't cover material maps and placements cleanly; and **OGC CDB**, the simulation industry's open standard for synthetic environment databases (terrain, imagery, models, features, at many levels). CDB covers far more than milestone 3 needs and assumes a large toolchain, so Fovea starts with its own simpler format; a CDB importer or exporter can be added later (#33).

## D-019 The terrain compiler runs on Linux

**Status:** Accepted (2026-11-06)

GDAL is the compiler's main dependency. On Ubuntu 24.04 it is one package (`libgdal-dev`, GDAL 3.8.4); on Windows it means building GDAL and PROJ through vcpkg, or a conda environment. Databases are plain files any runtime reads, so the compiler builds and runs on Linux (WSL and CI) only, and the Windows runtime flies the result. A Windows compiler can follow if needed.

## D-020 Database heights are ellipsoidal

**Status:** Accepted (2026-11-06)

The compiler converts the sources' NAVD88 heights to WGS-84 ellipsoid heights with NOAA's GEOID18 (h = H + N), so the runtime works in one vertical datum. The database also carries the geoid height over its area, which lets the runtime convert a host's sea-level altitudes properly there (issue #19) instead of with one constant.

## D-021 Terrain uploads go on the render queue, for now

**Status:** Accepted (2026-11-07)

The plan has the paging thread upload tiles "through a transfer queue". Milestone 3 step 6 does everything but the hand-over on the paging thread (reading, decoding, making images, recording the copies) and has the render thread submit those command buffers ahead of its own frame, in the same submit, on its one queue. The render thread waits for nothing; a timeline semaphore every frame signals tells the paging thread when staging memory can be reused. This needs no queue-ownership transfers, and works where there is one queue (lavapipe). On the desk the uploads cost too little to show (GPU time at most 1.8 ms an output while paging a 150 m/s flight). A dedicated transfer queue follows if a heavier load shows the need: the paging thread would then submit itself, with ownership transfers to the render queue.

## D-022 Runways are smoothed in the compiler, from the elevation itself

**Status:** Accepted (2026-11-07)

The plan asks for flattened runways. The compiler takes each runway's rectangle from a committed airport file (the FAA's surveyed ends and the runway's width) and, inside it, replaces the finest level's heights with a smooth surface fitted to the 1 m lidar: smooth along the runway, keeping its grade changes, and across it, keeping its crown (a 1 to 1.5% cross slope puts a 150 ft runway's edges 0.2 to 0.35 m below its centreline), blended into the surrounding ground over the shoulders. Coarser levels are filtered from it as before, so each tile's recorded error stays true. That removes the lidar's noise and anything that stood on the runway when it was flown, without moving the surface off the survey. A straight line between the surveyed ends would not (runways have grade changes, so mid-runway it could sit off the real surface), nor would a level cross-section. Taxiways and aprons follow later.

## D-023 Models are glTF binary, read by a CPU-only library with cgltf

**Status:** Accepted (2026-11-07)

Models are glTF 2.0 binary files (`.glb`), as Blender exports them. `libs/models` reads them with no Vulkan dependency, like `libs/terrain`, so parsing is tested without a GPU and a host can use it too. The reader is cgltf (MIT): one file, no dependencies, and it writes glTF too, which tests use. fastgltf is faster but needs simdjson, and parsing is a small part of loading a model, which happens once per model on the paging thread.

## D-024 Model textures are uncompressed, for now

**Status:** Accepted (2026-11-07)

The paging thread decodes a model's PNG or JPEG textures with stb_image (built until now for PNG only, D-012, which left texture formats to this choice; JPEG is added) and builds their mips, and the GPU holds them as RGBA8. Model files stay plain glTF, straight from Blender, with no conversion step, and a few dozen landmarks take little of the memory budget. The cost is four times BC7's memory and upload, and the decode on the paging thread. Compressed textures (BC7 made offline, as terrain imagery is, or the standard `KHR_texture_basisu`) are revisited in milestone 7, when vegetation and many models make memory and uploads matter.

## D-025 Models are Fovea's own and generic, built by committed scripts

**Status:** Accepted (2026-11-07)

Each model is a Blender Python script in `data/models/` that builds it and exports a `.glb`. The scripts and the small `.glb` files are committed (own work, under the repository's licence), so models are reproducible and nothing proprietary enters the repository. Landmarks are generic: the right footprint, height and colour, and generic detail made by the script (window bands, doors, metal cladding, roof membranes and plant, hangars' arched roofs), not any building's own. Their roof colours are the imagery's over each footprint, measured once and written into the script, so they sit in the photograph round them; not the photograph itself on the roofs, which against generic walls would jar (decided in milestone 4 step 5). Each glTF material names its Fovea material ID in `extras`, checked when a model loads, so material IDs exist on models from the start, as the plan requires (Sensor views).

## D-026 Placements are a tile layer

**Status:** Accepted (2026-11-07)

The plan bakes hand-placed landmarks into tiles. A committed placement file per database lists each one (model, latitude, longitude, true heading). The compiler checks each model file exists and writes them into a `placements` layer (D-018) of the tile containing each, at a level the compiler settings choose and the manifest records, with the lowest terrain height under the model's footprint; models carry a plinth below their ground line, so on sloping ground nothing is buried or floats. Placements are drawn while their tile is resident, not only while it is selected, since a tile stops being drawn once it splits. For KHSV that level is 12, the pinned roots, so placements are always there; databases with more can place them finer, where they page with their tiles.

## D-027 Multisampling first, for anti-aliasing

**Status:** Accepted (2026-11-07)

The scene pass renders with multisampling (MSAA), 4 samples by default, the count set per deployment in config (1, 2, 4 or 8, as the GPU allows). It smooths every geometric edge and thin geometry, in every view alike, with no history: nothing smears under fast motion, and the channels stay consistent with each other. Temporal anti-aliasing (TAA) would also smooth shading, but blends earlier frames, so it needs motion vectors for every moving object and blurs or ghosts under a simulator's fast, steady motion; post-process filters (FXAA, SMAA) only guess at edges from the final image and crawl on thin geometry. Texture aliasing is already handled by mip chains and anisotropic filtering. MSAA costs memory (about 180 MB for a 2560 x 1440 view at 4 samples) and bandwidth, measured on the desk. TAA or SMAA can follow as options if shading aliasing shows. Alpha-masked materials use alpha to coverage, their alpha sharpened about their own cutoff, so their cut-out edges are smoothed too and fall where authored.

## D-028 A weighted resolve before tone mapping

**Status:** Accepted (2026-11-07)

Each pixel's colour is its samples' weighted mean in linear HDR, c = sum(c_i w_i) / sum(w_i) with w_i = 1 / (1 + L_i), L_i a sample's luminance (no weight is zero, so neither is the sum), by a resolve shader of Fovea's own, before the tone mapping pass. A plain average lets one very bright sample (a glint of the sun) swamp an edge, which then stays jagged once tone-mapped; the weighting keeps the edge's gradient. Point lights (airport lights) are drawn after the resolve, single-sampled and at least a pixel across, as the weighting would all but erase a light covering one sample, and it would flicker. The depth is resolved too, by the same shader, to the nearest sample, for later passes such as haze. (The render pass's own depth resolve can't do this on every GPU, lavapipe among them, and the validation layer CI uses, 1.3.275, misreports its ordering as a hazard.)

## D-029 Environment state is scene state

**Status:** Accepted (2026-11-08)

Date and time (UTC, as CIGI has it, an epoch with the host time it was set at, so a running clock is the epoch plus elapsed time and every channel agrees), whether time runs, visibility and the global weather layers are protocol-neutral scene state in `libs/core`, written by the host adapter or by config and read by the render thread from the snapshot. The renderer derives the sun's and moon's directions (the Almanac's low-precision sun; Meeus's truncated lunar theory with the eye's parallax; geometric, in double precision on the CPU) and the lighting from it each frame, and writes them with the atmosphere's parameters into a per-frame uniform buffer; push constants can't hold them.

## D-030 A physically based sky and aerial perspective, from precomputed tables

**Status:** Accepted (2026-11-08)

The sky and the haze over distance follow Hillaire (2020): transmittance and multiple-scattering tables, and a sky-view table and an aerial-perspective volume per view, rebuilt by compute shaders as the sun or atmosphere changes; Rayleigh and Mie scattering and ozone over a spherical Earth centred under the eye, its altitude the ellipsoidal height. The terrain and model shaders apply the aerial perspective per sample in the multisampled pass (a pass after the resolve would read one depth per pixel and haze edges wrongly). Visibility sets the aerosol density at the ground by Koschmieder's relation (extinction 3.912 / V; the WMO's ln 20 / V since D-048). Bruneton's 4D tables cover every sun angle but take far longer than a frame to rebuild when the atmosphere changes (visibility, weather); analytic skies have no aerial perspective or twilight.

## D-031 One exposure for all channels, from the light

**Status:** Accepted (2026-11-08)

Exposure follows the illuminance at the eye from the sky model (sun, moon and sky), smoothed over about a second, the same in every view, shifted by config's offset. Exposure from each view's histogram would let neighbouring channels disagree and show the seams between displays.

The tone map applies its curve (the ACES fit) to each colour's brightest channel and scales the others with it (2026-11-09, milestone 6 step 8): at night's exposure, lights and lit windows are far past the curve's top, and the curve on each channel clipped them to white.

## D-032 Cascaded shadow maps, per view

**Status:** Accepted (2026-11-08)

The sun (or the moon, at night) casts shadows through 4 cascades fitted to each view's frustum, 2048² in 32-bit depth, filtered: 64 MB and four depth passes a view. Models cast onto terrain and each other, terrain onto models and itself. The terrain's imagery already holds its day's shadows, so terrain receives only what the imagery lacks: models' shadows, and terrain's at a low sun.

## D-033 Airport lights are a tile layer, drawn as points after the resolve

**Status:** Accepted (2026-11-08)

The compiler builds the `lights` layer (D-018) from the runways' FAA geometry (D-022) and a committed light file per airport naming each runway's systems from the FAA's published data, laid out by the FAA's standard (AC 150/5340-30) in code. The lights' points are drawn after the resolve (D-028), GPU-driven, single-sampled, at least a pixel across, by inverse square and the atmosphere's transmittance, coloured and directed by type. Clustered lighting (foundational decision 4) handles the light they cast on surfaces (none yet), not their points. Lit windows are models' emissive materials (glTF `emissiveFactor`, `emissiveTexture`, `KHR_materials_emissive_strength`).

## D-034 Clouds are 2D layers first; precipitation is visibility for now

**Status:** Accepted (2026-11-08)

Each global cloud layer is a lit, textured layer at its base (the ICD's mean-sea-level heights converted with the database's geoid height, D-020), its coverage shaping procedural noise, shadowing the ground below; ground fog is a band of density in the atmosphere; precipitation layers reduce visibility within them, their streaks waiting for particles (milestone 10). Volumetric clouds, regional weather and wet or snowy ground come later, as the frame allows.

## D-035 MSL is the host's: one constant, shared

**Status:** Accepted (2026-11-09)

A CIGI altitude is converted to and from ellipsoidal height with `[host] geoid_height_m`, the same constant the host uses (the first host's `ellipsoid_minus_msl_m`; at KHSV −29.55 m since D-037, GEOID18's −28.25 m less the 1.30 m from NAD83(2011) to WGS-84). This covers entity positions, weather layer bases, and HAT/HOT altitudes and heights. Fovea and the host then agree on MSL exactly everywhere, which matters more than either matching the true geoid. The configs on both sides must match: a mismatch shifts the whole world vertically. A geoid grid waits for a host that uses a geoid model, or for areas large enough that one constant drifts by metres (#19, kept open to revisit).

## D-036 HAT/HOT are answered off the render thread, from the database's finest data

**Status:** Accepted (2026-11-09)

A query thread with its own `TerrainDatabase` reader answers HAT/HOT requests, which reach it from the network thread and go back to it without locks, to be sent in the next IG message. The render thread is never involved. Answers come from the finest tile that reads cleanly, the true ground rather than whatever level of detail a far view draws. Terrain only, for now (the team's choice); models aren't included.

## D-037 The database is WGS-84

**Status:** Accepted (2026-11-09)

The compiler converts positions and ellipsoidal heights from NAD83(2011), the sources' frame, to WGS-84 (a current realization, at an epoch written in the manifest), with PROJ through GDAL. It refuses to compile if PROJ offers only a ballpark transformation, which would leave the coordinates unchanged. The runtime and hosts are WGS-84 already; the frames differ by about a metre at KHSV (#37).

## D-038 64-bit builds only; no build path in a Windows binary

**Status:** Accepted (2026-11-17)

- **64-bit only.** A 32-bit target makes Vulkan's non-dispatchable handles 64-bit integers rather than pointers, and the build failed deep inside (`reinterpret_cast` from `VkSurfaceKHR`) when configured from Visual Studio's default developer shell, whose `cl` targets x86. CMake now refuses a target without 8-byte pointers, saying which tools to use.
- **No build path in the binary.** An installed IG would otherwise carry its builder's name, twice over on Windows:
  - MSVC's linker writes the PDB's full path into each executable (its debug directory), usually under the builder's home folder. `/PDBALTPATH:%_PDB%` records the PDB's file name alone; a debugger still finds it beside the executable or through a symbol path.
  - Sources' paths are compiled in as `__FILE__`: SDL's assertion messages, fetched into the build tree, named the builder's home after the first fix. MSVC's `/d1trimfile:` (undocumented, long supported, the counterpart of GCC's and Clang's `-ffile-prefix-map`) trims the source and build directories off them, for every target and dependency compiled after the flags are set; GCC and Clang get `-ffile-prefix-map` for both. A debugger is pointed at the sources by its source path.

## D-039 A host's particle volumes arrive as a stream of self-contained puffs, apart from CIGI

**Status:** Accepted (2026-11-19)

A particle simulation (rotor-wash dust, smoke, spray) sends what it simulates to Fovea for the views to draw. CIGI 3.3 has nothing for a particle field: its weather regions would throw a simulation's motion away, and its user-defined packets would put a few thousand datagrams a second on the host link that carries entity updates and terrain answers.

- **Puffs, not a density grid.** Each particle is a sphere of uniform density with a velocity, in a local east-north-up frame. A puff keeps its own motion, which the IG continues between updates, so dust moves smoothly at 60 Hz from a 5–30 Hz sender. A grid on the wire would have to be cross-faded, smearing exactly the motion a pilot reads (moving dust gives false self-motion cues), and fixes one resolution everywhere. Particles are also how real-time simulators have shown rotor-wash dust (a particle system in DLR's image generator, Aeronautical Journal 2011; a loosely coupled brownout model feeding the U.S. Army's simulators' IG, I/ITSEC 2008).
- **Every datagram stands alone:** a header, then whole puffs, each under 1472 bytes (never fragmented). No frames or chunks to reassemble: a lost datagram costs its own puffs one refresh. A particle takes a record unless it holds a newer one by the sender's time (an equal time is taken: a frozen sender's refreshes), and fades out when not refreshed within the header's hold time. Senders may refresh particles at different rates.
- **The origin by id.** The frame's origin is sent in its own datagram, about once a second, under an id the puffs name; a new origin is a new id, so a switch never misplaces datagrams in flight. A new session from a source (a restarted sender, its time from zero) resets that source.
- **Time is the receiver's.** A particle moves on its velocity from when its record arrived, on Fovea's clock, not from the sender's time: no clock mapping to break across a freeze or a restart.
- **Its own thread and its own state.** A `PuffAdapter` on a `PollThread`, apart from CIGI's, keeps up to a configured capacity by (source, id) in a table sized at start, and publishes `ParticleFrame`s (core, protocol-neutral) through a triple buffer of their own: a frame is megabytes, too large for `SceneSnapshot`. Nothing allocates after start.
- **Drawing is the next step:** soft, depth-tested particles lit by the sky, their optical depth from bulk density and a configured mass extinction coefficient; a volume filled from the particles each frame only if that can't hold 60 Hz with the eye inside a cloud.

The format is in `docs/integration-guide.md` ("Particle volumes").

## D-040 Particle volumes are drawn as spheres of uniform density, unsorted, after the resolve

**Status:** Accepted (2026-11-19)

The particles D-039 receives are drawn into each view's resolved HDR target after the stars and airport lights, single-sampled (`shaders/particles.slang`, `ParticlesGpu`).

- **Each particle is a sphere of uniform density.** It is drawn as a quad facing the eye that exactly covers the sphere's silhouette, or covers the whole view when the eye is inside it or close to it. Each pixel takes the length of its ray inside the sphere as optical depth, giving opacity 1 − e^(−σℓ), with σ the particle's bulk density times a configured mass extinction coefficient. The edge is soft by itself: the chord goes to nothing at the rim. The intersection is computed as in Ray Tracing Gems, chapter 7 [RTG7], for float precision: the discriminant as r² − l² (its equation 5), so a small puff far off isn't lost, and the roots as q and c/q (its equation 10), about twice as precise for the nearer when the eye is close to a large puff's surface (c = |c|² − r² still cancels there, as in the chapter; the error is well under a millimetre either way). Over 20 000 random cases in float32 against a double reference, the worst chord error is 0.06 % of the radius, against 88 % (and two misses) for the textbook b² − 4ac; almost all of that is equation 5.
- **Cut at the scene's depth.** The chord ends where the resolved depth says something nearer is, so dust meets the ground and the aircraft softly, with no seam, and dust behind a hill isn't drawn. The resolved depth is sampled for this, and the reference grid now writes its ground's depth so it does the same with no database.
- **Lit by the view's sun, moon and sky** (`ViewSky`, at the view's exposure).
  - The sun and moon are scattered with the Cornette–Shanks phase function [CS92], the sky's Mie phase (D-030), in the form Hillaire gives [H20, section 4]. It integrates to 1 over the sphere (checked numerically).
  - The sky's light is taken as coming evenly from the upper hemisphere: its irradiance over 2π.
- **Light scattered more than once** is what makes a thick cloud bright. It is adapted from Wrenninge, Kulla and Lundqvist's octaves [WKL13, equations 1 and 2], which Hillaire used for Frostbite's clouds [H16, page 41].
  - b = c = ½, their defaults: each octave carries half the light and half the eccentricity of the one before.
  - Three octaves, not their default eight: they're evaluated for every pixel of every overlapping puff, and the five left out are 12 % of the eight's sum (0.24 of 1.99).
  - a = ½, their default, since D-041: each octave's sun reaches the point through aⁱ of the light path's optical depth, from the light buffer. Before D-041 there was no light path and no a, and the approximation wasn't energy-conserving. With a = b the scattering is scaled no more than the extinction, which is the condition Hillaire gives [H16, page 41, equation 20, where his letters are swapped: his a ≤ b is b ≤ a in Wrenninge's]. Where nothing shadows, the octaves still sum to 1.75 times the light once scattered, as the approximation does, so the albedo stays a tuned colour (below).
  - Single scattering alone left sunlit dust several times darker than the ground.
- **Shadows:** the cloud shadows itself (D-041); the terrain's shadow on the dust isn't drawn yet.
- **Unsorted.** Each particle is composited over what is behind it, premultiplied. Particles of one colour give the same result in any order, and here their colours differ only smoothly, with the angle to the sun. Sorting 200 000 particles each frame, or a weighted order-independent pass, is left until the order is seen to show.
- **Packed by the render thread at the frame's start** (in the CPU's memory, then copied: D-049). Each particle is moved on its velocity to when the frame is seen, faded, and has its extinction folded in; invisible ones are left out. The result goes into a host-visible buffer per frame slot, with no allocation. The origins are placed relative to the first view's eye in double, so the GPU sees offsets of metres.
- **The look is configuration** (`[particles]`: `extinction_m2_per_kg`, `albedo`, `forward_scattering`). Two defaults are mineral dust's, as calculated by Mie theory (spherical particles) from size distributions measured from aircraft [R18, section 2.6, table 6]; one is chosen:
  - **Extinction, 320 m²/kg.** Saharan dust over its full size range (0.1 to 100 µm) at 550 nm: 0.27 to 0.35 m²/g, mean 0.32 [R18].
  - **g, 0.68.** The same dust's asymmetry parameter at 550 nm is 0.74 [R18]. Cornette–Shanks' g isn't the asymmetry parameter (the mean cosine), and 0.68 gives a mean cosine of 0.74, computed numerically.
  - **Albedo 0.62, 0.52, 0.40, chosen, a tan.** The same dust's single-scattering albedo is about 0.95 at 550 nm, calculated the same way [R18]. A thick cloud's tan comes from many scatterings compounding small spectral differences in it, which the octaves don't model, so the colour is set and tuned by eye against video instead.
  - **A rough check of the extinction against the conditions it meets.** Koschmieder's visibility for a black target is about 3.9 over the extinction, for the eye's 2 % contrast threshold [LS16, equation 9]. Lee and Shang find the model doesn't hold for visual ranges of hundreds of metres or less, naming severe dust storms, so this is an order of magnitude only. At 320 m²/kg:
    - a 10 mg/m³ dust storm [E19] gives about 1.2 km;
    - the up to 3500 mg/m³ a V-22's brownout cloud "has been shown to produce" [E19, citing a source not read] gives about 3.5 m;
    - 0.1 mg/m³, a dusty background [E19], gives about 120 km.
- **Not measured yet:** the cost at 200 000 particles on a real GPU with the eye inside the cloud (overdraw). A volume filled from the particles each frame and marched (a game engine's fog technique) stays the fallback if quads can't hold 60 Hz there.

Sources (each read for this, 2026-11-19, except where said):
- [CS92] W. M. Cornette and J. G. Shanks, "Physically reasonable analytic expression for the single-scattering phase function", Applied Optics 31(16), 3152–3160 (1992), doi:10.1364/AO.31.003152. Not read: paywalled, as is its erratum (Applied Optics 34(4), 641, 1995). The formula used is as [H20] gives it, and Bruneton's reference implementation (precomputed_atmospheric_scattering, `MiePhaseFunction`) agrees.
- [H20] S. Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique", Computer Graphics Forum 39(4) (EGSR 2020), section 4. Its source for the formula is Thomas and Stamnes, *Radiative Transfer in the Atmosphere and Ocean*, Cambridge University Press (1999).
- [WKL13] M. Wrenninge, C. Kulla and V. Lundqvist, "Oz: The Great and Volumetric", ACM SIGGRAPH 2013 Talks, 46:1, doi:10.1145/2504459.2504518. Equations 1 and 2 and their defaults.
- [H16] S. Hillaire, "Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite", SIGGRAPH 2016 course: Physically Based Shading in Theory and Practice, course notes, section 5, page 41 (equations 19 and 20, and the a ≤ b condition).
- [RTG7] E. Haines, J. Günther and T. Akenine-Möller, "Precision Improvements for Ray/Sphere Intersection", in Ray Tracing Gems, E. Haines and T. Akenine-Möller (eds.), Apress (2019), chapter 7, equations 5 and 10. Equation 5 is after Hearn and Baker, equation 10 after Press et al.
- [R18] C. L. Ryder et al., "Coarse-mode mineral dust size distributions, composition and optical properties from AER-D aircraft measurements over the tropical eastern Atlantic", Atmospheric Chemistry and Physics 18, 17225–17257 (2018), doi:10.5194/acp-18-17225-2018. Its values are calculated with a Mie code, the particles taken as spheres, from size distributions measured from aircraft (section 2.6); table 6 gives them at 550 nm. Its corrigendum (2020) corrects only table 5 (the lognormal modes), the derived results unchanged.
- [LS16] Z. Lee and S. Shang, "Visibility: How Applicable is the Century-Old Koschmieder Model?", Journal of the Atmospheric Sciences 73 (2016), doi:10.1175/JAS-D-16-0102.1. Its equations 8 and 9 (threshold 0.02, a black target), and its finding that the model doesn't hold for visual ranges of hundreds of metres.
- [E19] M. Ellis et al., "Reduced-Order Modelling of Mineral Dust Deposition in Turboshaft Engine Hot Sections", 45th European Rotorcraft Forum (2019), paper 37, pages 1 and 2. The V-22 figure is its reference 3's, not read.

## D-041 Particle volumes shadow themselves by half-angle slicing

**Status:** Accepted (2026-11-20)

D-040's dust was lit as if nothing stood between a puff and the sun, so a thick cloud had no shadowed side and read as a flat shape (seen in renders over KHSV). It now shadows itself by half-angle slicing [G13], after Kniss et al.'s volume shading (GPU Gems, 2004, as [G13] cites it):

- **Sorted along the half vector.** The particles are sorted along the vector halfway between the view and the light's direction of travel. With the view looking the way the light travels (their dot product positive), that's the two's half vector, and the slices go front to back from the eye; otherwise it's the reversed view's and the light's, and back to front. Either way they go front to back from the light [G13]. ([G13]'s pseudocode tests the dot product against 1.0; its text, which is followed, says positive.) The sort is a radix sort on the render thread, over buffers sized at start, one per view.
- **The view's direction is its frustum's central ray** (where clip x and y are 0), not its axis: a lopsided channel's rays all lie to one side of the axis. The order is right for rays within about 90° of the half vector, as [G13] assumes ("for a given view ray"). A ray more than about 45° off the central ray, with the sun side-on, can be composited in reverse. That's a limit for channels wider than 90°; KHSV's are 51°.
- **Drawn in 32 slices** ([G13]: 32 to 128 a good trade-off). Each slice goes first into the view's particle image ("under" front to back, "over" back to front, premultiplied: [G13]'s blending), lit by the light buffer as the slices before it left it. Then it goes into the light buffer.
- **The light buffer holds optical depth, added.** It is 512², orthographic along the sun's travel over the particles' bounding sphere. Each puff adds its own optical depth along the light (its extinction times the chord a light ray crosses), so the order within a slice doesn't matter. [G13] accumulates opacity instead.
  - **Its format is R32F** where the GPU blends and filters it, else R16F, which every GPU does. Half floats' 11 bits stop adding the small depths of thin puffs once the sum nears 4 to 8, and a thick cloud's far side would come out too bright.
  - **One buffer covers every particle.** Particles from emitters far apart (kilometres) make its texels metres wide, and small puffs then cast little or flickering shadow. That's a limit to lift with a buffer per cluster if it's ever met.
- **Only the views the frame was given are drawn.** An output beyond them (the renderer draws it with an empty view) has no sorted order and draws no particles.
- **The sun's light** at a puff is read at the middle of the view ray's path through it. Each multiple-scattering octave i takes e^(−aⁱτ) of it, Wrenninge et al.'s equation 2 with a = ½ [WKL13]. The sky's and the moon's light aren't shadowed: the light buffer is the sun's.
- **The particle image is composited over the scene** at the end, premultiplied. The depth cut (D-040) stays per pixel.
- **Costs to measure on a real GPU:** per view, a sort of the particles and 63 rendering passes (32 into the image, 31 into the light buffer). [G13] notes the technique is fill-rate bound and that the particle image can be drawn at a lower resolution; neither is measured here yet.

Measured on lavapipe: a puff with a thick one between it and the sun is 22 % darker, summed over RGB, than the same puff alone, and bluer, because the sky's light isn't shadowed.

Sources:
- [G13] S. Green, "Volumetric Particle Shadows", NVIDIA (September 2013), the CUDA sample smokeParticles' paper. Read for this, 2026-11-20.

## D-042 The particle pass's cost is measured and can be traded against its look in config

**Status:** Accepted (2026-11-20)

Particle volumes (D-039 to D-041) are core, not a module. The plan's "Core services and modules" lists the particle system in core, and domain behaviour on top of it (rotor downwash, brownout) as modules. So the pass stays in the renderer. What the plan asks of anything with a GPU cost still applies: its cost is reported, and it can be turned down, without a rebuild, on hardware where it hasn't been measured.

- **Its GPU time is reported.** Each output's timestamps grow from two to four: around its whole work, as before, and around its particle pass inside it. Every one is written on every path (a skipped output, a cleared frame), or a frame's results can't be read. `FrameTiming::particles_ms` per output is shown in the overlay ("GPU output N: x ms (particles y)"), written to the stats CSV as a second per-output list after `gpu_ms`, and summarised at exit (mean and max).
- **`[particles]` trades cost against look,** fixed at start:
  - `self_shadowing` (true): off, the particles are drawn in one slice with no light pass;
  - `slices` (32, 1 to 128);
  - `light_buffer` (512 texels a side, 64 to 2048);
  - `resolution` ("full" or "half"). Half draws the particles at half each view's width and height, about a quarter of the fill, and composites them up with bilinear filtering, Green's suggestion [G13, D-041]. Each half-size pixel is cut at the nearest of the scene depths it covers, so dust doesn't show over nearer scenery, but its edge against that scenery is half as sharp. That's 2 × 2 at even sizes and up to 3 a side at odd ones, where the half image is (n + 1) / 2 and a pixel covers a little under 2; the range is worked out from the sizes, checked to cover every overlapped pixel at sizes from 90 to 1920.
- **Not measured yet:** what any of these cost on KHSV's IG. These are the levers for that measurement, and their defaults are the full look.


## D-043 Particle volumes take their detail from one field of noise, swirled by curl noise

**Status:** Accepted (2026-11-20)

Drawn as uniform spheres (D-040, D-041), a cloud of puffs read as a heap of bubbles, its texture the puffs' own outlines. Its density now varies by one field of noise shared by every particle, after Schneider and Vos's clouds [SV15], with its lookup swirled by curl noise [BHN07]. `[particles]` `detail` 0 keeps the uniform spheres and costs nothing.

- **Two small volumes, built once at start on the CPU** (`particle_noise.hpp`; no Vulkan, tested without a GPU), tiling in all three directions, sampled with linear filtering and wrapping:
  - **Detail: inverted cellular noise**, 3 octaves at doubling frequencies and halving amplitudes, 4 cells a side at the first, 32³, R8; stretched to span 0 to 1. Inverted cellular noise is what [SV15] found makes "tightly packed billow shapes" (slide 31), and their detail texture is 32³ cellular noise "at increasing frequencies" (slide 34). The cellular noise is the distance to the nearest of one random point per cell, after Worley (SIGGRAPH 1996), whose paper couldn't be fetched and wasn't read: one point per cell may be simpler than his scattering.
  - **Swirl: curl noise**, 32³, RGBA16F: the curl of a vector potential of three Perlin noises, by central differences ([BHN07] equation 1 and 2.1), so divergence-free: it swirls without gathering anywhere. The three are variants of one noise, their first hash lookup offset as by another permutation. [BHN07] suggest "the same noise function evaluated at large offsets" (section 2.2), but this noise wraps: whole periods give the same function back, and the curl of (f, f, f) swirls only across (1, 1, 1) (the review found it; a test now checks the swirl has no such plane). Perlin's improved noise is his reference implementation's (https://mrl.cs.nyu.edu/~perlin/noise/, read): its fade, gradients, corner hashes and lerps, with the lattice wrapping at a period and a permutation of its own. [SV15]'s curl texture is 2D; this one is 3D.
- **One field in the world, not one per particle.** [SV15]'s noise is the world's, and so is this: in each particle's origin's frame (east, north, up, metres), its features `detail_size` metres (2 by default). Overlapping particles make one cloud, and its billows run across them. Noise in each particle's own frame was tried first: over KHSV a cloud of 20 000 puffs looked no different, because every visible point is inside some puff and each puff's own detail averages away.
- **The density is varied everywhere, and its mass kept.** [SV15] erode only their cloud's edges, "subtracting the second 3d texture at the edges of the cloud" (slide 39), from one density field. Here a cloud is many particles, and its inside is the inside of each, so the field varies the density throughout. At a point a fraction r of a particle's radius from its centre, its density is its uniform density times

  base(r) × (1 − detail × (1 − n)) / (1 − detail × (1 − n̄)),

  where n is the field there (0 to 1) and n̄ its mean over the volume, 0.4586 (tested against the shader's constant). The division keeps the particles' mass on average: the sender's bulk density is a mass, and the detail moves it about, it doesn't remove it. Measured on lavapipe: a thin puff's cover summed over its disc is 1.5 % less than the uniform sphere's (cover grows slower than optical depth, so denser patches cover less than their share; the test allows 6 %); without the base's division it is 24 % less, without the detail's 42 % less.
- **Each particle's edge is softened:** base(r) = min(1, 3(1 − r²)) / 0.7645, 1 inside r² = ⅔ and 0 at the surface, so a particle's outline doesn't show as a sphere's. The divisor is its mean over the sphere's volume, the integral of 3r² min(1, 3(1 − r²)) from 0 to 1, so it keeps the mass too (the outer shell holds 46 % of the volume).
- **Swirled, drifting in time.** The field's lookup is moved by the curl volume, up to `swirl` features (0.5), and the curl volume's lookup drifts slowly with the frame's time (0.03 tiles a second, wrapped every 1000 s), as [SV15] distort their detail "to fake the swirly distortions from atmospheric turbulence" (slide 39).
- **Optical depth along a ray:** the base is integrated exactly along the chord (it is a polynomial in the distance along it; the depth cut included), and the noise's factor is its mean at 4 points evenly along the chord, weighted by the base there: 8 texture reads per pixel per particle (the field and its swirl at each point). Sampling the base too, the 4 points miss each chord's soft ends: through the centre, all four fall where it is 1, 10 % too much (the review's question about the mass test's margin found it). With `detail` 0 the chord's optical depth is exact, as before.
- **The light buffer isn't detailed:** shadows (D-041) are cast by the uniform spheres. That's cheaper, and the light buffer's texels are larger than the detail at 512² over a cloud of any size.
- **Chosen, to tune by eye** (not measured): `detail` 0.6, `detail_size` 2 m, `swirl` 0.5. The sender's particles carry no detail of their own, and none of these come from measured dust.

Measured on lavapipe, a puff of optical depth 1 through its middle: its cover changes from pixel to pixel 2.3 times as much with detail as without (0.8, features 1 m). Its GPU cost is measured only on site (D-042's overlay and stats).

Sources:
- [SV15] A. Schneider and N. Vos, "The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn", SIGGRAPH 2015, Advances in Real-Time Rendering in Games (slides, PDF, http://advances.realtimerendering.com/s2015/). Read for this, 2026-11-20: slides 31, 34, 35, 39 and 78. The exact remapping of Schneider's later chapter (GPU Pro 7, 2016) wasn't read, and isn't used.
- [BHN07] R. Bridson, J. Hourihan and M. Nordenstam, "Curl-Noise for Procedural Fluid Flow", ACM Transactions on Graphics 26(3), SIGGRAPH 2007, article 46, doi:10.1145/1239451.1239497. Read for this, 2026-11-20 (the author's copy).
- K. Perlin, "Improved Noise reference implementation" (2002), https://mrl.cs.nyu.edu/~perlin/noise/, for his SIGGRAPH 2002 paper. Read for this, 2026-11-20.

## D-044 Headless with a host: the host's loop, offscreen

**Status:** Accepted (2026-11-20)

A headless run (`--headless`, or the offscreen presenter) drew `--frames` frames of the reference scene and ignored `[host]`: nothing could drive Fovea without a display. A host's own tests need that: a host flying a scripted run against an IG on a machine with no display (a build container, a CI runner), checking what the IG drew for its poses. The plan's control and stats plane lists headless and replay modes for regression and golden-image tests (architecture.md, "Invariants").

- **With `[host]`, a headless run is the on-screen run with no windows.** The loop (the render thread's frame clock, the scene state, CIGI and its Start of Frame each frame, the HAT/HOT query thread, particle volumes, `--stats`, `--overlay` into the first channel's image) is one function (`run_loop`) for both, waiting for what ends the run through a callback: window events on screen, a sleep and a signal flag headless. So what a host's test runs against is what a site runs, less the swapchains. Without `[host]`, headless is as before.
- **It stops after `--seconds`, or at SIGINT or SIGTERM**, and prints what the host link did, as on screen. With `--dump DIR`, each channel's last frame is then written as `DIR/<channel>.png`: what the IG drew for the host's last pose (not if the run failed, or drew nothing). An offscreen-presenter config with `[host]` runs so too without `--headless`. `--frames` and `--identify` are refused (the host drives it); with `--clear` the host isn't used, and Fovea says so.
- **Paced by its own clock:** with no display to pace it, the loop sleeps to the next 60 Hz deadline (as it already did when nothing was drawable). On a software Vulkan driver (lavapipe) a frame can take longer than a period, and the loop counts it missed, as on screen.
- **Tried:** `App.HeadlessFollowsAHost`: Fovea headless and `cigi-test-host` started together (a CMake script), on ports of their own: the host's entity updates taken (at least 60 in 4 s), Start of Frame messages sent, no validation messages, the last frame written. `--frames` with a host refused; `--clear` with a host saying it isn't used. By hand: 480 frames on lavapipe in 8 s, 378 entity updates, one Start of Frame for each frame; a port taken: the bind refused and no read-back error after it. The whole suite as before (the loop moved, unchanged). Mutation: headless with `[host]` routed to the reference scene again: the test fails.
- **Review** (a fresh reviewer, each finding checked; fixed): a failed start also printed a read-back error (dumped though nothing was drawn); `--frames` with a host was ignored; `--clear` with a host dropped it silently and its refusal named the wrong reason; `usage()` lacked the mode; the offscreen presenter's behaviour with `[host]` was undocumented; the test claimed a Start of Frame per frame, matched "10 validation messages" as "0", and wasn't in CI's slow tests.

## D-045 A jump in time or place takes its exposure at once

**Status:** Accepted (2026-11-20)

The exposure eases toward its target with a time constant of a second (D-031), as eyes adapt, by the frame clock. A user saw it wrong on site: after the time of day was set, the picture lagged a few seconds behind; and jumping to a place, or freezing, sometimes washed the screen out white for a few seconds before it came back. Reproduced against a host (headless, D-044, each frame's mean brightness read back): with the clock set from 17:00 to dusk, the frame's mean fell from 136 to 69 and took about 4 s to reach 108; set back to day, it rose to 179 and took about 6 s to fall to 136. From night to day the exposure is about 18 stops off: white for many seconds (the user saw ten or more), and longer where the frame rate is below 60 (it eases by frames). An exercise applied sets its time of day, and its placement moves the eye: a "jump to a place" is both.

- **A jump takes the target at once**, as the first frame always has: the sun more than half a degree from the last frame's (it moves a quarter of a degree a minute: more is the clock set), or the first view's eye more than a kilometre from the last frame's (60 km/s: a reposition). Between jumps, the exposure eases as before: the sun setting, a climb, the world moving on.
- **A jump takes the target itself** (`cs_exposure`, with the frame's easing at 1), as the first frame does: easing all the way, a + (b - a) 1, missed it by up to 9 units in the last place (the review's finding).
- **Not detected:** weather set by the host at once (an overcast arriving) eases as before; a reposition of under a kilometre at the same time of day changes the light little.
- **Freezing:** the user also saw it after a freeze. A freeze stops the host's ephemeris (the sun stops) and moves neither the sun nor the eye, so it isn't a jump, and it wasn't reproduced: what was seen likely came with a time set or a placement (an exercise applied does both). A freeze alone did it too, by another cause: D-047.
- **Tried:** `Sky.AJumpTakesItsExposureAtOnce`: after day frames, the clock set to night gives night's exposure bit for bit, as a renderer drawing only night from its first frame (about 18 stops from day's); the eye 10 km up gives that place's bit for bit; 900 m up eases under a tenth of the way to its target. Mutations, each caught: the sun's jump not seen; the eye's not seen; every 100 m a jump. Against a host: set to dusk, the frame's mean went from 136 to 108 in a frame; back to day, from 108 to 136.

## D-046 The sky far above the tone map's shoulder goes toward white

**Status:** Accepted (2026-11-20)

Issue #98: at dusk the low sun and the sky near it looked like a flat, strong orange. Rendered looking west at KHSV with the sun 11, 3 and 1 degrees up: the sun's disc showed as a small dark orange dot, darker than the glow around it. The tone map (D-031, milestone 6 step 8) applies its curve to a colour's brightest channel and scales the others with it, so a colour keeps its hue however bright: a deep orange disc, its red pinned at 1, kept its green and blue low, and showed less bright than the paler sky beside it. Film and the eye take light far above their range toward white.

- **The sky alone goes toward white:** in the scene pass, where the sky (and its sun and moon discs) is drawn, once exposed: from its brightest channel at 4 (four times the curve's shoulder: the curve at 0.97 there) to all of it at 32, the colour moves toward the grey of its own luminance (`sky_toward_white`). The tone map then takes it toward white. Below that, nothing changes.
- **Not in the tone map:** tried there first (the whole frame), it turned the airport's red lights near white (`TerrainRender.AirportLightsShowAtNightWhereAndAsTheyShould` failed: a red seen beyond the threshold, a PAPI's red, both near white). A PAPI's red and white is a pilot's cue, and D-031 kept lights' colours on purpose; the sky alone is what #98 saw. Lit surfaces, lights and particles keep their colour however bright.
- **Tried:** `Sky.TheSunAtDuskIsWhiteAndBrighterThanTheSkyBesideIt`: the sun 3 degrees up, two degrees across centred on it: its disc (255 255 255), the sky 0.75 degrees above its centre (255 214 191; 255 167 91 with D-060's haze), still coloured. Without the change: the disc (255 177 71), and the test fails. Every golden image (day and night), the airport lights' test and the other sky tests pass unchanged.
- **Left as it is:** with the sun on the horizon, the brightest glow is a little above it, with orange below: the sky model's own shape (the extinction toward the horizon), which the whitening makes plainer.
- **Released with D-060 (2026-11-30),** parked till then. `sky_toward_white` moved to `atmosphere.slang`. Its thresholds are on the scene's exposure; a view's own `exposure` (the tone map's) moves them against the curve, which no default config does (a review's point, left). Not extended to the haze's light in front of the ground: tried (that light alone, exposed, taken toward white), at KHSV at dusk it changed nothing at 20 km and at most 11 levels of dark ground near the horizon at 150 km, no seam either way, and no test could tell it from without.

## D-047 A frozen entity's pose stays a number, and light that isn't one leaves the exposure

**Status:** Accepted (2026-11-20)

On site, a few times, pressing freeze turned the screen white for ten seconds or more; most freezes didn't. Reproduced with a host freezing and running forty times: three of the forty went white. The frames show why. A frozen host sends the same pose every frame. `pose_at` took the rotation between its two samples, cur × inverse(prev): with two equal samples its axis part is exactly zero, but its w can round to just below 1 (it depends on the attitude: yaw 0, pitch −15.9, roll −30 does it). The angle, from w alone (acos), came out small but not zero, so the axis, normalised from zero, was NaN, and the eye with it, every frame of the freeze. The light read at a NaN eye is NaN; `max(NaN, 1e-12)` is 1e-12 on a GPU, the far end of the night floor, so the exposure eased up toward it, and when the host ran again the picture was white, coming back as it eased down.

- **The angle from both parts:** 2 atan2(|axis part|, w), and the axis only where its length is above zero. Equal samples give an angle of zero and the pose as sent, at every attitude.
- **Light that isn't a number leaves the exposure as it was** (`cs_exposure`): whatever else makes a NaN eye or light one day, it can't drive the picture white. Tested on its bits (exponent all ones), since without SPIR-V's float controls a driver may assume no NaN and fold `isnan`/`isinf` and unordered compares away (the review's finding). Before any exposure, a neutral one (1), the state untouched, so the first good frame takes its own at once (a first NaN frame had left it about 40 stops over).
- **Tried:** `PoseAt.AFrozenEntityStaysFiniteAtEveryAttitude` (4500 attitudes, two equal samples): fails before the change (yaw 0, pitch −15.9, roll −30), passes after. `Sky.LightThatIsntANumberLeavesTheExposure`: three NaN frames keep the exposure, the next good one goes on from it; `Sky.LightThatIsntANumberFirstLeavesNoExposure`: a NaN first frame leaves 1, and the next good frame matches a fresh renderer's first.

## D-048 Visibility is the WMO's meteorological optical range

**Status:** Accepted (2026-11-20)

Over KHSV at dusk the scene looked far too hazy: a user judged that what a host set as 20 to 50 km looked like thick haze, and that Fovea's 200 km looked like an ordinary clear day. D-030 had set the aerosols from a visibility by Koschmieder's 3.912 / V, its threshold contrast 0.02, named but not read from any source.

- **The WMO's definition:** the meteorological optical range, MOR = ln(1/0.05) / σ ≈ 3 / σ [WMO18, section 9.1.4, equation 9.6]: the distance at which a black object's contrast against the horizon falls to 0.05 [WMO18, equations 9.9 and 9.10]. The guide says Koschmieder, followed by Helmholtz, proposed 0.02 in 1924, that other authors proposed values from 0.0077 to 0.2, that for aeronautical requirements "it is taken as 0.05" [WMO18, section 9.1.3], and that "MOR has been formally adopted by WMO as the measure of visibility for both general and aeronautical uses" [WMO18, section 9.1.3]. Hosts' visibilities (a weather report's, a scenario's) mean that. `with_visibility`, and the fog, rain and snow bands, now take ln 20 / V (`kExtinctionTimesVisibility`): for the same number, 23% less extinction than 3.912.
- **Hillaire's default atmosphere is clearer still:** its aerosols, as Bruneton's code has them [B17: extinction 5.328e-3 over the 1.2 km scale height, 4.44e-6 per metre, scattering 0.9 of it], with Rayleigh's 13.558e-6 in green [H20, table 1], give an extinction of 18.0e-6 per metre at the ground: a MOR of about 166 km by the WMO's equation. That is near what the user picked by eye. Rendered again with ln 20, 150 km looks as the old 200 km did. So the haze was the visibilities asked for, made a third heavier by the older threshold: a clear day is set as 150 km or so, not 50.
- **Dense aerosols are untested by the model's author:** he tested denser air (50 times, Rayleigh: [H20, figure 7]) but not a dense aerosol with g 0.8, and writes that the multiple scattering "drifts from ground truth due to dense atmosphere or strong anisotropic phase function" [H20, section 8], and "when using very high scattering coefficients, the hue can be lost" [H20, section 6]. At 20 km the aerosols are about 30 times his default's. Not changed here; a reason to check hazy skies against a reference before trusting their look.
- **A slip in a source, likely:** [H20, table 1], citing [Bru17a] (Bruneton's evaluation of eight clear-sky models, not read), gives the Mie absorption as 4.40 (×10⁻⁶ per metre). [B17]'s code gives the extinction as 4.44 and the absorption as 0.444 (scattering 0.9 of the extinction); an absorption of 4.40 beside a scattering of 3.996 would be an albedo of 0.48. So 4.40 reads as an extinction mislabelled, not checked against [Bru17a]. Fovea keeps [B17]'s, as it did. (Read literally, as an absorption, the default's MOR would be about 136 km rather than 166.)
- **Koschmieder's law, by the guide, holds only where "the scatter coefficient is independent of the azimuth angle and ... there is uniform illumination along the whole path" [WMO18, section 9.1.4]**: looking toward a low sun it doesn't, and the haze there is brighter than a visibility alone says. That is physics, kept.
- **Tried:** `Sky.VisibilityIsWhereTheHazeLeavesFivePercent`: along a level ray from sea level, the transmittance falls to 5% at 20.2 km with the visibility set to 20 km and at 41.8 km with 40, within 10% (Koschmieder's 3.912 would put it at 77%). The airport lights' fog test takes 613 m, the fog its 800 m gave before (800 × ln 20 / 3.912). The golden images are regenerated: the sky a little bluer, far ground a little clearer.

Sources (each read for this, 2026-11-20, except where said):
- [WMO18] World Meteorological Organization, *Guide to Instruments and Methods of Observation* (WMO-No. 8), Volume I, Chapter 9, "Measurement of visibility", preliminary 2018 edition (old.wmo.int, CIMO-Guide, Prelim_2018_ed, 8_I_9_en). Sections 9.1.1 to 9.1.4, equations 9.6 and 9.9 to 9.10. The current edition was not read.
- [H20] S. Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique", Computer Graphics Forum 39(4) (EGSR 2020), the author's copy: section 4 and table 1, sections 5.5.1, 6 and 8.
- [B17] E. Bruneton, *Precomputed Atmospheric Scattering: a New Implementation* (2017), github.com/ebruneton/precomputed_atmospheric_scattering, `atmosphere/demo/demo.cc`, the constants kMieAngstromBeta, kMieScaleHeight and kMieSingleScatteringAlbedo. [H20]'s [Bru17b].
- [Bru17a] E. Bruneton, "A Qualitative and Quantitative Evaluation of 8 Clear Sky Models", IEEE TVCG 23(12) (2017): [H20]'s source for table 1. Not read.
- Koschmieder's 1924 paper was not read: what it proposed is as [WMO18] gives it.

The defaults (`[environment] visibility_m`, 50 km) are left as they are: a host or config sets the day it wants. D-040's rough check of the dust's extinction uses [LS16]'s 2% (3.9); by the guide's 5% its figures are 23% lower, its conclusion unchanged.

## D-049 Particles are packed in the CPU's memory, then copied to the GPU's

**Status:** Accepted (2026-11-21)

On KHSV's IG, 20 000 puffs (Mews's `puff-sender.py`) brought Fovea to about 1 frame a second, and its HAT/HOT answers (sent with each frame's Start of Frame) came too late for the host. Measured on an NVIDIA GeForce RTX 5070 Ti, three 1920x1080 channels as KHSV's, the eye inside the test ring: a frame took 206 ms, its GPU work about 30 ms; the rest was the particles' pack on the render thread, 560 ms in a sample. The pack wrote each particle straight into the frame slot's buffer, allocated for sequential host writes (`VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT`: write-combined, or the GPU's own memory where the host can map it), then read every one back from there for the particles' centres and the light space (D-041). Reads from such memory are uncached; on lavapipe it is ordinary memory, which is why no test saw it.

- **Packed into vectors of the CPU's** (`ParticlesGpu::packed_`, `packed_origins_`, sized at construction: no allocation on the render path), read there, then copied to the slot's buffer in sequential `memcpy`s (the origins, the particles; the light space as before). A rule for what follows: anything packed into a buffer made for sequential host writes is built in the CPU's memory and copied whole, never read back (the review found no other such read in the renderer: models and terrain write whole records, and the two readbacks are made for random access and invalidated).
- **Measured on the RTX 5070 Ti, the same run:** the pack 560 ms to 0.9 ms at 20 000 puffs; the frame 206 ms to 31.9 ms (GPU-bound now: the particles 8.6 ms an output). 1000 puffs: 60 Hz, 0.6 ms an output.
- **What holds 60 Hz there** (three outputs, the GPU's whole frame, of 16.7 ms): 5000 puffs at full resolution 12.4 ms; 20 000 at `resolution = "half"` 13.8 ms (the particles 7.8 ms of it); `self_shadowing = false` barely helps (fill-bound: 20 000 at full, 29.8 ms); half resolution with 8 slices and no detail, 10.7 ms. The levers D-042 left unmeasured, now measured once; a frame-time guard (dropping particles or detail when a frame runs long, so no host's stream can stall the IG or its HAT/HOT) is still to come.

## D-050 The 8-bit output is dithered

**Status:** Accepted (2026-11-21)

A user saw dust lit from the side, at dusk on KHSV's IG, as stripes. Rendered on an NVIDIA RTX 5070 Ti (the test ring, the sun 3 degrees up, from the side), the dust's brightness falls from about 128 to 92 across 480 pixels, a step of the 8-bit output every dozen pixels or so: each step a band a step lighter than the next. A value held for 8.4 pixels on average along a row.

- **Not the self-shadowing's slices (D-041), tried first:** each particle took the part of its own slice nearer the light than itself (a second light buffer, its slice's alone, and its place in the sorted slice), so the light fell off through a slice rather than at its edge. The column profile across the dust was the same before and after (no step between columns over 0.6 of a level, its mean second difference 0.032 both), so the bands weren't there: dropped, its cost (a second light pass a slice) not worth paying.
- **A dither before the 8-bit target rounds:** in the tone map (`fs_tonemap`), once encoded for a UNORM target (every swapchain and offscreen output Fovea makes), each channel moves by the difference of two uniform numbers (triangular, up to a step either way), from an integer hash of the pixel's coordinates and the channel, the same every frame so nothing shimmers. A channel the tone map leaves at exactly 0, or clips to 1, is left alone; night's sky isn't black (its airglow, D-031), so it is dithered, where dark gradients band most. `--clear` and `--identify` don't pass through the tone map: their colours stay exact. An sRGB target encodes after the shader, where a dither can't go evenly, and isn't dithered: Fovea asks for UNORM, and gets sRGB only from a surface without it. A 10-bit UNORM surface would get a dither of about 4 of its own steps: harmless, larger than needed. Near 0 and 1 the clamp drops half the noise, lifting the mean by under a tenth of a step: not visible.
- **Tried:** the same render dithered: a value holds for 2.7 pixels along a row, and the bands are gone to the eye; the broad variation left is the dust's own. Every golden image passes within its tolerance (4 levels). The shadow test's acne check (`TerrainRender.APostsShadowFallsWhereTheSunPutsIt`) sums a pixel's three channels along sunlit ground: the dither alone moves that sum up to 6, so its bound is 3 + 6 (acne is a shadow's darkness, tens).
- **Left for later (the review's finding):** three tests compare single pixels against tight bounds that the dither eats into, passing where their pixels fall (measured with and without it): the rain's shadow (31 against 33, within 3), the fog's post foot (621 against 619, within 6), midnight's walls (within 2, the red channel alone). Not flaky (the dither is the same every frame), but a change of camera or size could tip them; each to read a small patch's mean, as `ParticlesRender.WithoutSelfShadowing` does, with care where its pixel is a thin post.

## D-051 The noise can eat into each particle: `erosion`

**Status:** Accepted (2026-11-21)

Few or small puffs, dense, read as balls (a site's 1000; D-052's preamble): D-043's detail multiplies a particle's density, so its outline stays a sphere's wherever the dust is thick enough to show.

- **`[particles] erosion`** (0 to 1, 0 by default): the field subtracted from each particle's s = 1 − r² (1 at its centre, 0 at its surface), after [SV15]'s clouds ("subtracting the second 3d texture at the edges of the cloud", slide 39; read for D-043), stretched back: density × saturate((s − t)/(1 − t) × 4), t = erosion × (1 − n). The particle ends where s = t: anywhere from its surface (the field high) in to √(1 − erosion) of its radius from its centre (0.63 at 0.6). Eroding only the base's outer shell (r² past ⅔) was tried first: small, dense puffs are mostly core, and stayed balls (rendered, 1000 puffs, an RTX 5070 Ti).
- **The mass given back:** `erosion_gain`, on the CPU when the look changes, from a histogram of the detail volume as the GPU stores it: the density integrated over the particle without erosion over with it (512 shells of equal volume × the histogram's levels). The shader takes 8 samples a chord when eroding (4 lost 14 % of a thin puff's cover: the eroded edges are sharper than the detail's variation; 8, 4.6 %).
- **Tried:** `ParticleErosion.TheGainGivesTheMassBack` (1 at 0; rising; the field all 1 still trims the ramp's outer quarter, a gain under 1.1); `ParticlesRender.ErosionKeepsTheMass` (a thin puff's cover within 8 %, measured 4.4 % less; with the gain taken out it fails); `ParticlesRender.ErosionBreaksTheOutline` (the cover along a ring at 85 % of the disc varies 0.70 detail alone, 1.57 eroded).
- **The user's choice:** 0.6 with 1 m features ("the middle row"), as a switch. With the volume (D-052) it carves the cloud's edge, not each puff's.

## D-052 Particle volumes can be drawn as a volume: `renderer = "volume"`

**Status:** Accepted (2026-11-21): built behind `[particles] renderer = "puffs" | "volume"` (puffs the default), measured, and chosen by the user for its look ("a great cloud model compared to our previous attempt"). Proposed first; what was built, and how it differs, is below the proposal.

Drawn as puffs (D-040 to D-043), a dust cloud reads as a heap of balls when its puffs are few or small and dense, as a site's 1000 did (seen there, and rendered on an RTX 5070 Ti, 2026-11-21): each puff is drawn on its own, so the cloud's outline is the puffs'. Noise in each (D-043) and eroding them (D-051) disguise it; a volume removes it. D-040 kept "a volume filled from the particles each frame and marched" as the fallback for cost; this is it, for the look.

What the sources do (each read for this, 2026-11-21; pages as below):
- **Frostbite's volumetrics [H15]** are a frustum-aligned volume ("Frustum aligned 3D textures", default "8x8 volume tiles, 64 Depth slices", slide 12): participating media voxelized into it (scattering, extinction; "add" as they're linear), lit "1 sample per froxel" (slides 18-20), integrated per slice analytically (slides 28-30). Particles are voxelized too, but for their **volumetric shadows**, not to draw them (slides 40, 53-56): one compute thread a particle, `InterlockedAdd` into a uint volume ("Extinction of 1.0f maps to 2048u"), converted and added to the float one; the default a trilinear 2x2x2 splat (points "too noisy"), "High quality" writing every voxel in the sphere ("brute force", "very divergent"); "extinction conservative": the extinction divided by the voxel's volume, or coarse cascades "overshadow" (slide 56). Shadows of the media in a separate camera-following extinction clip-map, marched into "volumetric shadow maps" that "store transmittance" (slide 38). Cost on PS4: 1000 particles voxelized 0.03 ms default, 0.25 high quality (slide 41).
- **Wronski [W14]** first tried a "cuboid aligned to world space coordinates": temporal filtering was easy, but marching it "required multiple samples, was slow and produced aliasing" (p. 25); he moved to frustum-aligned, "exponential depth distribution", 160x90x64 or x128, 50 to 128 m (p. 25), about 1.1 ms (p. 47); density from "one octave of Perlin noise" (p. 37); a particle system could inject density (p. 67).
- **Frostbite's clouds [H16]:** the energy-conserving integration of a step, ∫exp(−σt x) S dx = (S − S exp(−σt d))/σt (§5.6.3, equation 17), extinction clamped to an epsilon; the sun's light by ray-marching toward it from each sample, four samples at growing distances (p. 36); multiple scattering by Wrenninge et al.'s octaves, "a <= b" (p. 41; as D-040 already does, from [WKL13]); aerial perspective applied once at the transmittance-weighted mean depth (equation 21, p. 43). Temporal reprojection used for clouds (p. 36); [H15] (slide 26) and the Unreal documentation both warn animated media leave trails.
- **Horizon Zero Dawn's clouds [S15]:** detail noise per sample (32³ Worley, curl), eroding at the edges (slide 39; D-043, D-051); the sun's light from 6 samples in a cone (pp. 85-86).

**The proposal** (a synthesis of the above, not any source's design):
1. **One box in the world, shared by every view:** the particles' bounds, capped (to 256 m a side to start), at a fixed voxel count (128³ to start: 0.25 to 2 m a voxel), not a frustum volume per view. Fovea draws one cloud into several views (three at KHSV): one injection and one lighting volume serve them all, and the noise's billows stay put in the world. Against it, [W14]'s experience: marching a world box takes more samples and aliases. Accepted for now, with a per-pixel jitter of the march's start (fixed per pixel, as D-050's dither: no shimmer); measured before chosen.
2. **Injection:** a compute pass, a workgroup per particle over its voxels, each voxel taking the particle's density (its base, D-043's softened sphere, at the voxel's centre) times its extinction, added in fixed point with atomics into a uint volume, then converted ([H15]'s method, its "high quality" sphere fill, as these spheres span many voxels). Extinction conservative: a particle's optical depth summed over its voxels equals its own ([H15] slide 56). The fade (D-040) and the bulk density as now.
3. **The sun's light:** a transmittance volume (64³ to start) over the same box, marched toward the sun from the density volume once a frame, for every view ([H15] slide 38's volumetric shadow maps); the sky's light and the octaves (D-041's lighting) as now.
4. **The view's march:** per pixel (at `resolution`, half by default for the volume), through the box from the eye to the scene's depth, in steps of about a voxel; at each, the density from the volume (trilinear), its detail and erosion from the noise field (D-043, D-051) for what a voxel can't hold, its sun light from the transmittance volume; integrated by [H16]'s equation 17; aerial perspective at the transmittance-weighted mean depth ([H16] equation 21) from the scene's existing volume (D-030).
5. **No temporal reprojection** to start: the dust moves every frame ([H15], Unreal: trails).
6. **Measured before chosen:** its GPU time at 1000, 5000 and 20 000 puffs over three 1920x1080 views, on an RTX 5070 Ti and KHSV's RTX A6000, against the puffs'; the look side by side (stills and video); the eye inside the cloud (brownout) and outside it. Kept if it looks better within the frame's budget; the puffs stay as the default and the fallback.

Open: the box's cap and voxel count against the cloud's size (a brownout's tens of metres around the eye, or a dust trail hundreds long); a cloud larger than the cap (nearest first, or two levels as [H15]'s clip-map); whether the march's sample count holds at 60 Hz without reprojection.

**As built** (`shaders/particles.slang`'s volume section; `ParticlesGpu::record_volume`):
- **The box** (`volume_space`): a cube of `volume_size` (128) voxels a side, the sun's `volume_light_size` (64); its voxel a power of two of metres, the smallest holding the packed particles' bounds (centre ± radius) with a voxel to spare each side, at most `volume_max_m` (256) a side; its corner on a multiple of the voxel in ECEF, in doubles. So the grid stays put in the world: fitted afresh to the bounds each frame (built first) it moved by fractions of a voxel, and moving dust flickered (the user, from a video). Fixed in the renderer for now, not in `[particles]`.
- **Injection** (`cs_volume_inject`): a workgroup of 64 a particle over its voxels' bounds, each voxel taking its base (D-043's softened sphere) at the voxel's centre, scaled so the weights sum to the particle's optical volume (extinction × 4/3 πr³) exactly; `InterlockedAdd` in fixed point (65 536 to 1 per metre; [H15] slide 54 has 2048, which rounded a small, thin particle's share away). Summed at the voxels' centres alone, a particle one or two voxels across kept anywhere from 0.6 to 1.8 of its dust, changing as it moved (the review's CPU model; on lavapipe a moving 1.2-voxel particle's cover swung 2278 to 4101): flicker. A particle under one voxel's radius goes into the eight around it by their trilinear weights. Over 65535 particles, the dispatch's second dimension.
- **Spread** (`volume_spread`, 1 by default, the renderer's for now): each particle's radius times this as it's added, its density over the cube of it, its mass kept, so sparse particles merge into one cloud, as a fluid's particles are smoothed onto a grid. Puffs a site's dust sim sends apart read as separate balls (the user: "flickering circles"); 2 merges them, 3 makes a haze.
- **Built at the first view drawn each frame** (any may be skipped, a minimised window), once.
- **The sun** (`cs_volume_sun`): from each of its voxels toward the sun, a step a density voxel, nearest, to the box's edge: the optical depth, sampled filtered by each view. The moon and sky as the puffs' (D-041).
- **The march** (`fs_volume`, a full-screen pass into the particle image, composited as before): the ray from the view's matrix rows (no translation: d ⟂ row0 − x row3 and row1 − y row3); the box's span, cut at the scene's depth as the puffs' are; steps of about a voxel (at most 256), started at a fixed per-pixel jitter; [H16]'s equation 17 per step; stopped once the transmittance is under 0.001 (which makes the eye inside dense dust cheap).
- **Detail at the cloud's edge, not each puff's:** the noise (D-043) per step, faded toward its mean where its features are under 4 of the particle image's pixels across; the erosion (D-051) against how deep in the cloud the point is, s = 1 − e^(−2σ/σ̄) with σ̄ the particles' mean extinction once spread, with the field at three times its size: billows. Per metre instead (built first), thin dust was erased whole (the review: a thin puff's cover went from 25 031 to 0). The detail's fine octaves for the erosion too (tried first) gave a thick cloud's surface dark specks and strands, "fur" (the user); coarser, soft billows, which the user preferred. The mass given back by `volume_erosion_gain`, D-051's integral for this s and two independent fields.
- **Formats:** the density and sun images R32F where it can be stored to and read without a format (Slang's `RWTexture3D<float>`) and filtered, else R16F; neither, and the renderer refuses the volume at start.
- **No temporal reprojection**, as proposed.

**Measured** (an NVIDIA GeForce RTX 5070 Ti, three 1920x1080 views at half resolution, the particle pass's GPU time summed over the three, the box's passes included in the first view's, Mews's `puff-sender.py`'s ring; the erosion 0.6, 1 m):

| Particles | Puffs, eye inside | Volume, eye inside | Puffs, 55 m off | Volume, 55 m off |
|---|---|---|---|---|
| 1000 | 0.9 ms | 0.5 ms | 0.7 ms | 0.6 ms |
| 5000 | 2.5 ms | 0.3 ms | | |
| 20 000 | 8.6 ms | 0.3 ms | 3.1 ms | 0.7 ms |

The box's three passes take about 0.1 ms at 20 000. The whole frame's GPU work, three views, about 6 ms at 20 000 either way off the dust. KHSV's RTX A6000 not yet measured.

**The look** (stills and a video, the eye inside and outside, day and dusk, rendered on that GPU): from inside, one continuous cloud, without the puffs' outlines and seams; side-lit, no slices' steps; from outside at 1000 puffs, the carved edge breaks the balls into ragged masses (at 20 000, with coarse carving, soft billows).

**Tried** (on lavapipe, validation on):
- `ParticlesVolume.APuffDrawsAsTheSamePuff`: a thin puff's total cover as a volume within 20 % of the puffs' (25 047 against 24 732).
- `ParticlesVolume.PuffsLandWhereThePuffsDo`: the centroid of two puffs' cover within 1.5 pixels of the puffs' (0.1 to 0.7); with the ray's y flipped, one gone and the other 10 pixels off.
- `ParticlesVolume.AMovingPuffKeepsItsDust`: a 1.2-voxel puff stepped diagonally through a voxel, its cover within 12 % (3148 to 3298); without the weights' sum, 2278 to 4101.
- `ParticlesVolume.ErosionKeepsTheMass`: a thin puff's cover within 15 % eroded (24 974 against 24 939).
- `ParticlesVolume.ErosionBreaksTheCloudsEdge`: the cover along a ring at 85 % of a dense puff's disc varies 0.712 with the detail alone, 0.824 eroded, 0.709 with the erosion taken out (bar 1.12×).
- `ParticleVolume.TheBoxCoversTheParticlesAndStaysPut`: the box covers them, its voxel a power of two, its grid the same from an eye 3.8 m away.
- `ParticleErosion.TheVolumesGainRisesWithTheErosion`; the config's `renderer`.
- Reviewed by a fresh agent: the frames in flight (the shared images ordered by the next frame's barrier on the one queue, sync validation clean), the barriers, the atomics, the descriptors and the dispatch found sound; its findings (the per-metre erosion, the conservation, the first view, the fixed point, the formats, the fade at half resolution, a NaN at a zero direction) fixed as above.

**Spread stays 1** (the user's choice, 2026-11-21): stretching the puffs is a departure from the data the simulation sends; a cloud that reads as balls is the sender's to fix, by sending puffs that overlap. `volume_spread` remains in `ParticleQuality` for tests, not in `[particles]`.

**Open:** `self_shadowing = false` doesn't apply to the volume (its sun pass is always made); the box's cap, voxel count and spread as `[particles]` keys (a dust trail longer than 256 m is cut to its middle's box); a cloud larger than the cap, nearest first; KHSV's A6000.

Sources (read for this, 2026-11-21, from the authors' own files):
- [H15] S. Hillaire, "Physically Based and Unified Volumetric Rendering in Frostbite", SIGGRAPH 2015, Advances in Real-Time Rendering in Games (slides with notes): slides 12-41, 53-56.
- [W14] B. Wronski, "Volumetric Fog: Unified Compute Shader Based Solution to Atmospheric Scattering", SIGGRAPH 2014, Advances in Real-Time Rendering in Games (slides with notes): pp. 25-47, 56-60, 67.
- [H16] S. Hillaire, "Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite", SIGGRAPH 2016 course notes: §5.5-5.6, pp. 36-45.
- [S15] A. Schneider and N. Vos, as D-043 (slides 33-39, 61-66, 85-95).
- Unreal Engine documentation, "Volumetric Fog" (read through a summary, not verbatim).
- Not read: Pixar's "Production Volume Rendering" (2017), Wrenninge et al. 2013 itself beyond what D-040 records, Jansen 2010 (Fourier opacity maps), Salvi 2010 (adaptive volumetric shadow maps).

## D-053 Particles are anisotropic Gaussians

**Status:** Accepted (2026-11-22, the user's choice: "I'm not super concerned with backwards compatibility with spheres").

The particle stream's 0.2 adds clusters: anisotropic Gaussians, each with its covariance, a diffusivity and its total extinction cross-section (Mews's `puff-stream`, which explains the choice). Fovea now draws every particle as a Gaussian. A cluster is drawn as sent. A puff becomes the Gaussian with σ half its radius and its mass; its extinction is the mass times `extinction_m2_per_kg`, and the stream's README gives that conversion. The softened sphere (D-040, D-043) is gone from both renderers.

- **Representation:** each particle is kept on the GPU as its whitening transform W = L⁻¹, where Σ = LLᵀ (Cholesky), lower triangular in 6 floats. In whitened coordinates y = Wx it is a round unit Gaussian, so the sphere's intersection carries over: the 3σ ellipsoid is the sphere |y| = 3 (Haines et al.'s precise roots, as before).
  - The optical depth along a ray within it is exact: a Gaussian in the ray's parameter, integrated by erf.
  - erf is Abramowitz and Stegun's 7.1.26. It is cited from memory, but its error is tested: 4.1 × 10⁻⁷ against std::erf in floats.
  - The light pass gives each texel the Gaussian's optical depth along the light through it, exactly, over the whole line.
  - The volume adds each Gaussian into its voxels out to 3σ, scaled to its cross-section exactly, as D-052's conservation did for spheres.
  - Detail (D-043) is sampled along each ray, weighted by the Gaussian.
  - The per-particle erosion (D-051) takes s as the Gaussian's density relative to its centre, so it eats where the particle is thin. Its mass gain is integrated over the Gaussian.
  - The volume's erosion takes its reference as the particles' mean peak extinction coefficient.
- **Why the whitening rather than a projected 2D ellipse (Kerbl et al. 2023's EWA splat):** the eye is often inside the dust, where a projection's affine approximation fails. A ray through the Gaussian is exact anywhere, and the scene's depth cuts it as before.
- **Floor and cap** (the stream asks readers to set and say them):
  - (5 cm)² is added to every particle's variances, so a tiny one isn't a sub-pixel point of extreme density.
  - One whose 3σ bound is past 2 km isn't drawn.
  - The bound is 3√(Gershgorin's bound on Σ's largest eigenvalue). It is at most √3 times too large, and only for a strongly correlated Σ.
- **Gone:** the volume's `volume_spread` (D-052; the user chose 1). Gaussians overlap smoothly, and a sender wanting one cloud sends ones that overlap.

**Tried** (on lavapipe, validation on):
- **The codec and adapter:** `PuffStream.RoundTripsClusters`; `PuffAdapterTest.ClustersAreKeptAndBadOnesRefused` (four bad records refused: not positive definite, a negative extinction, a NaN, a negative diffusivity; a puff with the same id replaces it).
- **The maths:** `ParticleGaussian.ErfIsCloseEnough`; `WhiteningMakesItRound` (WΣWᵀ = I within 10⁻⁵; the bound at or above the largest eigenvalue by power iteration; one not positive definite refused); `ItGrowsByItsDiffusivity`.
- **A stretched cluster** (`ParticlesGaussian.AStretchedClusterLooksStretched`: σ 4 m east, 1 m north and up, seen from the south):
  - footprints 62 × 10 and 67 × 12 pixels;
  - total cover 6542 as puffs, 7009 as the volume (7 % apart).
- **A tilted cluster** (`ATiltedClusterLeans`: σ 4 m along east-up, 1 m across):
  - its cover's correlation is −0.85 as puffs and −0.84 as the volume, against the projected covariance's −0.88;
  - with the shader using Wᵀ instead of W, −0.66, and the test fails.
- **The existing particle tests,** on Gaussians now: puffs against the volume, 24 380 and 25 710 cover. Erosion's gain, with the field all 1, is 1.2712 against an independent integral's 1.27119.

**Review** (a fresh agent's; each finding checked before it was fixed):
- **Precision.** The line integral's closest approach was |cw|² − m²a, two nearly equal numbers. That put a small or far particle's optical depth off by 15 % at σ 0.5 m and 500 m, and 7500 % at 5 cm and 1 km (the review's float emulation). It is now |cw − m dw|², under 1 % off.
- **The volume's cost.** A large particle's normalising loop ran over its whole bound, up to billions of iterations for one near the cap, enough to trip a GPU timeout. Its loops also weren't clipped to the box. Now:
  - a particle over 8 voxels in bound takes its sum analytically, (2π)^1.5 √det Σ · 0.970709 / voxel³, so each voxel holds peak / 0.970709 · exp(−q / 2);
  - smaller ones are still summed (at most 17³ samples), to keep their cross-section exactly anywhere on the grid;
  - the injection is clipped to the box.
- **Totals.** The puffs' view pass integrated within 3σ, 97.07 % of the extinction, while the volume normalised to 100 %. The view pass now divides by 0.970709 too.
- **Erosion.**
  - The per-particle s was the Gaussian's own density w, which trimmed everywhere past 1.7σ, even with the field high. It is now 1 − ρ²/9, ρ in σs: the sphere's ramp, so only the outer edge goes where the field is high.
  - The volume's reference was the mean of the peaks, which one tiny dense particle dominates. It is now the cloud's mean density, Σ extinction / Σ (extinction / peak).
- **The cap.** A particle reaching the cap popped out. It now fades out over the last 400 m of bound.
- **Tests.** A light-pass mutation (its optical depth quartered) and the dropped bound scale passed every test before. Now:
  - `BothRenderersShadowAlike` compares how much a caster darkens a receiver in the two renderers, two independent computations: 0.107 as puffs against 0.073 as the volume. With the light pass quartered, the puffs' darkening is 0.044, below the test's 0.8–1.8 times the volume's.
  - New tests cover a cluster replacing a puff, the determinant threshold and the cap's fade.
- **Stale sphere wording** in the shader, the integration guide and the architecture, fixed.

Re-measured (lavapipe) after the fixes:
- a stretched cluster, 6722 cover as puffs against 7011 as the volume (4 %);
- a puff, 25 099 against 25 701 (2 %);
- erosion's gain, with the field all 1, is 1.02255, matching an independent integral.

**Open:**
- **Shadow strength:** the two renderers' shadows differ by about 1.5×. The puffs' light buffer (512²) is finer than the volume's sun volume (48³ in the test), which is marched nearest-voxel.
- **Blending order:** the puffs' renderer's sort is still by centre (D-041), so two large overlapping Gaussians can blend in the wrong order. Kerbl et al. note the same "popping" from their per-tile sort (p. 10).
- **Cost:** a puff's bound is now 1.5 times its old radius, so it covers about 3.4 times the voxels and 2.25 times the quad area. Re-timed on the RTX 5070 Ti (three 1920×1080 views at half resolution, the particle pass summed over them, Mews's `puff-sender.py` ring, the GPU idle before):

  | Particles | Puffs, D-052 | Puffs, now | Volume, D-052 | Volume, now |
  |---|---|---|---|---|
  | 1000 | 0.9 ms | 1.6 ms | 0.5 ms | 0.55 ms |
  | 5000 | 2.5 ms | 5.4 ms | 0.3 ms | 0.34 ms |
  | 20 000 | 8.6 ms | 20.0 ms | 0.3 ms | 0.48 ms |

  The volume is essentially unchanged. The puffs' renderer is about 2.3 times the cost: at 20 000 it no longer fits a frame. The volume is the renderer for many particles (KHSV's).

## D-054 The volume's light scattered many times, as diffusion; dust's measured albedo; the ground's light

**Status:** Accepted (2026-11-22), built for the volume (D-052); the puffs keep Wrenninge's octaves (D-040).

A thick dust cloud seen from inside (brownout) or with the sun behind the eye came out dark grey-brown: the octaves (D-040) send little light back toward the sun (0.62 of isotropic scattering's at 180°, the whole sum with three octaves), and the albedo was a chosen tan, 0.62/0.52/0.40, every scattering keeping that little. Photographs of a full-size helicopter's brownout cloud over a desert (NASA's photogrammetry papers, Wong and Tanner 2010, Tanner 2011, U.S. Government works) show it the other way: its sunlit billows about twice the ground's brightness, warm (red over blue 1.6 to 1.7 in linear sRGB, measured from the photographs), its undersides darker and warmer still.

What the sources do (each read for this, 2026-11-22):
- **[S95]** J. Stam, "Multiple scattering as a diffusion process", Eurographics Rendering Workshop 1995 (the author's copy): the intensity split into the reduced incident and the diffuse (section 2), the diffuse expanded in its first two angular terms, I_d = I0 + I1 · s (equation 3), I0 then solving a diffusion equation (6) with its first scattering as the source; Marshak's boundary condition, no diffuse light coming in (7); "valid when this ratio" (the mean free path over the medium's size) "is smaller than 1/4" (section 3); solved on a grid by relaxation, multigrid to speed it (section 4.1). His equation 4 drops the 1/3 the streaming term's moment gives (the integral of s (s · ∇)(I1 · s) over the sphere is 4π/3 ∇ · I1), so his κ is 1/σ_tr where the usual diffusion coefficient is 1/(3 σ_tr); derived again, the latter is used, and the source's forward term likewise (his section 5.1 has μ̄ = 3g where this has g).
- **[DB19]** C. Di Biagio et al., "Complex refractive indices and single-scattering albedo of global dust aerosols in the shortwave spectrum and relationship to size and iron content", Atmos. Chem. Phys. 19, 15503–15531, 2019, CC BY 4.0, and its corrigendum (2023: table 6 only): dust raised in a chamber from 19 soils worldwide, its refractive index (table 4) and single-scattering albedo (table 5) at 370 to 950 nm; the albedo's mean 0.91, 0.93, 0.96, 0.96 at 470, 520, 590, 660 nm; from 0.70 to 0.94 at 370 nm across the soils, with their iron oxides (0.7 % to 5.8 %, table 3; k against them, table 6 as corrected).
- **[K11]** D. Kim et al., "Dust optical properties over North Africa and Arabian Peninsula derived from the AERONET dataset", Atmos. Chem. Phys. 11, 10733–10741, 2011, CC BY 3.0: dust aloft after long transport, its albedo 0.944 at 550 nm (section 3), rising with wavelength (figure 3). Used first, and too white for a site's soil.

What was built (`shaders/particles.slang`'s diffusion; `ParticlesGpu::record_volume`):
- **The light scattered once**, the sun's and the moon's, by the phase function and the sun's transmittance (the volume's own sun march), no octaves.
- **The light scattered more than once,** I0, solved each frame on the sun's grid (`volume_light_size`, 64³ by default): ∇ · (D ∇I0) − σ_a I0 + q = 0, D = 1/(3 σ_tr), σ_tr = σ_a + σ_s (1 − g), g the phase function's mean cosine (Cornette–Shanks': 3g(4 + g²)/(5(2 + g²)), 0.74 at 0.68); q the sun's first scattering, σ_s E T/(4π) (1 + g σ_t/σ_tr). Red-black over-relaxation, 16 sweeps a frame (`volume_scatter_sweeps`), each frame starting from the last frame's answer where the boxes overlap (copied aside, read by world position: the box moves). In red, green and blue, so the albedo's colour compounds over the scatterings: a thick cloud's tan.
- **The light arriving from outside,** I_in: the sky's from above, the ground's from below (its albedo times the sun's and sky's light on it), averaged over the sphere. Thin dust, where the diffusion doesn't hold, takes it: each voxel's weight runs smoothly from 0 to 1 as the optical depth across 4 m of its dust goes from 0.01 to 0.05 (over a fixed length, not the voxel's: the box's voxel doubles as a cloud outgrows it, and thin dust would jump from one light to the other in a frame, the review's), blending I_in and the diffusion, each face blending Marshak's condition (I0 + 2D ∂I0/∂n = I_in) and its neighbour's coupling the same way. A hard threshold (built first) flipped voxels as a small puff moved: flicker. 0.1 and 0.5 (built next) left the sunlit outer dust, the dust seen from outside, to the sky's light: sunlit dust 0.64 of a bright runway's brightness and blue-grey; 0.01 and 0.05, 0.85 and warmer.
- **The march** adds the albedo times I0, sampled filtered, to the light scattered once.
- **The sun's optical depth** marched through the density read trilinearly (nearest, before).
- **The albedo,** default [DB19]'s mean (table 5) at the primaries' dominant wavelengths (about 612, 549, 465 nm, an assumption): 0.96, 0.942, 0.91. A site sets its soil's: iron oxides absorb the blue, and a soil's dust is as coloured as its iron.
- **`[particles] ground_albedo`,** the ground the dust is lit from below by; left out, the atmosphere's (0.3, grey). A dust cloud rises from its ground and takes on its colour: with a desert's tan (0.45, 0.33, 0.22) sunlit dust's red over blue went from 1.03 to 1.42 (the photographs' 1.6 to 1.7).

Not done: the octaves' look for the puffs is unchanged (they don't compound the albedo, so drawn as puffs a cloud is paler); the light from the ground is one albedo for the scene, not the terrain under the dust; the moon's light isn't diffused (its single scattering is drawn); Stam's multigrid.

Checked: the same equations solved on the CPU (scratch, not kept) for a brownout-sized cloud (σ 15 m, 0.3 per metre at its middle, 4 m voxels) put I0 at 1.4 to 1.55 times I_in inside it for dust's albedo and 0.2 to 0.6 for albedo 0.5, near its edge 1.0 to 1.2; the GPU agreed (probed). Seen from outside, a soft-edged cloud shows its edge, so most of its brightening comes from the albedo and the ground's light; inside, where brownout puts the eye, from the diffusion.

**Tried** (lavapipe, validation on):
- `ParticlesScatter.DustAboutTheEyeIsBrighterForTheLightScatteredInIt`: the cloud about the eye, with the sweeps and without: dust's albedo 52.6 levels brighter (summed over red, green and blue), albedo 0.5 256.5 darker; thin dust unchanged; warmer (red less blue −11.9 to 9.7). Without the sun's source, or without absorption, it fails.
- `ParticlesScatter.TheGroundColoursTheDust`: a tan ground against the grey, red less blue up by more than 10 levels about the eye; with the look's ground ignored, it fails.
- `ParticlesScatter.TheDiffuseLightSettlesAsTheBoxMoves`: one sweep a frame, a speck moving the box a few voxels: 435.7 after one frame, 489.9 after 60, as with 16 sweeps a frame. Without the warm start, or with its remap misplaced, 435.8 after 60, and it fails. (Sixteen sweeps converge in a frame for that cloud, so a test with them, built first, couldn't tell.)
- `ParticlesVolume.AMovingPuffKeepsItsDust`, now as flicker: the steps' scatter about their trend, 1.4 % (the trend, 2867 rising to 3305, is the puff rising from in front of the ground to in front of the sky).
- `ParticlesGaussian.AShadowDarkensTheDustInBothRenderers` (was `BothRenderersShadowAlike`): shadowed over lit, puffs 0.893, volume 0.971; the volume's shallower, its diffuse light holding the sky's and the ground's, which no shadow takes.
- The tests that find dust by its colour against the scene draw with D-040's tan (`test_look()`): dust's measured albedo is nearly neutral, close to the sky's and the runway's.

**Measured** (an NVIDIA GeForce RTX 5070 Ti, three 1920x1080 views at half resolution, a simulated helicopter's hover cloud of about 15 000 Gaussians around the eye): the particle pass 2.2 ms a frame summed over the views, the same with the diffusion's sweeps at 0 (its compute, in the first view's, about 0.1 ms); no frame missed in 1681.

## D-055 Particles from a multicast group

A particle stream's sender may have several readers: a simulator's out-the-window IG, a second IG for other windows, an instructor's view. Sending each a copy multiplies the sender's traffic (a dust simulation's clusters, 64 bytes each, refreshed 20 times a second, reach a few hundred megabits a second for each reader). So `[particles]` takes an optional `group`: a multicast IPv4 address (224.0.1.0 to 239.255.255.255; the local control block 224.0.0.0/24 refused) that Fovea joins, so the sender sends once and every IG that joined reads it.

- With a group, `listen_address` names the interface the group is joined on (left out, the system's choice: the interface its route to the group uses), and the port is bound on every interface: a datagram sent to the group arrives addressed to the group, not to an interface's address. Unicast to the port is still taken, so a sender can be pointed at one IG or at the group without changing the IG; a `listen_address` no longer restricts where unicast is taken from (the start's line says `0.0.0.0`).
- One reader a machine: the port isn't shared (no `SO_REUSEADDR`), so a second Fovea on the same machine can't read the same group and port.
- `UdpSocket::join_group` (the one Winsock file, D-014) does it with `IP_ADD_MEMBERSHIP`, the same call on both systems; a join that fails (no multicast route, no such interface) is an error at start, naming it.
- Without a group, nothing changes.

**Checked:** the key read and checked (a unicast address, the control block, and a malformed one refused); an adapter joined to 239.255.77.99 receives a puff sent to the group (looped back to this machine) and one sent to its port by unicast; without the join, the group's datagram doesn't arrive (the test fails). Where the machine has no multicast route the test skips, saying so.

## D-056 `fovea --check`: a config read and checked, nothing opened

A system that installs Fovea on a machine it can't run Fovea on (a build machine checking an IG's config before copying it there) needs Fovea's own verdict on the file, not a copy of its rules. `fovea --check CONFIG` reads the config as Fovea at start does (every key, its type and range, a misspelt key named with its line), prints that it's good with what it holds (its channels, a host, particles), and exits: 0, or 1 with the errors. It opens nothing: no display, GPU, database or socket. So it runs on any machine, a Linux one over a Windows IG's config included; what only the IG's machine can say (its monitors, its database's path, its ports) is still checked when Fovea starts there.

**Checked:** `config/channels.example.toml` is good with no display and no Vulkan driver (`App.CheckAcceptsAGoodConfig`), and `config/khsv.toml`, with a host and a database not in the checkout, the same (`App.CheckOpensNoDatabaseOrSocket`); a config with a misspelt key fails (`App.CheckRefusesABadConfig`) and names the key and its line (`App.CheckNamesTheBadKey`).

## D-057 Observer channels: watching an entity from outside

An operator or instructor wants to see the aircraft from outside (its attitude over the ground, how near the ground or another aircraft it is, the dust round it), on a display of their own, steered by hand. That's a camera Fovea can own, without the host: the host already sends the entity's state, and the view's pose can come from that state plus the operator's input. So a channel may take an `observer` table instead of riding its entity:

- **Modes.** `orbit`: at `distance_m`, `azimuth_deg` from true north, `elevation_deg` above the entity's local level, looking at it, level (no roll). `tether`: the same, the bearing from the entity's heading (180 is behind it), so it follows the entity round. `top_down`: `distance_m` straight above it, looking down, north at the top. The entity's pitch and roll never move the camera: an outside view that rolls with the aircraft is a pilot's view, not an observer's. `view_rotation` still applies, relative to the observer's camera; `eye_offset` can't be given with it.
- **Limits.** The distance 5 to 5000 m, the elevation -10 to 89 degrees (not quite overhead, where the bearing stops meaning anything: top_down is for that), each clamped as the operator moves it; the azimuth wraps.
- **Controls.** The main thread reads the keyboard and mouse (`EventSummary`'s generic `ViewInput`: the arrow, page and +/- keys held, the digits and Home or R pressed, a left-button drag, the wheel) and `steer` in `apps/fovea` turns them into rates and nudges: 60 degrees a second on the arrows, the distance times e a second on the keys (so zooming is as quick near as far), 0.3 degrees a pixel dragged, 15 per cent a wheel notch, 1 to 3 the modes, Home or R the config's start (a reset takes everything pending with it: a mode, the rates, a nudge). The keys are read from the window in focus.
- **Threads.** `ObserverControls` carries them across: the main thread stores rates in atomics and adds nudges with compare-and-swap; the render thread, in `ride_entities` once a frame, takes them and steps the state by the time since the last frame (`FrameLoop`'s shown times, so the speeds hold at any `target_hz` and through a missed frame; capped at 0.1 s so a stall can't fling the camera). No lock and no allocation; nothing on the render path waits for input. One observer camera a process, starting from the first observer channel's table; every observer channel looks through it (with its own `view_rotation`), so several windows can make one wide outside view.
- **An inactive entity** (or none yet): the view keeps its last pose, as an entity-riding view does.
- **Not kept above the ground.** The eye is where the bearing, elevation and distance put it: low and far on rising ground (or below the entity's level), it can be inside a hill, looking at the terrain from beneath. Keeping it out needs the terrain's height at the eye on the render thread, without waiting for it; until then the operator raises the elevation.

A 3D mouse is the next input (read through SDL's raw HID, the same `ObserverControls::set_rates`), and drawing the entity itself in observer views (a model chosen by config) after it: Fovea doesn't draw the entity a view rides, so until then the observer sees where the aircraft is, not the aircraft.

**Checked:** the config's keys, defaults and errors (`Config.ObserverChannels`); the step's wrapping, clamping, nudges and a NaN ignored (`Observer.StepsWrapAndClamp`); orbit's position and aim against the local north, east and down, and the entity's attitude not moving it (`Observer.OrbitLooksAtTheTargetFromItsBearing`); tether behind an east-heading entity, looking east (`Observer.TetherFollowsTheHeading`); top-down straight above, north up (`Observer.TopDownLooksStraightDownNorthUp`); the controls' rates, the cap, a nudge and a mode taken once, the reset taking all (`Observer.ControlsAdvanceOnce`); an observer view is the world-fixed view at the observer's eye turned by its `view_rotation`, two views step the camera once by the time given, a view without its entity keeps its last, and nothing allocates (`RideEntities.AnObserverViewLooksFromTheObserversEye`). And by eye: KHSV's database headless, driven by the CIGI test host's low pass, an observer channel in each mode beside the pilot's eye.

## D-059 Entities' models in observer views

An observer channel (D-057) watching the ownship shows where it is but not the aircraft, because Fovea draws no entity a view rides on: the out-the-window views sit inside it. An operator watching from outside needs to see the aircraft's attitude, its height over the ground and its nearness to things. This is a first slice of milestone 9 (entities drawn), small enough not to wait for it: a model per entity, from config, drawn in observer views only.

- **Config:** `[[entity_model]]`, up to 8: `entity` (its ID), `file` (a `.glb` as `libs/models` reads them, D-023; in its frame, as `model.hpp` states it: metres, +Y up, +Z its front; relative to the config file), `offset_m` (where the model's origin goes from the entity's position, in its body axes; a model's origin is usually its ground line, the entity's point its reference, as a host sends it). It needs `[terrain]`: the models are loaded and drawn by the database's model machinery (`ModelGpu`), so a config without a database can't have them yet.
- **Loaded** like the database's models, once, on the paging thread, from their own files rather than the database's `models/`; their uploads go with a frame's, as before. One that can't be read is reported with the rest of the models' problems and not drawn.
- **Posed** each frame on the render thread: `entity_poses` takes each modelled entity that's active in the snapshot at the time the frame is seen (`pose_at`, the views' own smoothing), and `Renderer::set_entity_poses` hands them to the models. The model's frame is turned from glTF's axes (x left, y up, z front) to the body's (x forward, y right, z down), then by the entity's attitude; its origin is the entity's position plus the offset in body axes. No allocation.
- **Drawn** in the views `ride_entities` marks as observers' (`SceneView::shows_entity_models`), with the database's placements in the same indirect draw and lit as they are, and into those views' shadow maps, so the aircraft's shadow falls on the ground beneath it (the code path the placements' shadows take; not checked on its own yet). A view riding the entity, or a world-fixed one, doesn't draw it: an out-the-window view would see the inside of its own fuselage.
- **Ahead of the placements** in each view's draws: past `kMaxModelDraws`, the database's placements are dropped before the aircraft an observer's view is for.
- **Not yet:** articulated parts (the rotors turning, milestone 9: a model is drawn flattened, D-023); entities' models without a database; views other than observers'.

**Checked:** the config's keys, defaults, checks and a relative file resolved against the config's directory (`Config.EntityModels`); the poses of the modelled, active entities, as many as fit, allocating nothing (`RideEntities.EntityPosesAreTheModelledActiveOnes`); an observer's view marked and an entity-riding one not (`RideEntities.AnObserverViewLooksFromTheObserversEye`); on the GPU, a box as an entity's model, heading east, offset 10 m right and set forward along its nose, its top where the view's matrix puts its corners from above, another entity's pose listed first; not drawn in a view that isn't an observer's, nor with its entity gone (`TerrainRender.AnEntitysModelStandsWhereItsPoseAndOffsetPutItInObserverViews`). Five mutants caught: the offset ignored, glTF's axes not turned, the front turned back, drawn in every view, any entity's pose taken. And by eye: a stand-in helicopter over KHSV on an RTX 5070 Ti, driven by the CIGI test host's low pass, in orbit, tether and top-down beside the pilot's eye, which doesn't show it.

**Known (2026-12-03):** headless on lavapipe (WSL, Ubuntu 24.04, Mesa llvmpipe), an entity's model isn't drawn in an observer view, nor its shadow, though the observer camera follows the entity. The same config and CIGI test-host script on an NVIDIA GPU (Windows, v0.23.0 and v0.26.0) draw both, so it isn't a regression between those versions. Not investigated: the slow frames there (about 0.75 s) and the model's loading are the first suspects. Until it is, a check of an entity model needs a real GPU: a test on lavapipe passing proves nothing of the model.

## D-060 Haze below a clear day: Shettle and Fenn's rural aerosol

**Status:** Accepted (2026-11-30)

Over KHSV at dusk (the sun 4 degrees up, 20 km visibility) a user and a co-worker saw the sun's glow as a fireball: a large, flat, saturated orange around the sun. Measured against an independent model, libRadtran 2.0.6 [LRT] (built from source; `uvspec`, DISORT pseudo-spherical with 64 streams, the US standard atmosphere, Kurucz's sun, albedo 0.3, at 440, 550 and 680 nm), with the sun 4.1 degrees up and the eye 195 m above the ground:

- **The model's light is right for the air it is given:** with Fovea's own aerosols (an optical-depth profile of the same exponential, grey, albedo 0.9, Henyey–Greenstein g 0.8), libRadtran's sky beside the sun was within about 15% of the CPU reference's (which the GPU's tables are held to, D-030).
- **The air was wrong for a low visibility.** `with_visibility` thickened the clear day's aerosols, Bruneton's [B17]: 1.2 km scale height, grey, and Cornette–Shanks g 0.8, whose mean cosine (computed numerically) is 0.84. Against libRadtran's own aerosol at the same visibility (Shettle's rural model, fall-winter; its visibility Koschmieder's, so 26.12 km for the WMO's 20, D-048): the glow 0.5 degrees from the sun 4.7 times as bright, 31 times the sky's at 90 degrees from it (libRadtran's 5.6), and the sun 3.4 times as bright, its light through less haze. At 50 km 2.6 times; at 150 km about right.
- **What made the difference:** at 20 km, the forward scattering about 3 times (libRadtran with Fovea's layer and g 0.66), the layer's depth about 1.75 times (its own layer with g 0.8).

The aerosols a visibility asks for, up to the clear day's (4.44e-3 per km at the ground, about 166 km), stay Bruneton's, as before. Any more is haze, a second aerosol beside them with its own phase function:

- **Its optics: Shettle and Fenn's rural model at 70% relative humidity** [SF79, table 14, p. 52], interpolated log-log at the channels' wavelengths (680, 550 and 440 nm, Bruneton's `kLambdaR/G/B` [B17]) between the table's 0.337, 0.55 and 0.694 µm: extinction relative to 550 nm's 0.772, 1 and 1.239; single-scattering albedo 0.939, 0.946, 0.949; the asymmetry parameter at 550 nm 0.6638, a Cornette–Shanks g of 0.60 (solved numerically). 70% is what libRadtran's default rural haze shows (its asymmetry 0.656, albedo 0.944 at 550 nm, from its own output), which the test is held to; [SF79]'s 80% (table 15) has 0.70 and 0.959.
- **Its profile: exponential, scale height 2 km,** fitted to libRadtran's rural boundary layer at 20 and 50 km (0.63 of the ground's extinction at 1 km, 0.39 at 2; a column 1.9 to 2.1 km times the ground's). The LOWTRAN 7 / MODTRAN report [MOD96, section 2.3.2, pp. 39 to 41] gives the shape: for meteorological ranges of 23 and 50 km "exponential", and for hazy ones (10, 5 and 2 km) "independent of height up to 1 km with a pronounced decrease above that height"; its tables are in the Air Force's handbook (its Table 18-10a), not read. Below about 10 km the haze's top is softer than [MOD96]'s; fog and the weather layers (D-034) are drawn as bands, apart from this.
- **The haze volume's single transmittance** (the aerial-perspective volume's alpha) is green's now, not the mean of the three: a visibility is set in green light (550 nm; [SF79, equation 10], [MOD96, p. 39], D-048), and the haze's reds pass more than its blues, so a mean put the 5% contrast farther out (45 km for 40).
- **[SF79]'s and [MOD96]'s visibilities are Koschmieder's** (3.912 over the extinction, a 2% contrast, at 0.55 µm, Rayleigh's included); Fovea's stays the WMO's (D-048).

**Left as it is:** in thick haze the sky is dimmer than libRadtran's, about 0.6 of it at 20 km (0.8 to 0.9 at 50), and a little redder beside the sun (red over green 3.46 against 2.77): Hillaire's multiple scattering is an approximation [H20], and D-048 noted its author didn't test dense aerosols. The glow's shape, the sun and its colour match.

**Tried:** `Sky.TheHazeAtDuskMatchesAnIndependentModel` (the CPU reference against libRadtran's numbers, recorded in the test): at 20 and 50 km, the sun's green transmittance within a quarter (0.0088 against 0.0101; 0.0764 against 0.0670), its colour (red and blue over green) within 15% and a quarter, the sky at 0.5, 10, 30 and 90 degrees from the sun within half and half again, the glow beside the sun over the sky across from it within 30% (6.0 against 5.6 at 20 km), its red over green within 30%. Before the change the test fails (the glow 4.7 times libRadtran's). Five mutants caught: g 0.8, a 1.2 km scale height, the haze grey, no haze (the clear day's aerosols thickened), the shader's haze phased with the clear day's g (`Sky.TablesMatchACpuIntegralOfTheSameModel`). `Sky.VisibilityIsWhereTheHazeLeavesFivePercent` still passes (20.3 km for 20, 41.7 for 40; 20.2 and 41.8 before). The golden images are regenerated (the default 50 km now has haze: the glow toward the sun broader and paler, the horizon a little warmer).

Sources (each read for this, 2026-11-30, except where said):
- [SF79] E. P. Shettle and R. W. Fenn, *Models for the Aerosols of the Lower Atmosphere and the Effects of Humidity Variations on Their Optical Properties*, AFGL-TR-79-0214 (1979), approved for public release: tables 14 and 15 (pp. 52, 53) and equation 10.
- [MOD96] *The MODTRAN 2/3 Report and LOWTRAN 7 Model* (1996), section 2.3.2, pp. 39 to 41: the vertical distribution and the meteorological range.
- [LRT] B. Mayer, A. Kylling, C. Emde et al., libRadtran 2.0.6 (libradtran.org), GPL: run as a program, its output the reference; nothing of its code or data is in Fovea. Its option documentation (`src_py/*_options.py`) for the inputs used.
- [B17], [H20]: as in D-048.

## D-061 Infrared views: temperatures in the scene pass, the sensor in the tone map

**Status:** Accepted (2026-12-02); its thermal model superseded by D-062

The first sensor view (fovea-plan.md, "Sensor views"; milestone 14's infrared brought forward, `docs/milestone-sensors.md`): a channel with `mode = "infrared"` draws what a long-wave infrared camera shows, in grey, white or black hot. It is a View like a display channel (architecture.md), with its own render mode.

- **The scene pass writes temperatures.** In an infrared view the terrain, model and sky shaders write each pixel's apparent temperature over the air's, in kelvin, plus an offset of 64 (`kIrOffset`), into the same HDR target: its half floats step 0.03 K below the air's temperature and 0.06 K above, under the sensor's noise, and nothing meets a negative. The multisample resolve averages an infrared view's samples plainly (`ResolvePush.plain`): D-028's weighting by 1 / (1 + value), right for light, would pull a temperature edge toward its colder side (a 40 K edge 7 K cold). The view's lighting block says which views are infrared (`ViewLighting.infrared`) and carries the temperatures (below).
- **The tone-map pass is the sensor.** For an infrared view it blurs the temperatures by the optics (a Gaussian of sigma `blur_px`, up to 1.5 px: nine taps), adds noise (`noise_k`, near Gaussian, new each frame), and maps a level and span to grey, inverted for black hot. Its level and span are the config's (`level_k`, `span_k`) or, by default, the scene's: the land classes' range, from the coolest out of the sun to the warmest in it as level ground takes the sun now, widened a fifth, as a camera's automatic gain on the ground (the sky, colder, goes black).
- **The temperatures, on the CPU** (`thermal.hpp`), once a frame at the first infrared view's eye, on the render thread without allocating (the sun alone, `sun_towards`, 48 times: not the moon's series). The air swings 5 K either side of its day's mean (`[environment] air_temperature_c`), warmest at 15:00 local solar time. Each surface class (vegetation, bare soil, asphalt, concrete, water, buildings) sits at the air's temperature, plus the heat it keeps from the sun (the sun's height over the last day, every half hour, weighed down by e^(-t / lag), the class's own lag), less what it radiates to a clear sky; full sun adds more, in the shaders, by how much the surface absorbs (one minus its albedo) and how squarely the sun strikes it, outside shadows (the shadow maps, D-032). Water stays a kelvin over the day's mean. The clear sky is 30 K under the air overhead, rising to the air's at the horizon (as the square root of the ray's height), less cold as the visibility falls below 20 km. Through the air a temperature fades toward the air's own, its extinction a third of the visible's (ln 20 over the visibility, D-048).
- **The classes, from the photographs** (the database has no materials layer yet, foundational decision 2 reserving one): green over red and blue is vegetation; of the rest, grey and bright is concrete, grey and dark asphalt, anything with colour bare soil; models are buildings, lit windows 2 K warmer (an entity's model too, D-059, for now). Soft weights, so the classes blend.
- **Not drawn in an infrared view yet:** the stars, the airport lights and particle volumes (their light isn't long-wave), and the sun's and moon's discs; fog, rain and snow bands (D-034) don't touch it beyond the visibility.

**What isn't measured.** Every constant in the model (each class's gain, lag, cooling and sun; the air's swing; the sky's cold; the extinction's third) is set by eye for a plausible picture, not taken from a source: none was read for this. Their shape follows the general behaviour such cameras show (pavement warm into the night, vegetation cool, a clear sky cold, wet ground near the day's mean), which is what this first step is for. Sourced values, and a materials layer from land cover in place of the photographs' colours, are later steps (`docs/milestone-sensors.md`).

**Why in the scene pass and the tone map, not a separate renderer.** The geometry, paging, shadows and the depth a temperature needs are the scene pass's already; only what a pixel holds changes. A second pass per view would cost its geometry again.

**Tried:** `Thermal.*` (the model: by mid-afternoon pavement and soil warmer than vegetation; before dawn asphalt still above the air and warmer than soil, soil than vegetation, vegetation below the air; water at the day's mean either side; the air warmest at 15:00; haze cutting the reach and warming the sky; every land class inside the automatic setting; `sun_towards` as `sky_bodies` places the sun), `Config.InfraredChannels`, `Infrared.ColdSkyWarmGroundAndBlackHotInverts` (on lavapipe, the grid's ground bare soil: white hot the sky 0 and the sunlit ground 174, black hot 255 and 81), and `TerrainRender.AnInfraredViewDrawsTerrainAndAllocatesNothing` (a tan field drawn grey, mid-range; 50 infrared frames, nothing allocated). Mutants caught: polarity ignored, asphalt's lag shortened to vegetation's, the terrain's infrared branch skipped, the sun's history half a day off. The resolve's plain average has no test of its own (an edge sharp enough to show it needs a scene with one); the golden images (visual) are unchanged. KHSV's database at 2 pm and 3 am in June, by eye: by day the bare fields and pavement warm and the vegetation cool; by night the runways, taxiways and aprons bright against cooled fields and dark vegetation.

## D-062 Infrared views' temperatures from a sourced surface energy balance

**Status:** Accepted (2026-12-02)

D-061's thermal model was set by eye. This replaces it with a one-dimensional surface energy balance for each class, every property and formula from a source read for it (below; the documents fetched and read 2026-12-02, each checked for a public-release statement), each assumption named. The scene pass, the sensor and the classes from the photographs stay D-061's.

- **The balance.** A level surface absorbs the sun (its albedo), absorbs the sky's long-wave and emits its own (its emissivity: Kirchhoff), loses heat to the air by convection, and conducts it below. Pavements and soil are 40 layers to a metre, integrated explicitly every 100 s: inside, alpha dt / dx^2 at most 0.15 (concrete); the surface half-layer, dt (k/dx + h + 4 e sigma T^3) / (C dx / 2), at most 0.62 (concrete at 20 m/s, the config's highest wind), under the 1 where it would oscillate. Each is integrated sunlit, and sunlit with its albedo 0.05 higher, through three days of the same weather (within half a kelvin of a month's: asphalt at 15 h, 0.44 K under), then on as time runs; made afresh when the time goes back or jumps over six hours, the place moves a tenth of a degree, or the ground's weather changes (not the visibility: it only changes the path).
- **Shade and night.** Out of the sun, a stored class's skin settles over the heat its sunlit profile holds below (the surface layer's balance with no direct sun, the layer under it as it is): a cast shadow cools the skin, not the slab, and at night nothing changes. The shaders take that plus the sun's share (its incidence over level ground's, outside shadows), at the pixel's albedo by the modelled sensitivity. A surface in shade all day is drawn as if its slab had had the sun (an approximation: none is kept for it).
- **The forcing.** The air at 2 m: EnergyPlus's diurnal profile [EP96: `WeatherManager.cc` line 6388, from ASHRAE's handbook, which wasn't read] from the day's mean and range (`[environment] air_temperature_c`, `air_temperature_range_k`), by local solar time (EnergyPlus's is local standard time). The air's vapour from its mean humidity over the day's high and low [FAO56 eq. 11, 19] (`relative_humidity_pct`). Pressure [FAO56 eq. 7] at sea level: the model has no ground height (the eye's isn't the ground's): at 300 m, 3.5% high. The clear sky's sun on level ground: FAO-56's beam and diffuse fractions KB and KD [FAO56 Annex 3 eq. 3-17 to 3-20, Kt 1 for clean air] of the extraterrestrial (Gsc 0.0820 MJ/(m2 min), eq. 23's distance factor), none with the sun under sin 0.01. The sky's long-wave: Brutsaert's emissivity 1.24 (ea/Ta)^(1/7), ea in hPa [as MS23 quote it; Brutsaert 1975 itself not reached]. Convection 6.1 + 3.7 u W/(m2 K), u the wind at 2 m [Li13 corrigendum, fig. 9] (`surface_wind_mps`, 0 to 20; FAO-56's 2 m/s where unknown [FAO56 ch. 3]).
- **The classes.**
  - *Asphalt:* albedo 0.09 [Li13 p. 7, B1]; emissivity 0.957, the mean of ECOSTRESS's paving asphalts 0095, 0096, 0674 and asphaltic concrete 0425 over 8-14 um [ECO]; conductivity 1.16 W/(m K), 2401 kg/m3, 963 J/(kg K) [FHWA15 table 7].
  - *Concrete:* albedo 0.24, the mean of [Li13]'s 0.18, 0.26, 0.29; emissivity 0.944, ECOSTRESS's concretes 0092, 0397, 0424, 0598 [ECO]; conductivity 2.16 W/(m K) [FHWA15 table 7] (EICM's text gives 0.81-1.16 [EICM97 p. 46]: they conflict; FHWA's, the current pavement design calibration's, is taken); 2403 kg/m3 [EICM97 p. 47]; 942 J/(kg K), the middle of table 15's 0.21-0.24 Btu/(lb F) [EICM97 p. 53] (its p. 46 says 0.15-0.25, "the low end ... more common": another conflict, the table's taken).
  - *Bare soil, moist:* albedo 0.21, the middle of sandy soil's absorptivity 0.70-0.88 [EICM97 table 8]; emissivity 0.957, the mean of the 42 ECOSTRESS soil spectra described as loam (0.918-0.979) [ECO]; heat capacity 2.1 MJ/(m3 K) [FAO56 eq. 43]; conductivity 1.15 W/(m K), read off [EICM97 fig. 14] saturated at 45-50% porosity (1.0 to 1.3: a figure reading, uncertain).
  - *Grass:* FAO-56's reference surface: albedo 0.23 [FAO56 ch. 3]; its hourly Penman-Monteith evaporation [FAO56 eq. 53, 8, 13; lambda 2.45 MJ/kg], the soil's share of the net radiation 0.1 by day and 0.5 by night [eq. 45, 46], the rest heating the air through r_a = 208/u [Box 4; u at least 0.5 m/s, ch. 3], air density from Annex 3 eq. 3-5 and 3-7; its balance solved by bisection; emissivity 0.976, the mean of ECOSTRESS's five green grass spectra [ECO]. It stores nothing.
  - *Roofs (models):* traditional roofing 5-15% reflective, so 0.10 [EPA08 p. 3], emittance 0.92 [EPA08 fig. 5]; the model's colour stands in for its albedo.
- **The sky** in the picture: the clear sky's long-wave as a black body (its effective temperature, Brutsaert's, over all wavelengths), the same in every direction. **The path:** toward the air's temperature by the extinction 8-14 um near the ground: haze, Shettle and Fenn's rural aerosol at 70%, its 10.591 um extinction over its 0.55 um, 1.299e-2 / 1.632e-1 [SF79 table 14, p. 52, read off the scanned page], times the visible's (ln 20 / V, D-048); fog, [WIL93]'s 8-12 um band extinction, 2.7 per km at 450 m and 33 at 130 m, log-linearly in the visibility, and log-linearly from it to haze's between 450 m and 2 km; plus water vapour's continuum at 10 um [RSB76 eq. 3-5: a 1.25e-22, b 1.67e-19, beta 7.87e-3 cm, T0 1800 K; gamma 0, at most 0.002 by its p. 9, under 8% here], lines left out (at 14 torr the model's 0.16 per km sits in [RSB76]'s 0.1-0.4 for the band, lines included).
- **Assumptions and limits, named.**
  - The pavements' and soil's bottom, a metre down, held at the day's mean air (no source read gave a deep boundary).
  - Roofs thin and insulated: they store and conduct nothing. Their albedo response is linear about 0.10: a white roof (0.9) drawn 2.4 K warm (0.9 K at 0.6).
  - The photographs' and models' brightness stand in for albedo (uncalibrated), clamped to 0.02-0.6 for the ground and 0.02-0.9 for models; models' lit windows no longer warmer (D-061 gave them 2 K, unsourced).
  - The sun's share on a slope at most 3 times level ground's (a low sun on a steep face).
  - No water class (nothing finds it in the photographs; no source read gave its mixing depth); no dew (a negative evaporation is held at 0); no cloud.
  - The sky: broadband, the same at every elevation. An 8-14 um camera's clear sky is colder than broadband's and warms toward the horizon: no source for it was read.
  - Grass's sensible heat goes through FAO-56's r_a, the pavements' through Li's h: the two differ (5.8 against 9.8 W/(m2 K) at 1 m/s), and r_a has no free convection: in calm, cold sun grass runs warmer than asphalt, and calm noon sun drives it to +61 K over the air.
  - The air's day is EnergyPlus's shape by solar time; pressure at sea level (above).

**Against measurements** (no constant was fitted to them):

- **Grass:** NOAA's U.S. Climate Reference Network, Manhattan 6 SSW, Kansas (a prairie site), 25 June 2023 [USCRN]: its hourly infrared surface temperature (each the hour's mean, compared at the half hour) against the model's grass, with the day's hourly air (16.2 to 30.0 C), its mean humidity (49%) and FAO-56's 2 m/s. Mean error 2.1 K, worst 4.8 K. The station's sensor's view of its ground isn't stated in its file.
- **Asphalt:** Li et al.'s impermeable asphalt B1 at Davis, California, 9 July 2012 [Li13 fig. 7, read off the figure]: about 21 C at dawn, 64-65 C at 14-15 h. The model, with that day's air (13 to 35 C) and an assumed 45% humidity and 2 m/s: 16.5 C and 58.9 C at 15 h. It runs cool, 4.5-5.6 K; the held bottom boundary and the unknown wind are the likeliest causes, not tested.
- **The sun:** FAO-56's clear sky gives 1034 W/m2 at Manhattan's 12-13 h; the station measured 911 (12% less: haze or thin cloud the clear-sky model leaves out).

**Tried:** `Thermal.*`: the two days above, held to their recorded errors; before dawn pavement over grass, grass under the air, and no shadow change at night; a fresh shadow on pavement keeping its heat below; grass's root found in calm and cold (substitution diverged there: -435 K at 0 m/s and -5 C, found by review); paler cooler in the sun; running on matching starting afresh within 0.3 K; the clear-sky sun within 15% over the measured; the extinction at its sources' points (Shettle-Fenn's ratio, Williams's 2.7 and 33 per km, the continuum inside [RSB76]'s range); every land class inside the automatic setting (by construction). `Config.InfraredChannels` (the new keys and ranges), `Infrared.*` and `TerrainRender.AnInfraredViewDrawsTerrainAndAllocatesNothing` (the model's update included). Mutants caught: the grass's air density times 1000 (a bug the measurements found: grass at the air's temperature, against the station's 7 K over at noon), Brutsaert's coefficient, the wind in the convection, the haze ratio, the bisection reversed, the settled shadow removed.

Sources (fetched and read 2026-12-02; distribution: each public, as noted):
- [FAO56] R. G. Allen, L. S. Pereira, D. Raes, M. Smith, *Crop Evapotranspiration*, FAO Irrigation and Drainage Paper 56 (1998), chapters 2-4 and Annex 3 (fao.org; free to read, © FAO: facts and formulas used, no text). Equation 53 (the hourly Penman-Monteith) read from chapter 4's page (x0490e08) and its equation image (x0490e22.gif), fetched 2026-12-02 for the review.
- [EICM97] B. J. Larson and B. J. Dempsey, *Enhanced Integrated Climatic Model Version 2.0*, Univ. of Illinois for MnDOT/FHWA (1997): table 8 (p. 32), pp. 45-47, table 15 (p. 53), fig. 14 (p. 52).
- [FHWA15] FHWA, *Evaluation of LTPP Climatic Data for Use in MEPDG Calibration*, FHWA-HRT-15-019 (2015), chapter 5, table 7.
- [ECO] S. K. Meerdink et al., The ECOSTRESS spectral library 1.0, *Remote Sens. Environ.* 230 (2019); its spectra (speclib.jpl.nasa.gov, © Caltech, credited), emissivity 1 - R averaged 8-14 um (8-12.5 where the spectrum stops).
- [Li13] H. Li, J. Harvey, T. J. Holland, M. Kayhanian, *Environ. Res. Lett.* 8 015023 (2013) and its corrigendum 8 049501 (CC BY 3.0).
- [EPA08] U.S. EPA, *Reducing Urban Heat Islands: Compendium of Strategies, Cool Roofs* (2008): p. 3 (PDF p. 6), fig. 5.
- [EP96] EnergyPlus 9.6 (NREL, BSD-3): `src/EnergyPlus/WeatherManager.cc`, and its Engineering Reference, "Climate Calculations".
- [MS23] S. Morales-Salinas et al., *Sci. Rep.* 13 14465 (2023) (CC BY 4.0), Methods.
- [SF79] E. P. Shettle and R. W. Fenn, AFGL-TR-79-0214 (1979), approved for public release: table 14, p. 52.
- [WIL93] Williams, *Infrared Transmission and Path Radiance through Dust and Fog*, ARL-MR-35 (1993), approved for public release.
- [RSB76] R. E. Roberts, J. E. A. Selby, L. M. Biberman, *Infrared Continuum Absorption by Atmospheric Water Vapor in the 8-12 um Window*, IDA P-1184 (1976), approved for public release: equations 3-5, table 1, p. 9.
- [USCRN] NOAA NCEI, U.S. Climate Reference Network, hourly02, 2023: CRNH0203-2023-KS_Manhattan_6_SSW.

## D-063 Articulated parts: CIGI's part control into scene state, then a model's named parts turned

**Status:** Accepted (2026-12-04)

An entity's articulated parts (a helicopter's rotors first; later doors, gear, a sensor turret), from milestone 9's entities, brought forward. Two steps, each its own pull request.

**Step 1: the host's parts into scene state.**
- **The packets:** Articulated Part Control (ICD 4.1.6, Figure 50, p. 71) and Short Articulated Part Control (4.1.7, Figure 51, p. 75), encoded and decoded as their figures lay them out, in either byte order. A Short packet's DOF Select of 7 is undefined (Table 13) and rejects it; reserved bits are ignored on the way in and sent as zero.
- **The state:** each entity's `Articulation`s (up to `kMaxArticulations`, 8), by Articulated Part ID: whether it's shown, its offsets along its X, Y and Z (metres), its yaw, pitch and roll (degrees: yaw about z, then pitch about y, then roll about x, as the ICD orders them, p. 73-74). The axes are the part's own: the submodel's coordinate system, which the model defines at any position and orientation (ICD 3.4.3, p. 28; right-handed). Step 2 takes them as the part's node's, read as CIGI's body axes (x forward, y right, z down), so a part turning about its node's vertical, a main rotor, is a yaw. A value is taken only where its enable says (Articulated Part Control's X Offset Enable to Yaw Enable); Articulated Part Enable is applied every full packet, having no enable of its own. In the short form each degree of freedom is applied in turn, the second last, so it wins where both name the same one (p. 75); Not Used ignores its value and its part's enable (Table 13). The ICD's angle ranges (roll -180 to 180, pitch -90 to 90, yaw 0 to 360; pp. 73-74) aren't enforced on the way in: an angle outside one still means a rotation, so it's taken as one rather than the packet refused.
- **Lifetime:** a part is made at its first packet, shown, at rest (the ICD leaves Articulated Part Enable's default to the IG, pp. 72, 77; Fovea's is fixed, not configured), and kept until changed; it goes with its entity (destroyed, or every entity at Reset/Standby). Parts of an entity the IG doesn't have are counted and dropped (`articulations_unknown_entity`), not made ahead of it (an entity is created before anything refers to it: ICD 2.6, pp. 8-9); parts past the eighth, counted (`articulations_full`).
- **The test host** sends entity 0's parts turning steadily (`[[articulation]]`: a part, yaw or roll, and a rate), each angle its rate times the time since the session started, in the ICD's range (yaw [0, 360), roll [-180, 180); pitch's ±90 can't turn), in every message with entity 0.
- **Not taken:** Rate Control (4.1.8): an articulated part's rate, for the IG to turn it between the host's messages. A host sending angles every frame doesn't need it; skipped, as before. (Read since D-064.)

**Step 2: a model's parts drawn turned.**
- **The config** names which of a model's nodes each part ID turns: `[[entity_model]] parts = [{ id = 1, node = "main_rotor" }, ...]`, up to `kMaxArticulations`, IDs and nodes each distinct.
- **The model library** keeps each named node and everything under it apart instead of flattening it (`read_glb(bytes, parts)`, `ModelPart`): its primitives after the rest's, its vertices about its pivot (the node's origin), its axes the node's world rotation with any scale taken out (Gram-Schmidt on its world transform). Refused, with a reason: a name no node has, or two nodes have, a part under another part (parts within parts aren't read yet), a part outside the scene, a node whose transform mirrors, flattens or shears it (sheared: a parent's uneven scale under a turn, its axes not at right angles, so no one axis to turn it about; within 0.06 degrees of square is taken). The model's bounds are at rest.
- **The axes** are the node's, read as CIGI's submodel axes the way the model's are its body axes (D-059's `kGltfToBody`): x forward is glTF's +Z, y right its -X, z down its -Y. The model defines them (ICD 3.4.3, p. 28); this is the mapping. So a part spinning about its node's vertical, a main rotor, takes yaw; one spinning about another axis is authored with its node turned so that axis is the node's vertical (a tail rotor's node rolled 90 degrees): the model's convention, not the config's.
- **The renderer** carries each modelled entity's `Articulation`s with its pose (`EntityPose::parts`, copied with no allocation) and draws each part at its pivot, offset and turned (`part_motion`: yaw, then pitch, then roll, the ICD's order, p. 25), in observer views and their shadow maps alike (one function draws both). A part the host hasn't sent is at rest; one hidden (Articulated Part Enable off) isn't drawn; an articulation for a part the config doesn't name is ignored. Each draw's frame stays a rotation, so the shader's normals are right. The culling sphere grows to hold every part turned any way about its pivot, plus the farthest offset the host has given.
- **Not done:** parts within parts (a rotor's blades, each its own part under the hub), Rate Control (D-064 since), a spinning rotor's blur (a later step: at 258 rpm, 4.3 turns a second, a 60 Hz frame turns a blade 26 degrees, so it strobes).

**Tried (step 1):** `Cigi.ArticulatedPartControlMatchesTheIcdInBothOrders`, `ShortArticulatedPartControlMatchesTheIcdInBothOrders` (bytes built from the figures, decoded and encoded back, reserved bits sent as zero), `ArticulatedPartPacketsNeedTheirSize` (and DOF Select 7 rejected); `CigiAdapter.ArticulatedPartsAreSetWhereEnabled` (only enabled values taken, the enable every packet, the part gone with its entity), `ShortArticulatedPartsAndTheirLimits` (the second wins, Not Used ignored, an unknown entity's parts counted, the ninth to twelfth counted full); `TestHostScript.ArticulationsTurnParts`, `TestHostSession.TurnsAPartOverLoopback` (the test host's part reaching the adapter, in [0, 360), at its rate). Each of Articulated Part Control's seven flags set alone, so any two swapped are caught; both packets in the fuzzer's round trip and the allocation tests (the codec's, and the adapter's steady state). Mutants caught: Roll Enable read from Pitch Enable's bit, DOF Select 2 one bit off, Yaw Enable ignored, the short form's order reversed.

**Tried (step 2):** `Models.KeepsANamedNodeApartAsAPart` (a moved, turned, scaled node: its pivot, its axes less the scale, its vertices the flattened model's less the pivot, its radius, the bounds), `RefusesPartsItCantKeepApart` (each refusal; a part only stretched by its parent kept); `Config.EntityModels` (`parts` and its errors); `PartMotion.TurnsAboutThePartsOwnAxesInTheIcdsOrder` (yaw, yaw then pitch, roll and offsets against the ICD's order worked by hand; a node rolled 90 degrees turned about its own axis); `RideEntities.EntityPosesAreTheModelledActiveOnes` (the host's parts carried); `TerrainRender.AnEntitysPartTurnsAsTheHostSays` (on the GPU: a blade off the model's origin north at rest, east yawed 90 about its node, another ID's articulation not moving it, hidden not drawn). Mutants caught: the hidden part drawn, the turn reversed, the pivot left out, the offset not in the part's axes, the part's vertices not about its pivot, a part found in the scene never marked so, the pose's parts dropped, shear allowed, a zero z scale let through, a bad ID also reported as a duplicate.

## D-064 Articulated parts' rates: CIGI Rate Control

**Status:** Accepted (2026-12-04)

A part's rotation rate, for a spinning part's blur (the next decision: the blur drawn across the angle a part turns in one frame needs its rate) and for the IG to turn it smoothly between the host's messages. The ICD's packet for it, not one of Fovea's own.

- **The packet:** Rate Control (ICD 4.1.8, Figure 52, p. 78; Table 14, pp. 78-81): the entity, the part, Apply to Articulated Part (byte 5 bit 0), Coordinate System (bit 1), the linear rates along x, y and z (m/s) and the roll, pitch and yaw rates (deg/s), in either byte order, reserved bits ignored on the way in and sent as zero.
- **What it means (p. 78):** "the IG maintains that rate until a new rate is specified by the Host. If the Host changes the position and/or orientation of an entity or articulated part, the IG will perform the transformation and extrapolation will continue from that state"; all rates zero, it stops; destroyed, its rates go. For a part the rates are in its own frame, the submodel's (Table 14), as its angles are (D-063); Coordinate System is ignored then (p. 79).
- **The state:** each `Articulation` keeps its offsets and angles as they were at `set_at`, and its rates. `articulation_at(a, t)` carries it on to `t`: offsets plus their rates times the time, angles likewise, yaw wrapped to [0, 360) and pitch and roll to [-180, 180) (the same rotation; the ICD's ranges, p. 73-74; a pitch rate turns the part past 90, as a rate must).
- **The time:** a packet's time is its message's sample time, as an entity's pose takes it (`Pose::sample_t`, milestone 2's smoothing, `docs/milestone-2.md`): the host's clock where its messages are stamped (its zero placed where the fastest message puts it, creeping at 100 ppm), else the arrival. Any packet that sets a part (Articulated Part Control, its short form, Rate Control) first carries it on to that time, so what it sets starts from there and what it doesn't set keeps going. The renderer carries each modelled entity's parts on to the time the frame is seen (`entity_poses`, D-059's `at`), so a part turns between messages at its rate. Not gated by Extrapolation/Interpolation Enable (IG Control's, or an entity's): those switch off the IG's own guess at an entity's motion (ICD p. 43), where a rate is the host's explicit command, kept until it changes it (p. 78); chosen so.
- **An entity's own rates** (Apply to Articulated Part off) are counted (`entity_rates_ignored`) and not read: Fovea smooths an entity between its Entity Controls from their samples (D-047), and its views ride the entity, so two extrapolations would disagree.
- **A host's freeze:** a part keeps its rate until told otherwise, so a host that freezes must send its rates as zero (this follows from p. 78; the ICD states no rule for it). If it stops sending, the IG keeps the part turning; if it keeps sending the same angle with the rate unchanged, the IG draws the part a little past that angle (the rate times the frame's lead on the message), jittering with the timing (about 1.5 degrees a millisecond at 1548 deg/s).
- **Defaults:** a part's rates start at zero; the ICD leaves them "Model-dependent" (Table 14, pp. 80-81): Fovea's are fixed, not configured.
- **A host that goes:** its parts keep turning at their last rates (the ICD's rule), while its entities hold still: Fovea has no host-loss timeout.
- **The test host** sends each spinning part's Rate Control with its angle.
- **Tried:** `Cigi.RateControlMatchesTheIcdInBothOrders` (the figure's bytes, each flag bit alone, reserved bits and bytes sent as zero, its size, not taken as another packet); `SceneState.ArticulationsCarryOnAtTheirRates` (still without rates, each angle and offset carried on, wrapped each into its own range, in two steps as in one, backwards, a hair under a turn kept below 360); `CigiAdapter.PartRatesCarryOnFromWhatTheHostSets` (rates kept, linear ones too, a set yaw starting afresh while the roll not set carried on by the time between, zero rates stopping it there, an entity's own rates counted, a rate for a new part making it, gone with the entity), `PartTimesAreTheHostsStamps` (stamps slower than arrival: the parts' times follow the stamps); `RideEntities.EntityPosesAreTheModelledActiveOnes` (a pose's part carried on to the pose's time); the fuzzer's round trip and the adapter's steady state (no allocation) with Rate Control. Mutants caught: no carrying-on before a set, the two flag bits swapped, the roll rate read from the pitch rate's field, the poses not carried on, roll wrapped as yaw is, pitch wrapped as yaw is, the wrap's edge at 360, a rate's time taken from arrival rather than the stamp, the z rate dropped.

## D-065 A spinning part blurred across the turn it makes in a frame

**Status:** Accepted (2026-12-04)

At 60 Hz a helicopter's rotors alias: a four-blade main rotor at 258 rpm turns 25.8 degrees a frame and is seen as separate blades; a tail rotor at 124.6 rad/s turns 119 degrees a frame and is seen turning at a quarter of its speed (Aerie A-048). The eye sees a blurred disc. The user chose, between the two approaches simulators' documentation describes, the drawn blur over an authored blur disc:
- *A blur disc* (read 2026-12-04): X-Plane's "Custom Prop Discs" (developer.x-plane.com/?p=6694), where "in disc mode the physical prop is not drawn – instead one or two proxy textures are drawn", with transparencies and cells for main and tail rotors; Microsoft Flight Simulator's older SDK (How_To_Make_An_Aircraft, Texturing/Propellers_And_Turbines), still, slow and blurred states with their own textures.
- *A drawn blur* (read 2026-12-04): Microsoft Flight Simulator 2024's SDK (Propellers, Turbines and Blades): "no longer any need to create 'stopped', 'slow' and 'blurred' versions, since all blurring is handled by the simulation", which draws "N additional times the object mesh and apply a shader", N, "depending on the rotation speed", going "easily to 15". It gives no formula, and its textures stay opaque.

**What Fovea draws.** The time average over the frame, sampled: a part with a rate (D-064) is drawn as `blur_copies` copies, each where the part is at one moment of the frame's period, the moments evenly spread across it, centred on the time the frame is seen. Each copy writes only the MSAA samples whose moment is its own: a pixel's samples are given moments evenly spread from an offset that varies across pixels and frames, so each sample sees the part at one instant and the resolve averages them; neighbouring pixels see other instants, and so does the next frame. Overlaps between copies average rightly, in any order, with no transparency pass or sorting, against the scene's depth as any model. With one sample a pixel, each pixel sees one instant (a dither). The shadow maps do the same per texel (one moment a texel), so a spinning part's shadow is a dithered disc, averaged by the shadow filter (about 16 texels in the near cascade's: a shimmer, the dither new each frame), not a strobing blade.
- **How many copies:** one for each 0.25 m (`kBlurArcM`) its farthest point (its radius about its pivot, `ModelPart::radius_m`) travels in the frame, at the fastest of its yaw, pitch and roll rates, at most 32 (`kMaxBlurCopies`); one copy (as before, unblurred) where it travels less. A blade's copies so overlap: 0.25 m is the UH-60A tail rotor blade's chord (Eyas's `uh60a.yaml`, 0.81 ft), the narrowest blade here. The main rotor (8.18 m, 25.8 degrees a frame) is drawn 15 times, the tail rotor (1.34 m, 119 degrees) 12. A first try at one copy per 8 degrees drew the main rotor's 4 copies 1.1 m apart at the tips, seen as 4 separate blades (and 4 shadows): a comb, not a blur.
- **The offset:** interleaved gradient noise of the pixel, moved each frame. A hash first: white noise, seen as grain; the gradient noise is a finer, even pattern. Either way a still frame shows the dither as a fine pattern over the disc; it moves every frame. With 8 samples a pixel (`[display] msaa = 8`) it is much finer than with 4: seen on the desk's GPU with a UH-60M model at KHSV.
- **Its cost:** the part's triangles times its copies, the rotors' few thousand; no pass, target or pipeline added (the draw record's three unused words carry the copy, the count and the frame's seed; the fragment shader writes its sample mask, ANDed with alpha to coverage and the rasterised coverage, and masking depth too, so one copy never hides another's samples). Every model fragment now runs the mask's test (returning at once unblurred); unmeasured. A separate pipeline for blurred draws would isolate it if a profile ever shows it.
- **The period** is the frame rate configured (`[display] target_hz`), not the interval measured: headless runs and replays stay exact. A display slower than it (or a missed frame) under-blurs, a faster one over-blurs.
- **What blurs:** a part's angular rates set its copies; a part with only linear rates (a door sliding, gear lowering) isn't blurred. A part with both has its copies' offsets spread too, a little past its culling sphere (its rate times half a frame).
- **Not exact:** the resolve weights each sample by 1 / (1 + its luminance) (D-028), not equally, so a disc of dark blades over a bright sky reads a little darker than the plain time average; the samples, not every instant, are averaged (a pixel's 4 or 8 instants of the copies' 15 for the main rotor, 12 for the tail, up to 32). Seen with 4 samples in the GPU test, a blurred blade's colour summed is about 1.4 times the still blade's (most of the blur's pixels partly covered, bent by the weights and the tone map); with 1 sample, its coverage, within 10%.

**Tried:** `PartBlur.CopiesFollowTheTipsTravelInAFrame` (none still or under a step, the main and tail rotors' 15 and 12, the most, a longer frame, NaN); `TerrainRender.ASpinningPartIsBlurredAcrossItsTurn` (on the GPU, with 1 and 4 samples: a blade spinning a quarter turn a frame; with 1 sample its red pixels over 8 frames as many as the still blade's, within 10%, and its red reaching the outer copies' corners 43.6 degrees either side, within a pixel; with 4, its red between 0.6 and 2 times the still blade's, and short of the corners; a part whose tip travels under a step drawn exactly as before). Mutants caught: every copy writing every sample, with 1 sample or with 4; only sample 0 written; the copies all at one moment; the moments shifted half a step; the copy count rounded down. Not tested: the shadow's dither, and the dither moving each frame (seen on the desk).

## D-066 Other simulations' entities from DIS: a receiver beside CIGI

**Status:** Accepted (2026-12-08)

A host's operator wants entities from a DIS network (other simulations, semi-automated forces) shown by the IG. Image generators commonly hear DIS themselves while their host drives the ownship and views over CIGI: VRSG is described as "a DIS-based solution … fully interoperable with other compliant applications through DIS itself or" CIGI (Shephard, Military Training Technology Report 2023, read in a search result). So Fovea gets a DIS adapter of its own, its host untouched (a host keeps flying its one aircraft; no network traffic through its frame).

**Sources.** IEEE Std 1278.1-2012, DIS application protocols, cited here by clause, table and printed page; it is copyrighted and not in this repository (its tables are read and Fovea's own code written from them, never its text copied). SISO-REF-010 (v37, 2026), its enumerations, which the standard requires (clause 2, p. 10): the values used are cited by UID; reprinted with permission from SISO Inc. Neither document is in this repository.

**Step 1 (this): received and kept.**
- **Its own thread and state**, as the puff stream (D-039): `DisAdapter` on a `PollThread`, publishing `RemoteFrame`s through a `TripleBuffer` (`RemoteEntityState`, `libs/core`), so the CIGI adapter stays the one writer of `SceneState` and a busy network never delays the host's entity updates or terrain answers. Protocol-neutral state: an entity's identity and type are opaque 64-bit keys (DIS's Entity ID, site, application, entity; its Entity Type's seven fields, most significant first), its location ECEF, its orientation body to ECEF, its motion as D-067's `Motion` with its velocities as received.
- **The PDUs** (`libs/net/dis.*`): the PDU Header (Table 98, p. 303), the Entity State PDU (7.2.2, Table 134, pp. 338-340: 144 octets and 16 a Variable Parameter record) and the Entity State Update PDU (7.2.5, Table 137, pp. 345-346: 72 and 16 a record), big-endian (6.1, p. 219). PDU Type 1 and 67 (UID 4); Protocol Version 7 (1278.1-2012) and 6 (1278.1A-1998) read (UID 3). Version 6's Entity State is read with 2012's layout: unchecked (no copy of 1278.1A-1998 here); its header's PDU Status octet was padding then, and Fovea doesn't use it. Bundled PDUs (one after another in a datagram, each its Length long) are read in turn; a Length that doesn't fit rejects the datagram's rest.
- **Coordinates.** Location: geocentric, WGS-84, metres (1.6.3.1, p. 3), Fovea's ECEF as is. Orientation: psi about Z, then theta about the new y, then phi about the newest x, taking the world axes to the body axes (1.6.3.2, p. 5; the world-to-body matrix, E.7.2.5, p. 678): body to world is Rz(psi) Ry(theta) Rx(phi), the composition `body_to_ned` makes, its parent axes ECEF's here. The body axes are x forward, y right, z down, their origin the centre of the entity's bounding volume (1.6.3.2, p. 4): a model drawn there will need its offset to it (step 3).
- **Receipt.** Only the configured exercise (6.2.34, p. 271: one per network); other exercises, versions and PDU types counted and skipped. A PDU not more current than the state held is discarded (5.3.2.5, p. 54); the standard doesn't say how to judge it, so: its timestamp (6.2.88, p. 323: bit 0 absolute or relative, the rest the time past the hour) behind the held one's by less than the entity's timeout, both of one kind: a PDU delivered out of order. Further behind is the sender's clock gone back (restarted, or a new owner's relative clock), taken as current, not held out until the entity times out (the review's). An equal stamp is taken (a sender that doesn't stamp). Values that aren't finite (location, orientation, velocity, acceleration, angular velocity) reject the PDU: an open port. Protocol Family must be Entity Information/Interaction (1). An Entity State Update for an entity no Entity State has stated is counted and skipped: its type and dead reckoning come only with an Entity State; one for a known entity moves it and keeps those.
- **Removal.** At once when its appearance's State is Deactivated (bit 23, the same in every appearance record, UID 31-43; 5.3.2.5, p. 54), from an Entity State or an update; a Deactivated PDU for an entity not held is counted. A deactivated entity is remembered for its timeout (the last 64), so a state older than its deactivation, delivered late, doesn't bring it back; a newer one does (it has rejoined). After its timeout with no state: its heartbeat times the timeout multiplier, Table 25's defaults (pp. 224-228), 5 s × 2.4 = 12 s, or 1 min × 2.4 = 144 s for one whose dead reckoning is Static (4.2.7.2 d, p. 37); configurable, as the standard says an exercise agrees them. The Remove Entity PDU is a request to the entity's owner, which then sends a Deactivated state (5.6.5.3, p. 95): skipped. Frozen (bit 21) is kept for the next step (no dead reckoning while frozen, 5.3.2.3.5, p. 53).
- **Configured:** `[dis] port, exercise` (required), `listen_address`, `group`, `timeout_s`, `stationary_timeout_s`, `capacity` (1,024, at most 4,096: entities are found by a linear search, cheap at that size).
- **Not taken (yet):** timestamps for timing (the receipt time is used as the time of validity, which the receipt rules allow for absolute and relative timestamps alike, 4.6, pp. 43-44, item 3 i, "except as needed for dead reckoning", item iii: the next step reads it); the guise rule's Alternate Entity Type (5.3.2.6, p. 55: needs the IG's own force); Variable Parameter records (articulated parts, Annex I); other PDUs.

**Later steps:** dead reckoning, all nine algorithms of Annex E (pp. 673-689; a receiver shall implement them all, 5.3.2.3.3 b, p. 53); drawing entities by type in every view, each model offset to its bounding volume's centre.

**Tried (step 1):** `Dis.EntityStateMatchesTable134`, `EntityStateUpdateMatchesTable137` (each PDU built byte by byte from its table, every field a value of its own; short ones refused); `DisAdapter.KeepsAnEntityWhereItsStateSays` (its fields; psi 90 degrees turning its x to ECEF's +Y), `EulerAnglesTurnInTheStandardsOrder` (against E.7.2.5's matrix), `UpdatesMoveItAndKeepWhatTheyDontCarry`, `OlderStatesAreDiscarded` (across the hour too; an equal stamp taken), `DeactivatedAndSilentEntitiesGo` (12 s, 144 s for Static, Deactivated at once), `FiltersAndBundles` (exercise, version, type; PDUs end to end; a bad Length), `AFullTableDropsNewEntities`, `ReceivesOverUdp`, `AClockGoneBackIsTakenNotHeldOut`, `ValuesThatArentFiniteAreRefused`, `DeactivationsAndWhatComesAfter` (unknown, an update's, a late older state, a newer one), `LengthsAndFamiliesInABundle` (a zero Length, one short of the fixed part, another family); `Config.Dis`. Mutants caught: the update's orientation and the state's acceleration read from the wrong offsets, the Deactivated bit, the stale check without the hour's wrap, no stationary timeout, theta and phi swapped, no exercise filter, no stale window (a clock gone back held out), orientation not checked for finiteness, no memory of deactivations, no family check.

## D-067 Dead reckoning a remote entity: Annex E's nine algorithms

**Status:** Accepted (2026-12-08)

Step 2 of D-066. A receiver keeps a dead reckoning model of each remote entity by the algorithm its latest Entity State names, implementing every one (IEEE 1278.1-2012, 5.3.2.3.3 b, p. 53), and draws it where that model puts it (E.4, p. 673). `dead_reckon(entity, dt)` (`libs/core`): where an entity has got to `dt` after its state, its position ECEF and its body axes to ECEF.

- **Protocol-neutral** (the review's, by D-011): core knows a `Motion` (held, or world or body axes; accelerating or not; turning or not), not DIS's numbers; the DIS adapter maps its Dead Reckoning Algorithm onto one (`dis::motion_of`) and keeps the number itself only for the Static entity's timeout.

- **The algorithms** (Table E.1, p. 675; their numbers SISO-REF-010 UID 44): 1 Static, held; 2 FPW and 5 FVW, P0 + V t (+ ½ A t²), orientation fixed; 3 RPW and 4 RVW, likewise, turning; 6 FPB, 9 FVB, 7 RPB and 8 RVB in body axes, P0 + R0ᵀ (R1 Vb (+ R2 Ab)), fixed (6, 9) or turning (7, 8). Turning is R = DR R0, world to body, DR taking body coordinates at t0 to those at t0 + t: DR = ((1 − cos)/|ω|²) ωωᵀ + cos I − (sin/|ω|) [ω]× (E.7.2.3-4, pp. 676-677; ω the body axes' angular velocity, held to the next state); R1 and R2 the integrals of the body axes' turning (E.7.3.2, pp. 679-680). The body algorithms 6 and 9 use ω for their path though they don't turn the drawn orientation (Table E.1). Annex E's quaternion route (E.7.4, E.8.2.3) is the same rotation (E.7.4.1.1, p. 680: "identical results"); the matrices are used.
- **Small angles.** Annex E gives the closed forms only; as the angle turned, x = |ω| t, goes to 0 their terms near 1 cancel and are divided by up to |ω|⁴, so a slowly turning entity's position was millimetres of rounding noise (found by this decision's test: 1.8 mm off at 1e-7 rad/s). Each coefficient is taken as a function of x (`(1 − cos x)/x²`, `sin x/x`, `(x − sin x)/x³`, `(½x² − cos x − x sin x + 1)/x⁴`, `(cos x + x sin x − 1)/x²`, `(sin x − x cos x)/x³`), from its Taylor series to x⁴ below x = 0.05 (under 1e-11 from the closed forms there, checked at 60 digits) and from the closed form above. No turning at all is then the series' limit, not a special case.
- **Not dead reckoned:** a frozen entity (5.3.2.3.5, p. 53), neither moved nor turned; Static; an algorithm the standard doesn't define for a receiver (0 Other, 10 and past: the standard doesn't say what a receiver does with one, 5.3.2.3.2 g, pp. 52-53): held where its state put it, not guessed at. A time that isn't finite and above 0 holds it too; its orientation is normalized before use, so a caller's rounding can't scale its path.
- **The time** is the state's receipt time (D-066; the receipt rules allow it, and a timestamp "may" be used to dead reckon, 4.6, pp. 43-44, item iii). The acceleration in a body algorithm's state is taken as Annex E's Ab, the body velocity's own rate of change (E.7.3.2, p. 679; 1.6.3.3, p. 5: a steady turn has none).
- **Not done:** smoothing a jump at a new state (allowed, not required: 5.3.2.3.3 c, p. 53; E.9, p. 689); Other Parameters' local Euler angles and quaternion (a sender's "should", E.8: the Euler angles are always there).

**Tried:** `DeadReckoning.EachAlgorithmIsTheMotionItStandsFor` (all eight moving motions, a turning, accelerating entity at a general orientation, against the motion integrated step by step, RK4: each body axis turning as B (ω × e_j), built from cross products, not the code's skew matrix; the world ones moving at V + A t, the body ones at B(t)(Vb + Ab t); within a micrometre and 1e-6 of each axis), `ATurnInBodyAxesIsACircle` (half a turn right at 10 m/s: 2r to the right, nose back; world axes straight on), `APitchUpTurnsTheNoseUp` (a quarter turn about y: up a quarter circle, nose up; a roll right: right wing down), `WithoutTurningTheLimitsAreTaken` (none, a hair, either side of the series' edge, within 1e-8 m), `HeldFrozenAndNoTimeHoldIt` (held, frozen's position and orientation, no time or none finite, a quaternion off unit length); `Dis.DeadReckoningAlgorithmsAsMotions` (each number's motion). The test shares two readings with the code, both checked against the standard (Ab as dVb/dt, E.7.3.2 and 1.6.3.3; the body path turning for 6 and 9, E.7.3.1's note): it can't catch a misreading of those. Mutants caught: DR's and R1's skew terms' signs, the skew matrix's y entries swapped, the f, g and h series' coefficients, g's closed form, FPB turning, the body velocity not turned to world, no series, RPW accelerating, frozen not held, an infinite time taken, the orientation not normalized.

## D-068 Remote entities drawn by type in every view

**Status:** Accepted (2026-12-08)

Step 3 of D-066: the DIS entities shown. Drawing other entities was milestone 9's; D-059 drew one model at a configured CIGI entity in observer views only. A network's entities are seen out the window as well, and are many, so they are drawn by their type.

- **By type:** `[[dis.model]]` (`[dis]`'s, at most 32; 64 since D-070): a pattern of DIS's Entity Type (6.2.30; its fields' values SISO-REF-010's, reprinted with permission from SISO Inc.), kind.domain.country.category.subcategory.specific.extra, each a number or `*`, fields left off the end matching anything, packed as the adapter packs a type (`dis::type_key`) with a mask of the fields given; and a `.glb`. An entity is drawn with the first that matches (config order: specific types first), and not drawn if none does: an unknown type is shown as nothing rather than a guess. The core holds the pattern as an opaque value and mask (`RemoteModelConfig`), protocol-neutral.
- **Every view and its shadows,** not only observers' (D-059's limit): the remote entities are placed between the observer's own entity models and the database's placements, so past `kMaxModelDraws` a database's are dropped before them.
- **Where:** each frame the render thread reads the newest published `RemoteFrame` (D-066's triple buffer: no waiting) and dead reckons each entity to the time the frame is seen (D-067), into a fixed list (`kMaxRemotePlacements`, 4,096: no allocation). An entity's location is the centre of its bounding volume (IEEE 1278.1-2012, 1.6.3.2, p. 4): the model's bounds' centre (its rest pose's, articulated parts included) is put there, turned with the entity, unless `offset_m` puts the model's origin there instead (body axes). Its model frame (glTF's: +Z front, +Y up) to the body axes as D-059's.
- **A model loads once** with the database's (as an entity model's), whatever the number of entities drawn with it; one not loaded yet is skipped that frame. Each `[[dis.model]]` table is its own model: two naming one file load it twice (memory, not a fault; since D-070, loaded once).
- **Limits:** `kMaxRemoteEntities` (4,096, core) bounds both `[dis] capacity` and the placements a frame, so none kept goes undrawn for want of room.
- **Not done:** the guise rule (5.3.2.6, p. 55: a receiver of another force draws the Alternate Entity Type; Fovea has no force of its own); articulated parts from Variable Parameter records (Annex I); an IG's own ownship excluded if it also arrives over DIS (an entity ID to skip, when a site sends its aircraft out: Mews's Cast); smoothing a jump at a new state (D-067).

**Tried:** `Config.DisModels` (exact types, prefixes, a wildcard field; their values and masks; bad fields, too many, too large, empty, letters; needs `[terrain]`; `.glb` only; paths relative to the config); `TerrainRender.RemoteEntitiesAreDrawnByTypeInEveryView` (on the GPU, an out-the-window view, a model off its own origin forward and to its left, two patterns both matching, the first with `offset_m`: drawn where the first puts it, its nose north and its left west; another type not drawn; moving north at 5 m/s drawn 10 m on 2 s after its state; placing them allocates nothing; none, nothing). Mutants caught: any type matching, the model not centred (an earlier, symmetric test's survivor), no dead reckoning, observer views only, the country's mask 8 bits wide, the model turned 180 degrees, mirrored, the last pattern matching winning, `offset_m` ignored (the review's). Not tested: the shadows' remote placements (the same list, the shadow pass's loop), seen on the desk's GPU (a test sender's UH-60A circling at KHSV, its shadow under it).

## D-069 The entity types a network sends, reported

**Status:** Accepted (2026-12-08)

`[[dis.model]]` (D-068) is written for the types a network actually sends, which a site often doesn't know until it listens. So Fovea reports them.

- **The adapter keeps the types seen** (`DisAdapter::types_seen()`): each distinct Entity Type of an Entity State PDU of its exercise that it keeps, or would keep but for its capacity, in the order first seen, with the first entity stated with it and how many entities held have been (an entity counts once, again only if a later state changes its type, or if it returns after being removed; an entity over the capacity lists its type with none counted, so the list stays whole when the table is full). States it refuses (stale, out of order, Deactivated, not finite, another exercise's) aren't seen. Fixed storage, 256 types (`kMaxTypesSeen`); entities of types past them are counted (`types_unlisted`). Protocol-neutral as the rest of the adapter: it knows nothing of models.
- **Reported as first seen:** `DisAdapterOptions::on_new_type`, called on the adapter's thread (never the render thread; at most 256 times; a report that throws is counted, `reports_failed`, printed at exit, and the link goes on). Its allocation and I/O are the caller's: the adapter's "nothing allocates after the constructor" excepts it. Fovea's app prints the type, the entity and what draws it: the first `[[dis.model]]` that matches (D-068's rule; its file's name as UTF-8, which can't throw as the code page's can on Windows), or none. **At exit** it lists every type, its entities and its model.
- **Not reported:** the Alternate Entity Type (the guise, D-068's "not done"); Entity State Updates carry no type.
- **Tested:** `DisAdapter.CountsOnlyStatesItKeeps` (a stale state with another type and a first state already Deactivated not seen; the type "Other", all zero, counted for a new entity; an entity over the capacity listed and reported with none counted, its next state not counted; an entity back after its timeout counted again); `DisAdapter.ReportsEachEntityTypeOnce` (two types reported once each, in order, with their first entities; an update and a repeated state not counted again; a type changed counted under the new one; another exercise's not seen; the type's and entity's text); `DisAdapter.TypesPastTheListAreCounted` (256 listed and reported, the rest counted; a throwing report doesn't stop the link). On the desk, a test sender's UH-60A: `DIS: a new entity type, 1.2.225.21.2.1.0 (entity 1:1:42): no [[dis.model]] matches: not drawn`, and the list at exit. Mutants caught: each state counted, a type change not counted, the overflow not counted, no report, entities not counted, and (the review's survivors, now caught) a new entity known only by its type differing, an over-capacity type not listed, an over-capacity entity counted, a stale state counted.

## D-070 A remote model's file loaded once; 64 patterns

**Status:** Accepted (2026-12-08)

A site's mapping (Mews's KHSV: generic models by category and domain, D-068's fallbacks) names one file in many `[[dis.model]]` tables, a pattern can't name a range (every helicopter category is a table of its own), and each table loaded its own copy: a 1024² textured helicopter loaded ten times, about 55 MB of GPU memory and its load time for one model, and 27 of the 32 tables taken before a site adds its specific types.

- **One load a file:** the remote models' entries are shared by file (the same path, as the config resolved it: the same file spelled differently, `./a.glb` and `a.glb`, or a link, is loaded twice, as before D-070, costing memory, not correctness): each pattern keeps its own type, mask and `offset_m`, and points at the model its file loaded. Not shared with `[[entity_model]]` (D-059), whose parts are its own.
- **64 patterns** (`kMaxRemoteModels`): what a mapping by category takes, with room for a site's specific types. Matching is a linear scan, first match wins, per entity each frame: 4,096 entities × 64 patterns at worst, about 262,000 mask-and-compares, a few hundred microseconds (under 2% of a frame, less than the entities' dead reckoning).
- **Tested:** `TerrainRender.RemoteEntitiesAreDrawnByTypeInEveryView` (two patterns naming one file and a third another: two models loaded; an entity matching the second, sharing the first's model, drawn by its own rule (centred, no `offset_m`); one matching the third drawn with its own model); `Config.DisModels` (64 taken, 65 refused). Mutants caught: each pattern its own load, every pattern the first file, the old limit, a shared pattern taking another's `offset_m`, the third pattern pointed at the first's model.

## D-071 The observer watching other simulations' entities

**Status:** Accepted (2026-12-10)

An operator watching the ownship from outside (D-057) wants to look at the others too: where the traffic is, how a formation flies. The observer's camera needs no new mode, only another target.

- **Stepped to by the keyboard,** on the observer's window as its other controls: Tab the next, Shift+Tab the previous, in order of distance from its own entity (then by key, so the order is total), its own before the nearest and after the farthest, so Tab past the farthest comes home; Home or R (the reset) home too. One step a press: a held Tab's repeats are ignored, and Tab with Ctrl, Alt or the system key is the system's. The steps cross threads as D-057's controls (an atomic sum); the render thread takes them once a frame, when its own entity is active (until then they wait), and keeps the target. `observer_next_target` (core) is one pass over the frame (no sort, no allocation): the nearest farther than the current (or the farthest nearer); a current one no longer in the frame counts as none. The order is by the entities' last states (a keypress's, not a frame's, worth dead reckoning them all).
- **Watched as its own:** each frame the render thread finds it in the frame it draws (one `latest()` a frame, shared with the drawing, D-068), dead reckons it to when the frame is seen (D-067), once, and puts the camera at it there (its heading for tether); the label's distance is from there too, so it moves as smoothly as the camera. Gone from the network (timed out, deactivated), the camera goes home.
- **Labelled:** a line at the observer view's bottom left (the debug overlay's ImGui, its timing window off: `OverlayContent::timing`, `label`): the entity's marking, its site:application:entity, its type and, with its own entity active, its distance; watching its own, how many others there are to step to ("Watching own entity", the renderer's words being generic); nothing seen when there are none. On by itself where there's `[dis]`, an observer channel and windows: not headless (nobody steers it; it would be drawn into `--dump`'s images); on the first observer channel; with `--overlay` (one overlay a process) only if that's the overlay's channel.
- **No allocation on the render path,** the label too: formatted into a fixed buffer; its window made at its longest when the overlay is enabled (made first when an entity arrived, it would allocate then); always drawn, off the view when there's nothing to say (a window drawing nothing is left out of the frame's draw lists, and the list grows when it draws again; hidden a minute, ImGui would free its buffers); ImGui's Vulkan buffers made a megabyte at once (`MinAllocationSize`), so a longer line never grows them mid-frame. (Turning ImGui's compaction off instead, `ConfigMemoryCompactTimer = -1`, made its steady frames allocate: not done.)
- **The marking:** the Entity Marking record (IEEE 1278.1-2012 6.2.29, Table 55, p. 266: a character set, UID 45, and 11 octets, at 128-139 of the Entity State PDU), kept with the entity as `name`: its octets to the first NUL, each outside printable ASCII shown as '?' (the overlay's font is ASCII), whatever its character set (U.S. Army Marking and Digit Chevron aren't decoded).
- **Not done:** picking from a list on the operator's page (a path from the network to the page that doesn't exist yet); a target kept across a restart; the camera eased from one target to the next (it jumps); the ownship's own echo on the network left out of the steps (once a site sends its aircraft out on the group its IGs hear, the first Tab will stop on it, about 0 m away: an entity ID to skip, D-068's "not done" too).
- **Tested:** `Observer.StepsThroughRemoteEntitiesNearestFirst` (both ways round, a tie by key, one not in the frame, step 0, a position not finite skipped, an empty frame); `Observer.TargetStepsAddUpAndAResetClearsThem`; `RideEntities.AnObserverWatchesARemoteEntityItStepsTo` (the nearer first, then the farther dead reckoned 2 s on, its distance from there; home past the farthest, Shift+Tab to the farthest, a target gone giving way, two steps in one frame, a step waiting while its own entity is inactive, a reset; the same view as watching an entity there; no allocation); `FrameLoop.TheObserversLabelSaysWhatItWatches` (both lines, without a distance, the longest cut short); `FrameLoop.TheObserversLabelDrawsAloneAtTheBottomLeft` (on the GPU: the label, no timing window, an empty one leaving the picture as it was); `FrameLoop.TheObserversLabelIsDrawnThroughTheLoop`; `FrameLoop.SteadyFramesWithTheObserversLabelAllocateNothing` (warm with nothing to say, then the label appearing, longer and shorter, hidden now and then); `Dis.EntityMarkingIsReadAndShown`. Mutants caught: no tie-break by key, the steps reversed, a reset keeping the target, the target not followed, a gone target kept, the target not dead reckoned, the distance from its last state, one step a frame, the marking read an octet early, a label with nothing to step to, the label not passed to the overlay, no label warm-up, the window dropped when empty, an empty label left in view. Not caught by a test: the minimum buffer size (on lavapipe, Vulkan's memory isn't `operator new`'s), and the keys' repeat and modifier rules (SDL's events, untested here).
