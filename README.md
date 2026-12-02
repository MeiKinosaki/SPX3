# SPX3

Independent, experimental PlayStation 3 emulator project for Windows.

## Goals
- Windows 10/11 x64
- Portable distribution (no installer)
- Low-memory-aware design, targeting systems with 4 GB RAM where feasible
- No mandatory AVX/AVX2 requirement
- CMake-based build and GitHub Actions CI

> **Status:** early development scaffold. This repository does not yet emulate commercial PS3 games. CPU, SPU, RSX, firmware, system software, and game compatibility remain to be implemented and validated.

## Build
Requirements: CMake 3.20+ and a C++17 compiler.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

The initial executable is a project/status stub, not a functioning PS3 emulator.

## Planned subsystems
- Cell Broadband Engine: PPU and SPU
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
