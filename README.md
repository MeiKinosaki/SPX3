# SPX3

**Development milestone: v0.9b — 26% overall progress**

## v0.9b milestone — 26%
- Improved `src/prx_module_manager.h` export ownership and symbol resolution: multiple loaded PRX modules may provide the same symbol, each provider is tracked by owning module, unloading one module removes only its own providers, and ELF global exports take precedence over weak exports (newest provider wins ties). This remains name-based ELF symbol resolution, not PS3 NID/library-ID resolution; dependency lifetime tracking, import stubs, SELF authentication, and firmware ABI coverage remain incomplete. No build, test, or commercial-game boot is claimed.
- Extended the unencrypted PPC64 PRX relocation handler in `src/prx_loader.h` with `ADDR16_HIGHER`, `ADDR16_HIGHERA`, `ADDR16_HIGHEST`, `ADDR16_HIGHESTA`, `ADDR16_DS`, and `ADDR16_LO_DS`; DS-form patches preserve the instruction's low XO bits. These additions do not provide PS3 PRX metadata/NID import resolution, encrypted SELF handling, or complete relocation coverage. No build, tests, or game boot are claimed.
- Reworked `src/rsx_command_processor.h` into an incremental FIFO packet decoder: incomplete method packets are buffered across `Submit` calls, packet lengths are bounded by the hardware header field and a fixed 2048-word buffer, register-range validation happens before writes, and callers can inspect pending-word count. This is still only FIFO/method-state ingestion; no RSX shader, texture, surface, rasterization, synchronization, or graphics API backend is implemented. No build, test, or commercial-game rendering is claimed.
- Improved LV2 PPU-thread lifecycle handling in `src/lv2_runtime.h`: detached threads now release their allocated stack both on normal exit and on interpreter fault, and clear the stored stack range to prevent accidental repeated frees. `join` now reports an output-memory write failure instead of silently returning success, and thread priority updates enforce the configured 0x100–3071 range. This remains an emulator-side approximation; syscall IDs/ABI details and scheduling behavior are not verified against retail firmware. No build, tests, or commercial-game boot are claimed.
- Extended PPU shift execution in `src/ppu_interpreter.h` with arithmetic word-immediate shift (`srawi`) and arithmetic doubleword-immediate shift (`sradi`) paths, including sign-fill, discarded-bit carry handling, and record-form CR0 updates. This is still partial instruction coverage and has not been compiled or validated against commercial game code; no build, test, or game boot is claimed.
- Expanded the PPU integer execution path in `src/ppu_interpreter.h`: added the PPC rotate-and-mask family (RLWIMI, RLWINM, RLWNM), additional logical operations (NAND, EQV, ORC), record-form CR0 updates for supported logical/shift operations, and corrected variable shift handling so out-of-range counts do not invoke host-language undefined shifts. Arithmetic-right-word shifts now include sign-fill behavior for counts at or above 32 and update the XER carry bit for discarded negative-value bits. This is still a partial PPC64 interpreter: instruction coverage, exact XER corner cases, VMX, privileged behavior, and PS3 ABI integration remain incomplete. No build, test, or commercial-game boot is claimed.
- Refined the SPU MFC tag path in `src/spu_interpreter.h`: added explicit immediate/any/all update-mode state, cleared stale completion bits when a tag is reused, made immediate tag reads non-blocking, and made the tag-status channel count the currently completed selected tags. This remains a partial synchronous model: command completion is serviced by the host scheduler, error reporting is not a full Cell MFC status implementation, and ordering/timing/interrupt behavior is not hardware-accurate. No build, test, or commercial-game boot is claimed.
- Added an initial unencrypted SPU ELF32 big-endian (EM_SPU) loader in `src/spu_elf_loader.h`. It parses PT_LOAD segments, validates file/memory bounds, alignment, overlap and entry-point mapping into the 256 KiB local store, stages zero-filled BSS, and creates a runnable SPU unit only after the full image is prepared. The LV2 runtime now exposes `LoadSpuExecutable` to load such images into its process-owned SPU domain. This does not load encrypted SELF/SPU modules, perform SPU PRX relocations/import binding, discover executables inside commercial game containers, or initialize firmware services. No build, test, or game boot is claimed.
- Extended the initial SPU subsystem with guest-visible MFC channel registers (LSA, EAH, EAL, size, tag ID, command, tag mask/update/status), a bounded FIFO of GET/PUT DMA commands, tag completion tracking, and RDCH/RCHCNT access to tag status. The SPU scheduler services queued DMA commands between execution slices. This remains a preliminary synchronous host-backed MFC model: it does not yet implement the complete Cell MFC command set, reservation/atomic commands, list DMA, barriers/fences, interrupt delivery, precise tag-update semantics, or full hardware timing. No build, test, or commercial-game boot is claimed.
- Added an initial Cell SPU execution subsystem: a decoded-instruction interpreter, per-SPU 256 KiB local store/register state, integer/vector lane operations, local-store loads/stores, direct and conditional branches, STOP signaling, host-fed channel queues, host-visible outbound channel writes, explicit guest-memory DMA GET/PUT helpers, and a round-robin multi-SPU runtime. The LV2 process runtime now owns this SPU domain and clears it on process start/stop. This is not a complete SPU ISA/MFC implementation: instruction coverage is partial, channel semantics and interrupts are incomplete, DMA is exposed as host calls rather than guest MFC command queues, and no commercial title has been booted or validated. No build or tests are claimed.
- Added the first scalar PPU floating-point execution layer in `src/ppu_interpreter.h`: 32 IEEE-754 FPRs, FPSCR condition tracking, single/double floating loads and stores (including update forms), comparisons, arithmetic, fused multiply-add/subtract variants, square root, sign/absolute operations, and single-precision rounding. This is a substantial initial FPU slice, not complete Cell FPU/VMX support; FPSCR exception modes, precise rounding control, denormal behavior, full instruction coverage, and game validation remain outstanding. No build or game execution is claimed for this change.
- Added an initial LV2 PPU mutex lifecycle in `src/lv2_runtime.h`: create/destroy, blocking lock, try-lock, FIFO waiter handoff on unlock, and release of owned mutexes when a thread exits. The current implementation intentionally accepts only the default non-recursive protocol; priority inheritance/protocol variants, condition variables, lightweight mutexes, and full firmware ABI compatibility remain incomplete. This is kernel synchronization scaffolding, not evidence of commercial game boot.
- Added SPU four-lane word equality and signed-greater-than comparison primitives, with tests (commits `825d5731` and `472c40ba`). These are semantic helpers only; binary instruction decoding, channels, and scheduler integration remain absent.
- Expanded SPU vector arithmetic/logic helpers with four 32-bit-lane subtraction and bytewise OR/XOR, with smoke tests (commits `58571e34` and `15478fea`). These are direct semantic helpers, not instruction decoding or a complete SPU execution core.
- Added initial SPU vector execution primitives for four 32-bit lanes (`ExecuteAddWord`) and bytewise bitwise AND (`ExecuteAnd`), with smoke tests (commits `f0d25e10` and `b0d24597`). These are direct semantic helpers, not a binary SPU instruction decoder or complete execution core.
- Expanded SPU local-store support with 128-bit vector transfers and bounds tests (commits `892ff249` and `e3d0ebc7`); this remains state/memory scaffolding, not an instruction execution engine.
- Added initial SPU architectural state in `src/spu_state.h`: 128 128-bit registers, aligned PC, and bounded 256 KiB local store with big-endian 32-bit access. This is state/memory scaffolding only; no SPU instruction decoder, channels, execution engine, or scheduler integration yet. Initial header-only CI passed; follow-up test commit exposed an MSVC constness compile error, corrected in commit `500712d2`, pending validation.
- Retains the v0.3b PPU `mtspr` (DAR/DSISR) and `LMW`/`STMW` work.
- Connected PPU instruction fetches and 32/64-bit guest memory accesses to the shared sparse PS3 `AddressSpace`, while preserving the standalone local-memory constructor for isolated tests.
- Added integration tests covering PPU instruction fetch, `STW`, `LWZ`, big-endian data, and an unmapped instruction-fetch exception.
- Both Windows build and SPX3 Windows CI passed for integration commit `8f46e1af`.
- This is a development checkpoint only. It does not establish PS3 game boot or compatibility.


Independent, experimental PlayStation 3 emulator project for Windows.

## Goals
- Windows 10/11 x64
- Portable distribution (no installer)
- Low-memory-aware design, targeting systems with 4 GB RAM where feasible
- Bounded resource policy for ISO reads, cover decoding, metadata parsing, and I/O chunks
- No mandatory AVX/AVX2 requirement
- CMake-based build and GitHub Actions CI

> **Status:** early development scaffold. This repository does not yet emulate commercial PS3 games. CPU, SPU, RSX, firmware, system software, and game compatibility remain to be implemented and validated.

## Current Windows interface
The initial native Win32 GUI is being developed with an RPCS3-inspired organization, without copying RPCS3 branding or claiming feature parity:
- File: open game/image, add a game folder, install package/firmware menu entries
- Emulation: start, pause, stop, restart menu entries
- Configuration: CPU/PPU/SPU, GPU/RSX, graphics, audio, I/O, system, controls, GUI, shortcuts
- Manage: users, saved data, trophies, save states, patches, cheats
- Utilities: log and memory viewer menu entries
- View: functional switch between report-style list and an icon/grid layout, refresh, favorite toggle, show-all and favorites-only filters. The selected list/grid mode is persisted in `SPX3.ini`; the grid uses the local cover image list when a supported cover is found.
- Windows library prototype: choose and persist one game folder in `SPX3.ini`; scan its top level for folders containing `PS3_GAME` or `PS3_DISC.SFB`, a directly selected `PS3_GAME` directory, `.iso` and `.chd` images, and `.pkg` packages; display detected entries, types, favorites, title/Title ID, category, and application version for extracted folders using a bounds-checked `PARAM.SFO` parser. CHD is currently extension-detected and labeled experimental only: SPX3 does not yet decode CHD containers, extract their PS3 filesystem, or boot CHD games. RVZ is intentionally not included because it is primarily a Wii/GameCube-oriented format, not a native PS3 disc format.

The library scan is a basic prototype, not full game validation. The list/grid switch changes the native Win32 ListView presentation and persists the selected mode. The grid can display local cover images decoded through the Windows Imaging Component (WIC), using a 128×176 display area. Supported extensions are PNG, JPG, JPEG, and BMP; lookup checks `covers/<TITLE_ID>.<ext>`, `covers/<game-folder-name>.<ext>`, and (for extracted folders) `PS3_GAME/ICON0.PNG` or `ICON0.BMP`. Decoding scales images to the thumbnail dimensions before copying pixels and rejects images exceeding a 16-megapixel source-pixel budget. ISO metadata reads are capped at 16 MiB per read. `src/memory_budget.h` centralizes initial low-memory limits (4 MiB PARAM.SFO, 16 MiB ISO read, 24 MiB cover-cache budget, 1 MiB I/O chunk); these are safeguards for individual operations, not a guarantee that total process memory stays below 4 GB. Automated boundary tests cover these limits. An explicit allocation-budget tracker now supports acquire/release accounting, peak tracked bytes, and budget-exceeded reporting. It only accounts for allocations explicitly registered by callers; it is not yet wired to all emulator subsystems and is not total process memory telemetry. The Windows UI reports process working-set and peak values every two seconds and warns at 3 GiB. Memory policy now defines Economy (24 covers, 4 MiB ISO reads, 256 KiB I/O chunks, 256 MiB tracked budget), Balanced (64 covers, 8 MiB ISO reads, 512 KiB chunks, 512 MiB tracked budget), and Performance (128 covers, 16 MiB ISO reads, 1 MiB chunks, 768 MiB tracked budget) profiles. These profiles are selectable from Configuration > Memory profile in the Windows UI and the choice is persisted in `SPX3.ini`; Economy is the default. The active profile now controls the per-read ISO metadata limit and the maximum number of cover images admitted to the image list. While the process memory-pressure warning is active, cover admission is capped at 32 images. The profile's I/O chunk and tracked-allocation budgets remain policy values and are not yet wired into all readers/allocators. The cover cache uses admission control, not eviction of already-loaded images; switching profiles refreshes the library image list so the new admission limit is applied. This is adaptive admission control, not eviction of already-loaded images; automatic eviction and subsystem integration remain pending. Missing or unreadable covers use the default image-list icon. The selected game's context/menu action can request a cover over HTTPS from the GameTDB artwork host; requests run on a worker thread, try a small set of regional paths, cap the response at 5 MiB, check the JPEG signature, and decode the downloaded file with WIC before moving it into `covers/<TITLE_ID>.jpg`. This is an initial best-effort downloader: provider URL/region coverage and successful real-world downloads have not yet been verified, and a failed lookup leaves the library unchanged. ISO metadata parsing now traverses ISO 9660 directory records to locate and parse embedded `PS3_GAME/PARAM.SFO`, exposing title, Title ID, app version, content ID, and category in the properties dialog. Both little-endian and big-endian copies of ISO 9660 extent/length fields are checked. ISO 9660 is the only filesystem currently traversed; UDF is signature/anchor detection only, not a directory reader. PKG metadata parsing, nested folder search, per-game settings, and game boot are not implemented. The `PARAM.SFO` parser also recognizes `APP_VER`, `CONTENT_ID`, and `CATEGORY`; the Windows list currently displays category and application version when present. Extracted-folder `PARAM.SFO` parsing is isolated in `src/param_sfo.h` and has fixture tests for title, Title ID, app version, content ID, category, empty/truncated inputs, invalid magic, and invalid key-table offsets. The test target explicitly includes the `src` directory. A successful Windows CI run is still required to validate compilation and execution. Favorites are stored in `SPX3.ini`, can be toggled for a selected detected item, and can be filtered with all-items/favorites-only views. The library also has a live title/serial search field. Most emulator actions and all settings pages remain placeholders. A detected entry is not bootable.

## Build on Windows
Requirements: CMake 3.20+ and Visual Studio 2022 C++ workload.

```powershell
cmake -S . -B build -A x64 -DSPX3_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

GitHub Actions workflow: `.github/workflows/windows-ci.yml`. It builds Windows x64, runs the smoke test, and packages the current executable as a ZIP artifact. A successful workflow run is required before calling the build validated.

## Graphics API version requirements
- **Vulkan backend target: Vulkan 1.2 minimum.** Vulkan 1.0/1.1 are not acceptable fallbacks.
- **OpenGL backend target: OpenGL 4.6 minimum.** OpenGL 4.5 and older are not acceptable fallbacks.
- Direct3D 11 and Direct3D 12 remain separate backend targets.
- The version constants and minimum-version comparison helper are in `src/graphics_backend.h`. Automated tests cover acceptance/rejection around the exact Vulkan 1.2 and OpenGL 4.6 boundaries.
- Runtime capability detection, device/context creation, and RSX rendering are still unimplemented; these requirements do not mean the renderers are operational.

## Parallel development tracks (v0.2b)
- **Graphics backend preferences:** Windows menu now offers Direct3D 11, Direct3D 12, Vulkan 1.2, and OpenGL 4.6 and persists the choice in SPX3.ini. These are preferences only; no backend is implemented or used for rendering.
- **RSX renderer:** next work includes a renderer interface, RSX state translation, render-target management, shaders, textures, synchronization, and backend execution. The current RSX FIFO processor only decodes bounded packets and stores method registers.
- **CPU / Cell:** continue PPU instruction coverage, exceptions and memory translation, and build the SPU execution path. The current PPU interpreter is partial.
- **Game execution:** connect disc/package readers to ELF/SELF loading, guest memory, firmware/kernel services, threads, syscalls, and the boot lifecycle. Detection and metadata parsing are not execution.
- **Menus and diagnostics:** expand actual per-subsystem settings pages, logs, memory diagnostics, and input/audio controls; distinguish visible menu entries from implemented behavior.
- **CHD:** continue container decoding and PS3 filesystem extraction as a separate active track; current support is extension detection only.

## Planned subsystems
- Cell Broadband Engine: initial PPU interpreter (`src/ppu_interpreter.h`) now executes a small tested instruction subset (addi/addis, ori/oris, xori, andi., add, or, lwz, stw, b, bl, and bclr); this is not yet a complete PowerPC/Cell processor and now has a minimal exception-entry/return skeleton for program and data faults; exception state, privileged semantics, MMU translation, floating point, vector/VMX, and cycle-accurate behavior remain incomplete.
- Cell Broadband Engine: SPU
- RSX graphics processor
- Memory and address translation
- Interrupts, timers, and synchronization
- Audio and input
- Firmware/system software interfaces
- Game compatibility and diagnostics

## Validation policy
A feature is considered implemented only when code exists; compiled only after a successful build; and tested only after a reproducible test has actually run. These statuses are tracked separately.

## License
GPL-3.0. See [LICENSE](LICENSE).
