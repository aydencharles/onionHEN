# libonion_elfldr

Single implementation of ptrace helpers (`pt_*`) and inject-path ELF loading
(`elfldr_load`, `elfldr_payload_args`, `elfldr_spawn`,
`elfldr_raise_privileges`). The integrated loader follows the current `kadorna1/elfldr` v0.28 source
revision (`3795e9ac65d684b57e9576e57ee89ea4c15b45fc`): it enables the required
debug flags before ptrace operations and uses the two-breakpoint startup
sequence (libkernel relocation, then the eboot entry immediately before
`main`). OnionHEN-specific ELF bounds validation, strict process-record
validation, ptrace stack isolation, register/FPU preservation, and its
single-window authid policy remain local hardening; the upstream generic
per-syscall authid flip is intentionally not used. The local `pt_breakat()`
implementation supplies the v0.28 two-breakpoint flow, validates the SIGTRAP
stop, removes the temporary INT3, and restores the executable page to RX.

## Authid policy

**Do not** flip ucred authid around every `ptrace` syscall.

Elevate **once** for the inject / attach window with:

```c
set_ucred_to_ptrace();  // → PTRACE_AUTHID 0x4800000000010003
```

That is Sony's SceTracer-style id. **`DEBUG_AUTHID` (`…0006`) is not accepted
for PT_*** — using it causes attach/`waitpid` failures (e.g. errno ECHILD).

Restore the previous authid after the inject window (see `inject_elf`).

## Consumers

| Target | Uses |
|--------|------|
| libNineS | `pt_*`, `elfldr_load`, `elfldr_payload_args` |
| bootstrapper | `elfldr_raise_privileges` |
| onion_elfldr_server | `elfldr_spawn`, `elfldr_read` |
| util | `pt_attach` / `pt_mmap` after `set_ucred_to_ptrace()` |
| daemon | links via NineS |

Headers: `<onion/pt.h>`, `<onion/elfldr.h>`. Compatibility shims remain under
`libNineS/include/{pt,elfldr}.h` and `bootstrapper/include/`.
