# PS3 game format support

This document separates file recognition from actual loading and installation.

| Format | Current implementation | Remaining work |
|---|---|---|
| ELF | Plain big-endian PPC64 executable loading through the PPU loader; synthetic ELF boot path has CI coverage. | Broader relocation/import handling, firmware/LV2 services, SPU/RSX, and real homebrew compatibility. |
| SELF | Unencrypted debug/fSELF reconstruction for supported uncompressed segments. | Retail authentication, metadata processing, platform-key handling, decryption, compression variants, and end-to-end tests. |
| ISO | ISO9660 and UDF directory/file reads; attempts to locate PS3_GAME metadata and EBOOT. | Broader disc layouts, encrypted EBOOT handling, and commercial-game boot. |
| Extracted folder | Existing PS3_GAME/USRDIR loader path; format path recognition is explicit. | More layouts, installed-game metadata, updates/DLC overlays, and complete encrypted executable support. |
| PKG / PSN | New bounded PKG fixed-header and content-ID inspection. | Metadata table parsing, signature/authentication, retail decryption, file extraction, installation database, licenses, and boot integration. |
| Game updates | PKG containers are recognized; update-vs-base-game classification is not guessed from extension alone. | Parse package metadata/category/version, validate title matching, install transactionally, and mount update overlays. |
| CHD | Extension recognition only. | PS3-relevant CHD decoding and integration are not implemented. |

## Important boundaries

- A recognized extension or valid container header does not mean the payload is decrypted, installable, or bootable.
- Retail SELF and PKG processing requires correct authentication and cryptographic handling. The loader must fail closed rather than interpret ciphertext as ELF code.
- ISO9660/UDF file extraction does not imply that a commercial EBOOT.BIN can be executed.
- PSN titles and game updates are distributed in PKG containers; their exact role must come from authenticated package metadata, not filename guessing.
- Current CI tests use synthetic fixtures. They do not establish compatibility with retail discs, PSN packages, or commercial games.
