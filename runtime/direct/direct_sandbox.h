// Internal sandbox interface for spr-direct-bridge (direct_sandbox_win.c / direct_sandbox_linux.c).
// Applied once after the single UDP socket is opened and before the first packet is read.
#pragma once
#include <stdint.h>

enum {
    DIRECT_SANDBOX_WIN = 1,
    DIRECT_SANDBOX_LINUX = 2
};

// Windows sandbox step bits (DirectSandboxInfo.wanted / applied).
enum {
    DIRECT_SB_WIN_JOB            = 1u << 0,   // job object: ActiveProcessLimit=1, kill on close (mandatory)
    DIRECT_SB_WIN_JOB_UI         = 1u << 1,   // job object UI restrictions
    DIRECT_SB_WIN_NO_DYN_CODE    = 1u << 2,   // ProcessDynamicCodePolicy (mandatory)
    DIRECT_SB_WIN_NO_EXT_PTS     = 1u << 3,   // ProcessExtensionPointDisablePolicy
    DIRECT_SB_WIN_NO_CHILD       = 1u << 4,   // ProcessChildProcessPolicy
    DIRECT_SB_WIN_STRICT_HANDLES = 1u << 5,   // ProcessStrictHandleCheckPolicy
    DIRECT_SB_WIN_MS_SIGNED      = 1u << 6,   // ProcessSignaturePolicy (MicrosoftSignedOnly)
    DIRECT_SB_WIN_IMAGE_LOAD     = 1u << 7,   // ProcessImageLoadPolicy (NoRemote, NoLowLabel, PreferSystem32)
    DIRECT_SB_WIN_LOW_IL         = 1u << 8    // process token lowered to Low integrity (S-1-16-4096, mandatory)
};

// Linux sandbox step bits (DirectSandboxInfo.wanted / applied).
enum {
    DIRECT_SB_LIN_NO_NEW_PRIVS   = 1u << 0,   // PR_SET_NO_NEW_PRIVS (mandatory)
    DIRECT_SB_LIN_NO_DUMP        = 1u << 1,   // PR_SET_DUMPABLE = 0
    DIRECT_SB_LIN_CORE_ZERO      = 1u << 2,   // RLIMIT_CORE = 0
    DIRECT_SB_LIN_SECCOMP        = 1u << 3,   // seccomp-bpf denylist active (mandatory)
    DIRECT_SB_LIN_SECCOMP_TSYNC  = 1u << 4,   // SECCOMP_FILTER_FLAG_TSYNC succeeded
    DIRECT_SB_LIN_SECCOMP_KILL   = 1u << 5    // SECCOMP_RET_KILL_PROCESS used
};

typedef struct {
    uint32_t platform;
    uint32_t wanted;
    uint32_t applied;
} DirectSandboxInfo;

// Disables crash dialogs, error reporting snapshots, and core dumps before any secret exists.
void direct_sandbox_early(void);

// Applies the OS sandbox after the UDP socket is open. Returns 1 when all mandatory steps succeeded, 0 otherwise.
int direct_sandbox_apply(DirectSandboxInfo *info);

#ifdef DIRECT_TEST
// Hidden test-only frame types (outside sprd_body_ok, so production builds reject them as malformed frames).
enum {
    SPRD_TEST_SANDBOX_REQ = 0x2Fu,   // u32 op, u32 path_len (<= 512), char path[path_len]
    SPRD_TEST_SANDBOX_REP = 0xAFu    // u32 platform, u32 wanted, u32 applied, u32 op, u32 blocked, u32 err
};

enum {
    // Common
    DIRECT_SB_OP_QUERY           = 0,    // report sandbox status without attempting a forbidden action
    DIRECT_SB_OP_WRITE_FILE      = 1,    // try to create/write path
    DIRECT_SB_OP_OPEN_FILE       = 2,    // try to open path for reading
    DIRECT_SB_OP_SPAWN_PROC      = 3,    // Windows: CreateProcessW; Linux: execve
    DIRECT_SB_OP_EXTRA           = 4,    // Windows: RWX VirtualAlloc; Linux: socket(AF_INET, SOCK_DGRAM, 0)
    // Windows kernel-state and behavioral mitigation probes
    DIRECT_SB_OP_WIN_VERIFY      = 10,   // err_code = bitmask of mitigations actually active in the kernel
    DIRECT_SB_OP_WIN_BAD_HANDLE  = 11,   // SetEvent(invalid) -> terminates if STRICT_HANDLES active
    DIRECT_SB_OP_WIN_LOAD_DLL    = 12,   // LoadLibraryW(unsigned path) -> blocked if MS_SIGNED active
    DIRECT_SB_OP_WIN_JOB_LOCK    = 13,   // SetInformationJobObject(g_job, ...) -> ERROR_ACCESS_DENIED; handle non-inheritable
    // Linux per-group seccomp and kernel-state probes
    DIRECT_SB_OP_LIN_VERIFY      = 20,   // err_code = bitmask of kernel state (core==0, tgkill self, prlimit self, rw mmap)
    DIRECT_SB_OP_LIN_FORK        = 21,   // fork / clone
    DIRECT_SB_OP_LIN_CLONE3      = 22,   // clone3 (435)
    DIRECT_SB_OP_LIN_EXECVEAT    = 23,   // execveat
    DIRECT_SB_OP_LIN_OPENAT2     = 24,   // openat2 (437)
    DIRECT_SB_OP_LIN_MEMFD       = 25,   // memfd_create
    DIRECT_SB_OP_LIN_MEMFD_SEC   = 26,   // memfd_secret (447)
    DIRECT_SB_OP_LIN_UNLINK      = 27,   // unlinkat
    DIRECT_SB_OP_LIN_CHMOD_PATH  = 28,   // fchmodat2 (452)
    DIRECT_SB_OP_LIN_CHMOD_FD    = 29,   // fchmod
    DIRECT_SB_OP_LIN_CHOWN_FD    = 30,   // fchown
    DIRECT_SB_OP_LIN_TRUNCATE    = 31,   // ftruncate
    DIRECT_SB_OP_LIN_UTIME       = 32,   // utimensat
    DIRECT_SB_OP_LIN_XATTR       = 33,   // setxattr
    DIRECT_SB_OP_LIN_PTRACE      = 34,   // ptrace
    DIRECT_SB_OP_LIN_VM_WRITE    = 35,   // process_vm_writev
    DIRECT_SB_OP_LIN_KILL        = 36,   // kill(other_pid)
    DIRECT_SB_OP_LIN_TKILL       = 37,   // tkill(other_tid)
    DIRECT_SB_OP_LIN_TGKILL_OTH  = 38,   // tgkill(other_pid, ...)
    DIRECT_SB_OP_LIN_SIGQ        = 39,   // rt_sigqueueinfo
    DIRECT_SB_OP_LIN_PIDFD       = 40,   // pidfd_open (434)
    DIRECT_SB_OP_LIN_SETRLIMIT   = 41,   // setrlimit
    DIRECT_SB_OP_LIN_PRLIMIT_OTH = 42,   // prlimit64(other_pid, ...)
    DIRECT_SB_OP_LIN_MMAP_EXEC   = 43,   // mmap(..., PROT_EXEC)
    DIRECT_SB_OP_LIN_MPROT_EXEC  = 44,   // mprotect(..., PROT_EXEC)
    DIRECT_SB_OP_LIN_PKEY_EXEC   = 45,   // pkey_mprotect(..., PROT_EXEC)
    DIRECT_SB_OP_LIN_CONNECT     = 46,   // connect
    DIRECT_SB_OP_LIN_BPF         = 47,   // bpf
    DIRECT_SB_OP_LIN_IO_URING    = 48,   // io_uring_setup (425)
    DIRECT_SB_OP_LIN_MOUNT       = 49,   // mount_setattr (442)
    DIRECT_SB_OP_LIN_KEYCTL      = 50,   // keyctl
    DIRECT_SB_OP_LIN_HIGH_ENOSYS = 51,   // unknown syscall >= 424 (e.g. 467) -> must return ENOSYS, not SIGSYS
    DIRECT_SB_OP_LIN_ARCH_IA32   = 52,   // x86_64: int 0x80 (32-bit compat) -> must be killed by arch check
    DIRECT_SB_OP_LIN_ARCH_X32    = 53,   // x86_64: x32 syscall (0x40000000 | getpid) -> must be killed
    DIRECT_SB_OP_LIN_PRLIMIT_SET = 54,   // prlimit64(0, ..., &new, NULL) -> must be killed
    DIRECT_SB_OP_LIN_INOTIFY     = 55,   // inotify_init1 -> must be killed
    DIRECT_SB_OP_LIN_FANOTIFY    = 56,   // fanotify_init -> must be killed
    DIRECT_SB_OP_LIN_PRCTL       = 57    // prctl -> must be killed
};

// Runs a sandbox probe inside the live process. Sets *blocked (1 = denied, 0 = allowed) and *err_code.
// On Linux, seccomp kills the process with SIGSYS before returning for blocked syscalls.
void direct_sandbox_probe(uint32_t op, const char *path, uint32_t *blocked, uint32_t *err_code);
#endif
