# SPR Direct Bridge (`spr-direct-bridge`)

Standalone, sandboxed IPv4 UDP helper for SPR Recomp's `net_transport = direct` backend.

## What it is

- **Process separation:** `spr-recomp` never opens an internet-facing UDP socket directly. It launches `net/direct/spr-direct-bridge` (`spr-direct-bridge.exe` on Windows) with `--spr-ipc` and communicates over private, non-inheritable stdin/stdout pipes using the binary framing in `runtime/platform/steam_bridge_proto.h` and `runtime/direct/direct_proto.h`.
- **Star topology:** Only the host opens a forwarded UDP port (default `28472`). Up to three friends connect only to the host; the host reassembles, validates, and relays LAN Play frames between admitted players. Friends never learn each other's IP addresses.
- **Protocol and crypto:** Specification in `PROTOCOL.md`. Uses `Noise_NKpsk0_25519_ChaChaPoly_BLAKE2b` with vendored Monocypher (`runtime/third_party/monocypher/`) and per-invitation pinned host key + pre-shared secret (`direct_invite.h`).
- **Structure:**
  - `direct_core.c`, `direct_noise.c`: pure single-threaded protocol and cryptography state machine (`direct_core.h`), no OS I/O.
  - `direct_main.c`, `direct_route.h`: pipe framing, inherited-fd cleanup on Linux, single IPv4 UDP socket with host `IP_PKTINFO` reply routing (`WSARecvMsg`/`WSASendMsg` on Windows, `recvmsg`/`sendmsg` on Linux), event-driven loop (`WSAEventSelect` + bounded pipe threads on Windows, non-blocking `poll()` on Linux), sleep-counting monotonic clock (`CLOCK_BOOTTIME` on Linux, QPC + `GetTickCount64` sleep-gap tracking on Windows), OS CSPRNG (`BCryptGenRandom` / `getrandom`), bounded queues that drop `RECV_MSG` before state frames, 5 s blocked-pipe exit, and 10 s transient socket-error tolerance.
  - `direct_sandbox_win.c`, `direct_sandbox_linux.c`: OS confinement applied after the socket opens and before the first packet is read; mandatory failure returns `SPRD_ERR_SANDBOX` (`40`) and closes the socket immediately.

## How it is built

`tools/build_game.py` builds `net/direct/spr-direct-bridge(.exe)` alongside every normal Windows and Linux game build (skipped on macOS), and `installer/raiders.py` delivers it into `<install>/net/direct/` with its SHA-256 recorded in `spr-install.json`.

To build only the helper without any game data:

```powershell
.venv\Scripts\python.exe tools\build_game.py --direct-bridge-only --out build\direct-bridge
```

Compile and link flags are isolated from the main game:
- All files: `-std=c11 -O2 -Wall -fstack-protector-strong -D_FORTIFY_SOURCE=2`; our files in `runtime/direct/*.c` add `-Wextra -fsanitize=bounds -fsanitize-trap=bounds`.
- Windows: static link (`-static`, console subsystem, `-lws2_32 -lbcrypt -ladvapi32`), ASLR (`--dynamicbase --high-entropy-va`), and DEP (`--nxcompat`).
- Linux: PIE (`-fPIE -pie`), full RELRO (`-Wl,-z,relro,-z,now`), and non-executable stack (`-Wl,-z,noexecstack`).

## Sandbox

Applied once in `DirectIo.open` right after the single UDP socket is opened:
- **Windows:** Crash dialog and WER snapshot suppression at startup; mandatory single-process Job Object (`ActiveProcessLimit = 1`, `KILL_ON_JOB_CLOSE`, UI restrictions); `SetProcessMitigationPolicy` (no dynamic code, no extension points, no child processes where supported, strict handle checks, image load restrictions, Microsoft-signed images only); then Low integrity (`S-1-16-4096`) on the process token.
- **Linux:** Closes all inherited descriptors above the private pipe copies and `/dev/null` (`close_range` with loop fallback); `PR_SET_DUMPABLE = 0`; `RLIMIT_CORE = 0`; mandatory `PR_SET_NO_NEW_PRIVS = 1`; and a mandatory seccomp-BPF denylist (`SECCOMP_FILTER_FLAG_TSYNC`, `SECCOMP_RET_KILL_PROCESS`, explicit x86-64 and aarch64 syscall numbers) blocking foreign architectures, x32 ABI, `execve*`, `fork`/`vfork`/`clone*`, `ptrace`/`process_vm_*`, `kill`/`tkill`/`rt_sigqueueinfo`/`rt_tgsigqueueinfo`/`pidfd_*` (`tgkill` allowed only for own PID), `open*`/`memfd_create`/`memfd_secret`/filesystem/xattr/chmod/chown/truncate/utime calls, `setrlimit`/`prlimit64` on other PIDs, `PROT_EXEC` on `mmap`/`mprotect`/`pkey_mprotect`, `socket`/`connect`/new sockets, `bpf`, `keyctl`, `mount*`, `io_uring*`, and privilege changes, with `ENOSYS` for unknown syscalls `>= 424`.

## Threat model

Anyone with a squad invitation can use up all three requests, so send it only to your squad and make a new one if needed.

- **Protected:** Unauthenticated strangers and port scanners receive no response; invitations are single-use unless the host makes one for the whole squad (at most three arrivals, each of them confirmed by the host whatever the setting says), 10-minute bounded (including across sleep), and pin the host's X25519 key; host confirmation with a matching 6-digit code stops a leaked invitation from reaching the game; the internet-facing parser is isolated from the game process and confined by the OS sandbox.
- **Not solved here:**
  - **Windows file reads:** On Windows, Low integrity restricts writing to normal user locations and starting child processes, **not reading** — a taken-over helper on Windows can still read the user's files.
  - Direct UDP exposes IP addresses (friends see the host's IP, the host sees every friend's IP), which allows later connection disruption; CGNAT prevents hosting over IPv4; and the game's own LAN packet reader is unsandboxed recompiled code, so admission of trusted players is the primary boundary.

## Testing

All tests stay on `127.0.0.1` (loopback invitations are allowed only when compiled with `-DDIRECT_TEST`; production builds reject them):

```powershell
.venv\Scripts\python.exe tests\direct_net_test.py --cc C:\msys64\ucrt64\bin\clang.exe
.venv\Scripts\python.exe tests\direct_net_test.py --cc C:\msys64\ucrt64\bin\clang.exe --stub
```
