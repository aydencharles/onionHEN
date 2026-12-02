# Third-party dependencies

External code is kept outside `source/`. The repository pins the payload
projects as recursive Git submodules so every build uses an explicit revision.

| Path | Form | Role in OnionHEN |
|------|------|------------------|
| [`7zip_sdk/`](7zip_sdk/) | Vendored source | LZMA support used by the unpacker |
| [`cjson/`](cjson/) | Vendored source | JSON parsing and serialization |
| [`cheat_support/`](cheat_support/) | Vendored source | AES, base64, miniz and SHA-256 used by cheat parsers |
| [`keystone/`](keystone/) | Headers + prebuilt archive | ShnExt assembly support |
| [`kstuff-ng/`](kstuff-ng/) | Pinned Git submodule | Kernel payload embedded in OnionHEN; standalone `kstuff.elf` is also staged |
| [`elfldr/`](elfldr/) | Pinned Git submodule | External first-hop loader, built as `elfldr-ps5.elf` |

## Pinned payload sources

- [`kadorna1/kstuff-ng`](https://github.com/kadorna1/kstuff-ng) is pinned to
  `0e7e989d87201d4dfaef0053fe68f647533f9859` (the 1.0.1 line / source version
  1.01). This revision includes the updated FPKG profile layout and firmware
  profiles for retail, testkit, and devkit through firmware 14.23, plus the
  latest SELF mapping and suspend security-flag fixes. It also adapts FPKG
  suspend security-flag access to the PS5 SDK v0.45 `kernel_copyin/out` API.
  This pin also narrows the kdata-anchor correction to the firmware 2.50 table,
  where it is required.
- [`kadorna1/elfldr`](https://github.com/kadorna1/elfldr) is pinned to
  `3795e9ac65d684b57e9576e57ee89ea4c15b45fc` (v0.28 source). Its own nested
  source dependencies are initialized recursively.

The kstuff-ng build still produces `kstuff.elf`. Its Makefile now adds the
PS5 Pacbrew homebrew include and library paths so `sqlite3.h` and `libsqlite3`
resolve from the target SDK package rather than depending on host headers.
The updated FPKG sources and checked-in embed metadata are compiled directly;
the removed local `tools/` generator is not a build prerequisite. Its recursive
BearSSL and isa-l_crypto submodule revisions are unchanged.

The companion `elfldr-ps5.elf` and standalone `kstuff.elf` are copied into
`build/bin/` and published for diagnostics/fallback use. The same `kstuff.elf`
is embedded into the bootstrapper through `daemon.c` and auto-loaded at startup
through the already-running external :9021 loader. The external `elfldr-ps5.elf`
is still required as the first hop; it cannot be self-started by the payload it
must load.

## OnionHEN's private runtime loader

OnionHEN continues to build `onion_elfldr.elf` from
`source/libonion_elfldr/` and `source/onion_elfldr_server/`. It listens on
127.0.0.1:9020 after the initial external 9021 loader has started it. Its local
ptrace stack isolation, register/FPU preservation, authid policy, and strict
ELF bounds checks are retained. The integrated implementation follows the
current `kadorna1/elfldr` v0.28 revision
(`569a642092ede64a5fc15f5f859d810bc20fe6e3`), including debug-mode flag setup
before ptrace operations and the two-breakpoint spawn flow.

Initialize all pinned sources with:

```bash
./scripts/sync_dependencies.sh
```

The standard build script performs this sync automatically. Generated payload
ELFs are build outputs, not checked-in blobs.
