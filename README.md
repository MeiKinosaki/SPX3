- PPU opcode coverage now recognizes `dcbst`, `dcbf`, `dcbtst`, `dcbt`, and `icbi`. They are modeled as no-ops because this interpreter currently has no guest-visible CPU cache; instruction fetches and data accesses use the coherent backing-memory model. This is not a cache-coherence or timing implementation.

- LV2 mutex destruction now distinguishes an unknown mutex handle (`CELL_EINVAL`) from a valid mutex that is still owned or has waiters (`CELL_EBUSY`). A busy mutex remains registered, preserving its ownership and waiter state.

- SPU MFC GET/PUT transfers now use a fixed 16 KiB stack scratch buffer (the architectural command-size cap) instead of allocating a temporary `std::vector` for each DMA. This bounds transient host memory and removes per-command heap allocation; it does not change DMA timing or coherence semantics.
- RSX `CommandProcessor` now provides `AttachMethodState()`/`DetachMethodState()` to connect validated FIFO method writes directly to the renderer-facing `MethodState` dirty-register mirror through the existing callback. The caller must keep the attached state alive until detached. This creates the software state bridge, not automatic draw-call or shader execution.

- RSX `MethodState` now exposes `WriteBatch()` for packet-level method updates. It validates the complete offset list before changing any register, rejects null input for nonzero counts and invalid/alignment-breaking offsets, and then applies values in FIFO order (including repeated offsets) while preserving dirty tracking and generation updates. No build, tests, or rendered-game output are claimed.

- PPU decoder adds `mcrxr` (opcode 31/XO 512): transfers the XER summary flags SO/OV/CA into the selected CR field and clears those three XER flags. This is limited to the architectural summary-bit transfer; broader XER carry/overflow behavior remains partial. No build, instruction tests, or game boot are claimed.

- PPU integer decoder now implements `mfcr` (XO 19) and masked `mtcrf` (XO 144). `mfcr` copies the complete CR to the target GPR; `mtcrf` updates only the four-bit CR fields selected by FXM and preserves unselected fields. This expands condition-register data movement but does not complete XER/FPSCR or exception semantics. No build, instruction tests, or game boot are claimed.

- PPU decoder correction: moved `isel` to its architectural primary-opcode-31/XO-15 decode slot (it had been placed under opcode 19 in the preceding change, where it could not execute correctly) and implemented opcode-19/XO-0 `mcrf`, copying the selected four-bit CR field without changing other fields. This is a focused decoder correction plus one additional CR instruction. No build, instruction tests, or game boot are claimed.

- RSX FIFO decoding now accepts a raw `uint32_t*` plus word count in addition to the existing vector API. This lets callers submit bounded/mapped command buffers without first constructing a temporary vector; the incremental packet carry-over and validation path is shared by both entry points. A nonzero count with a null pointer is rejected. This removes one caller-side allocation/copy opportunity but does not add FIFO jump/call execution or RSX rendering. No build, tests, or game rendering are claimed.

- SPU host-channel injection now has a failure-reporting `TryPushChannel()` path that catches queue-allocation failures; `Runtime::PushInboundChannel()` propagates failure and does not falsely wake a blocked SPU when the value was not queued. The legacy void wrapper remains for compatibility. This is host-side error handling, not hardware channel-capacity modeling or event/interrupt delivery. No build, tests, or game boot are claimed.

- PPU interpreter: implemented `isel` (primary opcode 31, XO 15), selecting between the RA (or zero when RA=0) and RB GPR values using the specified CR bit. This adds a real conditional data-selection instruction used by PPC code; it does not add general VMX/select-vector support or complete PPU coverage. No build, tests, or PS3 game boot are claimed.

- Added a preliminary PPU reservation path in `src/ppu_interpreter.h`: `lwarx` reads an aligned word and records a local reservation; `stwcx.` conditionally writes when that reservation matches, updates CR0, and overlapping stores through the interpreter invalidate the reservation. This is a single-interpreter approximation only: there is no cross-core reservation monitor, atomic synchronization with SPUs/other PPU threads, or complete Cell memory-coherency model. No build, tests, or game boot are claimed.
- Expanded `src/ppu_interpreter.h` with `dcbz` using the Cell PPU's 128-byte cache-block size, plus host sequentially-consistent fences for `sync` and `eieio`. `dcbz` validates the complete aligned block before zeroing guest memory and raises a data-storage exception on an unmapped destination. The fence instructions preserve host ordering but do not model Cell cache-coherency, DMA visibility, or device-specific ordering; the PPU remains partial. No build, tests, or game boot are claimed.
# SPX3

## Linux x86-64 desktop frontend

The Linux build includes a small X11 window when X11 development support is available at build time. Launch `spx3` or `spx3 --gui` inside an X11 desktop session; press Q or Esc to close. If no X11 display is available, the program prints its terminal status instead. The command-line options `--help`, `--version`, and `--platform` remain available.

This is an initial window/frontend foundation only. It does not yet provide a game library, file picker, game boot flow, RSX presentation, or validated commercial-game execution. CI compiles the X11 path and checks window initialization using Xvfb; that is not equivalent to testing a full desktop session.


**Development milestone: v0.1b — 26% overall progress**


### Proteção adaptativa de memória

O frontend Windows monitora o working set do processo e a RAM física disponível no sistema. A proteção adaptativa é ativada quando o processo chega a 768 MiB ou a RAM livre cai a 512 MiB; ela só é desativada quando o processo cai a 640 MiB e a RAM livre volta a pelo menos 768 MiB. Sob pressão, a biblioteca não decodifica capas, o cache é liberado, downloads são adiados e leituras ISO são limitadas a 1 MiB por operação. Sob pressão, o limite de leitura ISO cai para 1 MiB por operação e a política reduz os limites previstos para cache de capas e blocos de I/O. A política também sinaliza que tarefas em segundo plano devem ser adiadas. Isso reduz picos de alocação, mas não garante ausência de travamentos nem substitui a conclusão de um gerenciador global de memória. A integração atual cobre a detecção no frontend Windows e o limite de leitura ISO; a poda efetiva de todos os caches e o adiamento de todas as tarefas em segundo plano ainda precisam ser conectados.

## v0.1b milestone — 26%
- PPU interpreter: added indexed floating-point memory instructions `lfsx`, `lfsux`, `lfdx`, `lfdux`, `stfsx`, `stfsux`, `stfdx`, and `stfdux` (primary opcode 31, XO 535/567/599/631/663/695/727/759). The implementation handles single-precision conversion, double-precision bit preservation, update-form base-register rules, effective-address alignment, and storage/alignment faults. FPSCR exception behavior and full floating-point status semantics remain incomplete. No build, tests, or game boot are claimed.
- PPU interpreter: added indexed byte-reversed memory operations `lwbrx`, `lhbrx`, `stwbrx`, and `sthbrx` (primary opcode 31, XO 534/790/662/918). The handlers compute indexed effective addresses, enforce natural alignment, reverse the transferred byte order, and distinguish alignment exceptions from data-storage faults. This extends PPC memory instruction coverage but does not imply full PPC64/Cell compatibility. No build, tests, or game boot are claimed.
- PPU `isync` (opcode 19/XO 150) now executes an explicit sequentially consistent host fence instead of being an empty placeholder. This models host-side ordering only; it is not a complete Cell instruction-cache invalidation or pipeline model.
- SPU `sync` and `dsync` (opcodes 0x002 and 0x003) now execute sequentially consistent host fences, while `lnop` and `nop` remain no-ops. This provides host memory-ordering semantics but does not yet model the Cell memory consistency model, MFC visibility rules, or DMA/device barriers in full. No build, tests, or game boot are claimed.
- Added cyclic thread-join dependency detection in `src/lv2_runtime.h`. Before a PPU thread blocks in join, the runtime follows the target's outstanding join chain; if it reaches the caller (or encounters an already-cyclic chain), the call returns `CELL_EDEADLK` instead of parking another thread in a deadlock. This complements mutex deadlock detection; it does not implement the full PS3 thread API or validate the provisional syscall numbering/ABI. No build, tests, or game boot are claimed.
- Added round-robin rotation among runnable PPU threads with equal effective priority in `src/lv2_runtime.h`. The scheduler rotates each priority group after the last thread that received a timeslice, avoiding a fixed lower-thread-ID advantage; the rotation cursor is reset when a new process starts. This complements the transitive mutex priority-inheritance calculation but does not replace a fully cycle-accurate PS3 scheduler. No build, tests, or game boot are claimed.
- Added scheduler-side transitive priority inheritance for LV2 mutexes in `src/lv2_runtime.h`. Before each scheduling pass, the runtime propagates the highest waiting-thread priority through mutex-owner chains, then orders runnable threads using the resulting effective priorities. The base thread priorities remain unchanged, so inherited priority naturally disappears after the wait chain is removed. This is a simplified runtime scheduling policy, not a complete reproduction of every PS3 mutex protocol or priority-ceiling behavior. No build, tests, or game boot are claimed.
- Improved LV2 mutex handling in `src/lv2_runtime.h`: blocked threads record the mutex they await, and `MutexWaitWouldDeadlock()` follows owner-to-waiter dependencies before blocking. A detected wait-for cycle returns `CELL_EDEADLK` instead of suspending another thread into a deadlock. Wait edges are cleared when ownership transfers or a thread exits. This is bounded deadlock detection for the current simplified mutex model; priority inheritance, condition variables, recursive mutexes, and verified PS3 syscall ABI compatibility remain unsupported. No build, tests, or game boot are claimed.
- Added preliminary 64-bit PPU reservation instructions in `src/ppu_interpreter.h`: `ldarx` reserves an aligned 64-bit doubleword and `stdcx.` conditionally stores it, updates CR0, and uses reservation-width-aware invalidation when interpreter stores overlap the reserved range. This remains a per-interpreter approximation; reservations are not coordinated across PPU threads, SPUs, DMA, or other memory writers, and it is not a complete Cell atomic/coherency model. No build, tests, or game boot are claimed.
- Corrected and connected the SPU MFC List DMA command path in `src/spu_interpreter.h`: added GETL/PUTL command IDs and dispatch from the MFC command channel; the list-size register is treated as a descriptor count, and the list pointer as a Local Store address. The decoder reads 8-byte big-endian elements, skips zero-length entries, validates supported aligned transfers and queue bounds, then enqueues the decoded GET/PUT operations transactionally. Stall/notify handling and hardware-accurate list completion remain unsupported. No build, tests, or game boot are claimed.
- Added a guest-memory List DMA descriptor decoder to `src/spu_interpreter.h`: it reads big-endian 8-byte descriptors from SPU Local Store, validates descriptor bounds, reserved/stall bits, transfer sizes, effective/local-store alignment, transfer limits, and queue capacity, then submits decoded elements transactionally under the selected tag. This is limited to aligned non-stalling GET/PUT; stall/notify events, finer alignment, larger list scheduling, and hardware-accurate completion semantics remain unsupported. No build, tests, or game boot are claimed.
- Expanded PPU opcode-19 handling in `src/ppu_interpreter.h`: added `bcctr` with the architectural restriction against CTR-decrement mode, and CR logical operations (`crand`, `crandc`, `cror`, `crorc`, `crxor`, `crnand`, `crnor`, `creqv`) using PowerPC condition-bit numbering. `isync` is currently a serialization placeholder, not a host memory/thread fence. No build, tests, or commercial-game boot are claimed.
- Corrected PPU compare instruction decoding in `src/ppu_interpreter.h`: register and immediate compare paths now distinguish word versus doubleword operands and signed versus unsigned comparisons, using the instruction's L bit and updating the selected CR field. Removed an overlapping duplicate arithmetic/logical dispatch block so those operations reach the existing canonical handlers. This is still partial PPC64 execution; no build, tests, or commercial-game boot are claimed.
- Expanded `src/ppu_interpreter.h` with additional PPC64 register-register integer operations: `add`, `subf`, `and`, `andc`, `or`, `xor`, `nor`, `nand`, and `eqv`, including Rc-form CR0 updates. This increases the implemented scalar PPU instruction subset; it does not complete the PPU ISA, VMX/AltiVec, privileged execution, or PS3 ABI. No build, tests, or commercial-game boot are claimed.
- Added native PS3 PPURELA relocation ingestion from both the `PT_SCE_PPURELA` program-header range and the corresponding SCE relocation section, with 24-byte record bounds checks, program-segment index validation, target-address validation, and duplicate-range suppression. The absolute `index_value == 0xFF` case maps to a zero source base. This is a partial implementation using the currently supported PPC64 relocation operations; it does not implement NID/library import tables or SELF decryption. No build, tests, or game boot are claimed.
- Expanded the PRX ELF header gate to recognize the PS3 PPU relocatable ELF type (`ET_SCE_PPURELEXEC`, `0xFFA4`) alongside generic `ET_DYN`. This is only format identification: the loader still relies on ordinary `PT_LOAD`/`SHT_RELA` processing and explicitly does not implement `PT_SCE_PPURELA`, PS3 NID/library tables, or SELF authentication. Do not interpret acceptance of the header type as full native PRX compatibility. No build, tests, or game boot are claimed.
- Improved PPC64 PRX relocation handling for undefined ELF symbols: unresolved `STB_WEAK` references now resolve to zero as permitted by ELF semantics, while unresolved strong imports still fail the load. The symbol-table entry is bounds/overflow checked before its binding is read. This remains generic ELF name-based linking, not PS3 PRX NID/library import support. No build, tests, or game boot are claimed.
- Tightened PRX export publication in `src/prx_loader.h`: the name-based export table now excludes ELF hidden/internal symbols and non-exportable symbol kinds, admitting only default/protected visibility with NOTYPE, OBJECT, or FUNC symbol types and GLOBAL/WEAK binding. This reduces accidental exposure of private or special ELF symbols; it is not PS3 NID/library metadata support. No build, tests, or game boot are claimed.
- Integrated PRX teardown into the LV2 process-start lifecycle: `StartProcess` now calls `StopProcess` before creating a new process and refuses startup if the module manager still reports mapped PRXs after dependency-ordered unload. This prevents silently carrying prior-process PRX registrations into a new process. It does not validate the broader process/firmware ABI or game boot. No build or tests are claimed.
- Corrected `PrxModuleManager::UnloadAll` to release PRX consumers before their providers, removing each module's export/dependency records only after its guest allocation is successfully freed. If a dependency cycle or memory-release failure blocks progress, remaining modules and bookkeeping are retained rather than falsely reported as unloaded. This lifecycle handling is still limited to the manager's name-based dependency graph; no build, tests, or game boot are claimed.
- Hardened the PRX import resolver in `src/prx_module_manager.h`: host-side allocation exceptions while resolving imports or recording provider dependencies are contained and reported through the existing unresolved-import rollback path, rather than escaping with a partially loaded guest module. This is failure containment, not complete PRX metadata/NID resolution. No build, tests, or commercial-game boot are claimed.
- Added dependency ownership to `src/prx_module_manager.h`: while resolving name-based imports, the loader records the owning PRX provider; unloading a provider is refused while any loaded consumer still references it; unloading the consumer or calling `UnloadAll` clears dependency records. This protects mapped code from being freed while another module has imports pointing into it. Dependency discovery remains limited to supported ELF name-based imports and does not implement PS3 NID/library metadata or full firmware module semantics. No build, tests, or commercial-game boot are claimed.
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


- Added an optional zero-allocation RSX method-write observer to `src/rsx_command_processor.h`. Consumers can receive each validated method/value pair with the byte offset of the target register, enabling a later RSX state translator to subscribe without coupling FIFO decoding to a graphics API. The callback is invoked synchronously after each register is committed; this remains an observation hook only, not an RSX renderer, shader/texture pipeline, or backend. No build, tests, or commercial-game rendering are claimed.


- Added `src/rsx_method_state.h`, a graphics-API-independent mirror for validated RSX method writes. It provides bounded register reads/writes, per-register dirty tracking, a monotonically increasing state generation, reset, and a callback compatible with `CommandProcessor::SetMethodWriteHandler`. This creates an explicit FIFO-to-renderer state handoff, but does not define undocumented register semantics or implement surfaces, shaders, textures, rasterization, or a graphics backend. No build, tests, or commercial-game rendering are claimed.


- Added `src/rsx_command_pipeline.h` to connect the incremental FIFO decoder directly to `MethodState`. The pipeline exposes validated method submissions, raw register reads, dirty flags, generation count, pending packet count, write count, and reset. This is an integrated command-to-state path only; it does not decode named RSX register semantics or render graphics. No build, tests, or commercial-game rendering are claimed.


- Hardened LV2 PPU thread creation in `src/lv2_runtime.h`: validates the priority lower and upper bounds and stack-rounding overflow, wraps host allocations/container insertion in exception handling, prepares the complete thread before publishing it, writes the guest-visible thread ID only after insertion, and rolls back the thread and guest stack if publishing the ID fails. This improves failure atomicity; it does not establish full PS3 ABI compatibility. No build or tests are claimed.


- Refined LV2 PPU thread join ownership in `src/lv2_runtime.h`: a joinable thread now records a single joining thread, detached/already-claimed targets are rejected, detach is refused after a join claim, and the target stack is reclaimed after a successful join result is written to guest memory. Immediate and awakened join paths use the same successful-write reclamation rule. This is a lifecycle improvement only; syscall ABI compatibility and race-free behavior still require validation. No build or tests are claimed.


- Fixed LV2 join-claim recovery in `src/lv2_runtime.h`: if writing the joined thread's return value into guest memory fails, the target's `joinerId` claim is cleared in immediate completion, wake-on-exit, and joiner-release paths. This prevents a failed guest-memory write from permanently blocking later join/detach attempts. Successful joins still reclaim the target stack only after publishing the result. No build or tests are claimed.


- Corrected SPU MFC DMA tag accounting in `src/spu_interpreter.h`: command completion is now recorded independently of transfer success, preventing a failed GET/PUT from leaving a guest waiting forever on a tag; a separate failed-tag bitmask and accessor preserve fault visibility, and re-enqueuing a tag clears its previous failure state. This does not yet model hardware-accurate MFC error channels/interrupts or guarantee correct guest-visible error semantics. No build, tests, or game execution are claimed.


- Tightened SPU MFC DMA command handling in `src/spu_interpreter.h`: `EnqueueDma` now rejects opcodes other than the currently implemented GET and PUT instead of accepting commands that would later be reported as generic transfer faults. Added `TakeFailedDmaTags(mask)` to atomically retrieve and clear selected diagnostic failure bits. Completion remains separately tracked from transfer success. This is limited to the current DMA subset and is not a claim of complete MFC opcode or error-channel support. No build or tests are claimed.


- Enforced a 16 KiB maximum transfer size per MFC DMA command in `src/spu_interpreter.h`, through the shared `AlignedDma` validation used by direct GET/PUT and queued commands. Existing 16-byte size/address alignment and Local Store bounds checks remain in force. Larger transfers must be split into multiple commands. This is a transfer-boundary correction, not complete MFC/list-DMA support. No build or tests are claimed.


- Added an initial host-side List DMA enqueue API to `src/spu_interpreter.h`. `DmaListElement` describes each validated transfer, and `EnqueueDmaList` checks the whole list (GET/PUT opcode, 16 KiB per-element limit, 16-byte alignment, Local Store bounds, queue capacity) before atomically replacing the queue. A failed validation/allocation leaves the existing queue unchanged; accepted elements share the selected MFC tag. This is not yet guest-memory descriptor decoding or full hardware-accurate List DMA semantics. No build or tests are claimed.

- Corrected SPU MFC list-DMA tag completion in `src/spu_interpreter.h`: multiple list elements sharing one tag no longer mark that tag complete after the first element. Completion is published only after the last queued command with that tag has finished; per-element transfer failures remain separately recorded. This prevents premature guest-visible completion for multi-element list transfers. The list path remains a limited, non-stalling subset; no build, tests, or game boot are claimed.

- Expanded the partial PPU integer core in `src/ppu_interpreter.h` with `popcntb` (PowerPC population count per byte), producing eight independent byte counts from the source GPR. This is one additional decoded instruction and does not imply complete PPU/VMX coverage. No build, tests, or commercial-game boot are claimed.

- Expanded the PPU integer core with `popcntb` in `src/ppu_interpreter.h`, computing the population count independently for each of the eight bytes in a 64-bit GPR and placing each count in its corresponding byte. Added a portable, bounded dirty-register collection API to `src/rsx_method_state.h` and exposed it through `src/rsx_command_pipeline.h`, allowing a future renderer to enumerate changed RSX methods without allocation and acknowledge them individually. These are CPU instruction coverage and RSX state-consumption improvements; they do not implement VMX, RSX register semantics, rasterization, or a graphics backend. No build, tests, or game boot are claimed.

- Extended the PPU integer instruction subset in `src/ppu_interpreter.h` with `popcntw` (independent population counts for each 32-bit half of a GPR) and `popcntd` (population count across the full 64-bit GPR). Together with the previously added `popcntb`, this covers the three PPC64 population-count granularities in this decoder path. The RSX dirty-method enumeration API remains available through `CommandPipeline`; neither change supplies VMX execution, RSX method semantics, a renderer, or hardware timing. No build, tests, or commercial-game boot are claimed.

- Improved LV2 scheduler observability in `src/lv2_runtime.h`: `RunSummary` now distinguishes immediately runnable threads from sleeping/blocked threads, and separately counts threads yielded during the timeslice and threads terminated after an execution fault. This corrects the meaning of the runnable count (sleeping threads are no longer included) and exposes scheduler outcomes to diagnostics without changing the guest syscall ABI or claiming priority-preemptive/firmware-accurate scheduling. No build, tests, or game boot are claimed.

- Extended the RSX state handoff in `src/rsx_method_state.h` with bounded `CollectDirtyWrites()`, which copies each dirty method offset together with its current raw value into caller-owned storage; it reports the total pending count when the supplied capacity is smaller and leaves acknowledgement to the consumer. Exposed the snapshot through `CommandPipeline` in `src/rsx_command_pipeline.h`. This avoids a separate read call per dirty register and gives a renderer a more direct state-transfer interface, but it is not a semantic RSX register decoder or a renderer, and it does not claim thread-safe concurrent snapshots. No build, tests, or game rendering are claimed.

- Added transactional batch acknowledgement for RSX dirty methods in `src/rsx_method_state.h` and exposed it through `src/rsx_command_pipeline.h`. `ClearDirtyBatch()` validates the complete caller-provided method list before clearing any dirty bit, so an invalid or misaligned offset cannot leave a partially acknowledged batch. This completes a safer producer/consumer handoff primitive for the current raw method-state mirror; it does not add semantic RSX method decoding, GPU command execution, or thread synchronization. No build, tests, or rendering are claimed.

- Hardened `src/rsx_command_processor.h` so the method-packet parser explicitly rejects FIFO control packets (including jump/call/return-family headers marked by bit 31) with `UnsupportedPacketType`, rather than interpreting their payload as register writes. The same guard is applied at packet commit. This is defensive protocol handling only; jump/call/return execution remains unsupported. No build, tests, or rendering are claimed.

## Validation policy
A feature is considered implemented only when code exists; compiled only after a successful build; and tested only after a reproducible test has actually run. These statuses are tracked separately.

## License
GPL-3.0. See [LICENSE](LICENSE).


### RSX FIFO control-flow packet handling

The incremental FIFO method decoder now rejects headers with bit 31 set as `UnsupportedPacketType` before treating their payload as method writes. This explicitly prevents unsupported FIFO control-flow packets (including jump/call-style headers) from being committed to the method-register mirror. Control-flow execution is not implemented by this change; the decoder reports the unsupported packet and stops processing that submission.


### PPU record-form updates

The PPU interpreter now honors the instruction Rc bit for `cntlzw`, `cntlzd`, `extsb`, `extsh`, and `extsw`, updating CR0 from the resulting GPR value when Rc is set. This extends the record-form behavior for these implemented integer instructions; it does not imply complete PPU instruction coverage.


### PPU data-storage and instruction-fetch exception addresses

Refined exception entry in `src/ppu_interpreter.h` by adding an explicit saved-PC path. Data-storage faults raised while executing a memory instruction save that faulting instruction's address (the interpreter PC has already advanced); instruction-fetch faults pass the current PC directly, without subtracting four. This avoids conflating two different exception points and preserves the correct restart/fault location in SRR0 for these paths. This remains a partial exception model: privileged-state rules, full DSISR syndrome semantics, MMU/page faults, interrupt priorities, and exception-return instruction coverage are not complete. No build, tests, or PS3 game boot are claimed.

- Added `src/rsx_software_renderer.h`, a CPU framebuffer foundation with bounded allocation, RGBA color/depth buffers, clear, triangle rasterization, interpolated vertex color/depth, depth testing/writes, and alpha blending. Integrated explicit framebuffer/triangle access into `src/rsx_command_pipeline.h`. This is a usable software rasterizer component, but RSX FIFO methods are not yet decoded into vertex/shader/texture/draw state, and it is not a complete PS3 RSX implementation or a hardware graphics-API backend. No build, tests, performance validation, or game rendering are claimed.
- Improved SPU runtime scheduling in `src/spu_runtime.h`: an SPU that blocks on an empty inbound channel is parked instead of repeatedly consuming its instruction budget; an inbound channel write makes it eligible to run again. This is a basic blocked/runnable transition, not full mailbox-specific wakeup, event/interrupt delivery, MFC ordering, or hardware-accurate synchronization. No build, tests, or game boot are claimed.

- PPU exception/privilege refinement: `rfi` now checks MSR[PR] and raises a program exception at the faulting instruction when executed in problem state; privileged return restores MSR from SRR1 and PC from SRR0. This is still a narrow exception/privilege improvement, not complete PPU privilege architecture, exception priority/bit masking, MMU, or interrupt delivery. No build or tests were run.

- SPU scheduler correction in `src/spu_runtime.h`: channel-blocked SPUs remain in the scheduler's service set so queued MFC DMA commands continue to progress even while guest instruction execution is parked. When DMA work completes, the SPU is made eligible to retry its blocked channel operation on a later scheduler pass. DMA fault reporting now uses per-run deltas instead of repeatedly counting the lifetime cumulative fault total. This does not implement full SPU event/interrupt delivery, mailbox-specific wakeup, tag-stall semantics, or hardware timing. No build/tests/game execution are claimed.

- PPU privilege enforcement in `src/ppu_interpreter.h`: `mfmsr` and `mtmsr` now raise a program exception when executed in problem state. `mtspr` now distinguishes user-accessible XER/LR/CTR writes from supervisor-only DSISR/DAR/SRR0/SRR1 writes and raises the same exception for unauthorized access, preserving the faulting instruction address. This remains a partial PowerPC privilege model; complete MSR bit semantics, exception masking/return behavior, and the full privileged instruction set are still outstanding. No build, tests, or game boot were run/verified.


## Multi-platform packaging and ports

Initial packaging infrastructure has been added for desktop distribution:
- CMake now installs the `spx3` executable and configures CPack packages.
- Windows CI target: portable ZIP plus a Windows installer built with Inno Setup.
- Linux x86-64 CI target: portable TGZ and Debian DEB package.
- A dedicated workflow, `.github/workflows/platform-packages.yml`, configures, builds, runs the existing smoke tests, and uploads generated packages as workflow artifacts.

**Important status distinction:** these are packaging/build-pipeline changes, not proof that the packages already built or launched. Check the GitHub Actions run and inspect its artifacts before calling Windows/Linux distribution validated. The current Linux frontend is still a minimal command-line entry point; it is not yet a Linux GUI.

The separate port roadmap is documented in [docs/PLATFORM_PORTS.md](docs/PLATFORM_PORTS.md):
- AMD CPUs use the generic x86-64 target; there is no separate AMD operating-system port and no AVX/AVX2 requirement is intentionally added.
- ARM64 needs native toolchains and runtime validation.
- Xbox 360 needs a Xenon/libXenon target and platform-specific frontend/backend work.
- Android needs an Android NDK application and mobile UI/input integration.
- iOS needs an Apple/Xcode application target and signing on macOS.

No Xbox 360, ARM64, Android, or iOS binary is produced by this first packaging step. Game execution remains unproven.


## Windows x64 low-end PC target

The Windows x64 build now has an explicit generic CPU baseline and a low-memory Release profile:
- MSVC x64 uses the normal x64/SSE2 baseline; the build does not enable `/arch:AVX` or `/arch:AVX2`.
- GCC/Clang Windows x64 builds use `-march=x86-64 -mtune=generic`, avoiding AVX/AVX2 and host-specific instruction selection.
- `SPX3_LOW_MEMORY_DEFAULT=ON` is enabled in the Windows CI workflows. Release builds favor smaller code with `/O1` on MSVC and `-Os` on GCC/Clang.
- The Windows frontend already starts with the Economy memory profile; its conservative limits include a 256 MiB tracked budget, 4 MiB maximum ISO read, and a smaller cover cache.

Target audience: older Intel/AMD x86-64 PCs, including systems with 4 GiB RAM or less. This is a compatibility and resource-budget target, not a guarantee of playable PS3 performance on low-end hardware. The CI build still needs to complete successfully before the package is considered validated.


## Platform runtime foundation

The shared core now has a compile-time platform/CPU descriptor in `src/platform_target.h`, used by the memory budget defaults and CLI diagnostics. It identifies Windows, Linux, Android, iOS, macOS, and Xbox 360 build macros, plus x86/x64, ARM32/64, and PowerPC/Xenon architecture families. iOS detection uses Apple's `TargetConditionals.h`.

The Linux/console command-line frontend now exposes `--platform`, `--version`, and `--help`. The platform policy chooses a 192 MiB tracked-memory budget when a caller reports 4 GiB RAM or less, 256 MiB for Android/iOS, and 96 MiB for Xbox 360. These are software tracking budgets, not hard process-memory caps. The Windows GUI continues to select its Economy profile at startup.

Smoke-test assertions cover the no-AVX baseline declaration, architecture labels, and low-memory budget thresholds. They are added to CI but are not claimed as passing until the workflow reports success.

This is shared infrastructure, not yet a completed native Android/iOS/Xbox 360 port. Those still require platform-specific entrypoints, toolchains, graphics/input backends, and on-device validation.


### RSX framebuffer memory budget

The CPU RSX software renderer now defaults to a 32 MiB budget for its color and depth buffers combined (8 bytes per pixel). Framebuffer resize requests that exceed the configured budget are rejected before allocation, and a failed resize preserves the previously allocated framebuffer. A frontend may explicitly raise or lower the budget with `SetMemoryBudgetBytes`; lowering it below the currently allocated framebuffer is rejected. This bounds the renderer's framebuffer allocation but does not cap total emulator memory or implement automatic pressure-driven resizing. Smoke-test coverage has been added; no successful build or runtime rendering validation is claimed until CI completes.


### Adaptive PPU and RSX allocation protection

- The PPU standalone-memory path now exposes a bounded, transactional resize API. Requests above its current budget fail without replacing the existing memory buffer. The legacy mutable `memory()` accessor remains available for compatibility and can bypass this guard if callers resize the vector directly.
- The shared sparse guest address space can change its committed-page ceiling. Under memory pressure it limits future page commitment to 128 MiB, or the already-committed amount when that is higher; existing guest pages are not discarded. The normal configured ceiling is restored when pressure clears.
- The PPU interpreter forwards pressure transitions to its attached shared address space. Its standalone memory budget is reduced to 64 MiB during pressure, without forcibly discarding already allocated memory.
- The RSX software renderer drops its framebuffer only when the existing color/depth buffers exceed the 8 MiB emergency budget. The command pipeline exposes this pressure transition to its frontend.
- SPU host-fed inbound and outbound channel queues are now bounded to 1,024 words per channel and 4,096 words total in each direction. Full queues reject additional writes instead of growing without limit; consumers release capacity as words are read. The SPU's 256 KiB local store is fixed-size, and MFC DMA uses a fixed 16 KiB scratch buffer.
- Changing the RSX framebuffer budget while pressure is already active now validates against the effective 8 MiB emergency cap before accepting the new normal budget, preventing an oversized framebuffer from silently remaining above the active cap.

These are bounded allocation controls, not a global allocator or a guarantee against every possible host allocation failure. Smoke-test cases were added, but compilation and test execution remain unverified until GitHub Actions reports a run and result.
