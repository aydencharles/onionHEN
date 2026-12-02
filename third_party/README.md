# Third-party dependencies

Everything in this directory is maintained outside OnionHEN. Keeping external
code here makes `source/` exclusively first-party code.

| Path | Form | Role in OnionHEN |
|------|------|------------------|
| [`7zip_sdk/`](7zip_sdk/) | Vendored source | LZMA support used by the unpacker |
| [`cjson/`](cjson/) | Vendored source | JSON parsing and serialization |
| [`cheat_support/`](cheat_support/) | Vendored source | AES, base64, miniz and SHA-256 used by cheat parsers |
| [`keystone/`](keystone/) | Headers + prebuilt archive | ShnExt assembly support |
| [`sha1/`](sha1/) | Vendored source | SHA-1 implementation used by ShellUI patch hashing |

Third-party file names retain their upstream spelling even when it differs
from the project's snake_case convention. This keeps upstream updates easy to
review.

This repository has no git submodules. `scripts/sync_dependencies.sh` no
longer downloads a payload blob. Generated blobs do not belong in `source/`.

## Prebuilt `keystone/` archive provenance

[`keystone/lib/libkeystone.a`](keystone/lib/libkeystone.a) is a static X86-only
Keystone `0.9.2` archive prebuilt for `x86_64-sie-ps5` so normal builds do not
need to cross-compile LLVM/Keystone every time.

- **Upstream version**: `0.9.2` (`KS_API_MAJOR=0`, `KS_API_MINOR=9`, `KS_VERSION_EXTRA=2` in [`keystone.h`](keystone/include/keystone/keystone.h))
- **Recorded toolchain / ABI**: `Ubuntu clang version 18.1.8`, target `x86_64-sie-ps5` (`FreeBSD` errno + LLVM `std::__1` libc++ ABI)
- **Archive configuration**: static X86-only build (`BUILD_SHARED_LIBS=OFF`, `BUILD_LIBS_ONLY=ON`, `LLVM_TARGETS_TO_BUILD=X86`)
- **Size**: `4279628` bytes
- **SHA-256**: `cae97fd163a6c966c2871563dbdf56889c8a99678da5cf285b0ddfa98897f22e`

If you upgrade the PS5 Payload SDK or host LLVM major version (libc++ ABI),
rebuild the static archive with `scripts/build_keystone_ps5.sh`.

## Runtime-only external dependency

[ps5-payload-dev/elfldr](https://github.com/ps5-payload-dev/elfldr) on port 9021
is supplied by the runtime environment for the initial bootstrap. kstuff is
also supplied by the user and is not checked out here.
