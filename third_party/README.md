# Third-party dependencies

External code is kept outside `source/`. The repository pins the payload
projects as recursive Git submodules so every build uses an explicit revision.

| Path | Form | Role in OnionHEN |
|------|------|------------------|
| [`7zip_sdk/`](7zip_sdk/) | Vendored source | LZMA support used by the unpacker |
| [`cjson/`](cjson/) | Vendored source | JSON parsing and serialization |
| [`cheat_support/`](cheat_support/) | Vendored source | AES, base64, miniz and SHA-256 used by cheat parsers |
| [`keystone/`](keystone/) | Headers + prebuilt archive | ShnExt assembly support |
| [`kstuff-ng/`](kstuff-ng/) | Pinned Git submodule | Companion kernel payload, built as `kstuff.elf` |
| [`elfldr/`](elfldr/) | Pinned Git submodule | External first-hop loader, built as `elfldr-ps5.elf` |

## Pinned payload sources

- [`kadorna1/kstuff-ng`](https://github.com/kadorna1/kstuff-ng) is pinned to
  `d6d5e5124c3ac702b12861f5da4ebaaa38303787`. This intentionally uses your
  fork's startup diagnostics and FPKG behavior rather than silently replacing
  them with another owner's branch.
- [`kadorna1/elfldr`](https://github.com/kadorna1/elfldr) is pinned to
  `569a642092ede64a5fc15f5f859d810bc20fe6e3` (v0.28 source). Its own nested
  source dependencies are initialized recursively.

The two companion ELFs are copied into `build/bin/` and published alongside
`OnionHEN.elf`. Kstuff is not embedded into OnionHEN and is not auto-started:
load `kstuff.elf` before launching OnionHEN. The built `elfldr-ps5.elf`
provides the external first-hop listener on port 9021.

## OnionHEN's private runtime loader

OnionHEN continues to build `onion_elfldr.elf` from
`source/libonion_elfldr/` and `source/onion_elfldr_server/`. It listens on
127.0.0.1:9020 after the initial external 9021 loader has started it. Its local
ptrace stack isolation, register/FPU preservation, authid policy, and strict
ELF bounds checks are retained; the spawn sequence is updated to the v0.28
two-breakpoint flow.

Initialize all pinned sources with:

```bash
./scripts/sync_dependencies.sh
```

The standard build script performs this sync automatically. Generated payload
ELFs are build outputs, not checked-in blobs.
