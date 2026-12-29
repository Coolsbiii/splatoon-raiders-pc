// Linux sandbox for spr-direct-bridge: PR_SET_DUMPABLE=0, RLIMIT_CORE=0, mandatory PR_SET_NO_NEW_PRIVS,
// and mandatory seccomp-bpf denylist (TSYNC, KILL_PROCESS) with explicit x86-64 and aarch64 syscall numbers
// so the filter does not depend on the build machine's kernel headers.
#ifdef __linux__
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#include "direct_sandbox.h"

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifndef SECCOMP_SET_MODE_FILTER
#define SECCOMP_SET_MODE_FILTER 1
#endif
#ifndef SECCOMP_FILTER_FLAG_TSYNC
#define SECCOMP_FILTER_FLAG_TSYNC (1UL << 0)
#endif
#ifndef SECCOMP_RET_KILL_PROCESS
#define SECCOMP_RET_KILL_PROCESS 0x80000000U
#endif
#ifndef SECCOMP_RET_ERRNO
#define SECCOMP_RET_ERRNO 0x00050000U
#endif

// Explicit syscall numbers from Linux uapi (x86_64/asm/unistd_64.h and asm-generic/unistd.h for aarch64).
// Syscall numbers >= 424 are shared across both architectures since Linux 5.1.
enum {
    DNR_PIDFD_SEND_SIGNAL = 424,
    DNR_IO_URING_SETUP    = 425,
    DNR_IO_URING_ENTER    = 426,
    DNR_IO_URING_REGISTER = 427,
    DNR_OPEN_TREE         = 428,
    DNR_MOVE_MOUNT        = 429,
    DNR_FSOPEN            = 430,
    DNR_FSCONFIG          = 431,
    DNR_FSMOUNT           = 432,
    DNR_FSPICK            = 433,
    DNR_PIDFD_OPEN        = 434,
    DNR_CLONE3            = 435,
    DNR_OPENAT2           = 437,
    DNR_PIDFD_GETFD       = 438,
    DNR_MOUNT_SETATTR     = 442,
    DNR_MEMFD_SECRET      = 447,
    DNR_FCHMODAT2         = 452,
    DNR_HIGH_CUTOFF       = 424
};

#if defined(__x86_64__)
#define DIRECT_AUDIT_ARCH AUDIT_ARCH_X86_64
#define DIRECT_X32_BIT    0x40000000U
enum {
    DNR_TGKILL        = 234,
    DNR_SETRLIMIT     = 160,
    DNR_PRLIMIT64     = 302,
    DNR_MMAP          = 9,
    DNR_MPROTECT      = 10,
    DNR_PKEY_MPROTECT = 329,
    DNR_SECCOMP       = 317,
    DNR_PRCTL         = 157,
    DNR_INOTIFY_INIT1 = 294,
    DNR_FANOTIFY_INIT = 300
};
static const uint32_t k_deny_syscalls[] = {
    // Execution and process creation
    59,  /* execve */            322, /* execveat */
    57,  /* fork */              58,  /* vfork */
    56,  /* clone */             DNR_CLONE3,
    // Debugging, process memory, tracing
    101, /* ptrace */            310, /* process_vm_readv */   311, /* process_vm_writev */
    312, /* kcmp */              323, /* userfaultfd */        298, /* perf_event_open */
    // Signaling other processes (tgkill is checked conditionally below)
    62,  /* kill */              200, /* tkill */
    129, /* rt_sigqueueinfo */   297, /* rt_tgsigqueueinfo */
    DNR_PIDFD_SEND_SIGNAL,       DNR_PIDFD_OPEN,               DNR_PIDFD_GETFD,
    // Opening files, memfds
    2,   /* open */              257, /* openat */             DNR_OPENAT2,
    85,  /* creat */             304, /* open_by_handle_at */  303, /* name_to_handle_at */
    319, /* memfd_create */      DNR_MEMFD_SECRET,
    // Filesystem mutations (unlink/rename/link/mkdir/mknod/chdir/chroot)
    87,  /* unlink */            263, /* unlinkat */
    82,  /* rename */            264, /* renameat */           316, /* renameat2 */
    86,  /* link */              265, /* linkat */
    88,  /* symlink */           266, /* symlinkat */
    83,  /* mkdir */             258, /* mkdirat */            84,  /* rmdir */
    133, /* mknod */             259, /* mknodat */
    80,  /* chdir */             81,  /* fchdir */             161, /* chroot */
    155, /* pivot_root */
    // chmod, chown, truncate, utime families (by path and by fd)
    90,  /* chmod */             91,  /* fchmod */             268, /* fchmodat */
    DNR_FCHMODAT2,
    92,  /* chown */             93,  /* fchown */             94,  /* lchown */
    260, /* fchownat */
    76,  /* truncate */          77,  /* ftruncate */
    132, /* utime */             235, /* utimes */             261, /* futimesat */
    280, /* utimensat */
    // Extended attributes (all 12)
    188, /* setxattr */          189, /* lsetxattr */          190, /* fsetxattr */
    191, /* getxattr */          192, /* lgetxattr */          193, /* fgetxattr */
    194, /* listxattr */         195, /* llistxattr */         196, /* flistxattr */
    197, /* removexattr */       198, /* lremovexattr */       199, /* fremovexattr */
    // Resource limits (prlimit64 checked conditionally below)
    DNR_SETRLIMIT,
    // Filesystem watchers and process control (the helper is single-threaded and needs none after sandbox apply)
    253, /* inotify_init */      DNR_INOTIFY_INIT1,            254, /* inotify_add_watch */
    255, /* inotify_rm_watch */  DNR_FANOTIFY_INIT,            301, /* fanotify_mark */
    DNR_PRCTL,
    // New sockets and connecting sockets
    41,  /* socket */            53,  /* socketpair */         49,  /* bind */
    50,  /* listen */            43,  /* accept */             288, /* accept4 */
    42,  /* connect */
    // Kernel interfaces, mounts, namespaces, io_uring, IPC, privileges
    321, /* bpf */               250, /* keyctl */             248, /* add_key */
    249, /* request_key */
    165, /* mount */             166, /* umount2 */
    DNR_OPEN_TREE,               DNR_MOVE_MOUNT,               DNR_FSOPEN,
    DNR_FSCONFIG,                DNR_FSMOUNT,                  DNR_FSPICK,
    DNR_MOUNT_SETATTR,
    272, /* unshare */           308, /* setns */
    167, /* swapon */            168, /* swapoff */            169, /* reboot */
    246, /* kexec_load */        320, /* kexec_file_load */
    175, /* init_module */       313, /* finit_module */       176, /* delete_module */
    103, /* syslog */            163, /* acct */               179, /* quotactl */
    DNR_IO_URING_SETUP,          DNR_IO_URING_ENTER,           DNR_IO_URING_REGISTER,
    29,  /* shmget */            30,  /* shmat */              68,  /* msgget */
    64,  /* semget */            240, /* mq_open */
    105, /* setuid */            106, /* setgid */             113, /* setreuid */
    114, /* setregid */          117, /* setresuid */          119, /* setresgid */
    122, /* setfsuid */          123, /* setfsgid */           126, /* capset */
};
#elif defined(__aarch64__)
#define DIRECT_AUDIT_ARCH AUDIT_ARCH_AARCH64
enum {
    DNR_TGKILL        = 131,
    DNR_SETRLIMIT     = 164,
    DNR_PRLIMIT64     = 261,
    DNR_MMAP          = 222,
    DNR_MPROTECT      = 226,
    DNR_PKEY_MPROTECT = 288,
    DNR_SECCOMP       = 277,
    DNR_PRCTL         = 167,
    DNR_INOTIFY_INIT1 = 26,
    DNR_FANOTIFY_INIT = 262
};
static const uint32_t k_deny_syscalls[] = {
    // Execution and process creation
    221, /* execve */            281, /* execveat */
    220, /* clone */             DNR_CLONE3,
    // Debugging, process memory, tracing
    117, /* ptrace */            270, /* process_vm_readv */   271, /* process_vm_writev */
    272, /* kcmp */              282, /* userfaultfd */        241, /* perf_event_open */
    // Signaling other processes (tgkill is checked conditionally below)
    129, /* kill */              130, /* tkill */
    138, /* rt_sigqueueinfo */   240, /* rt_tgsigqueueinfo */
    DNR_PIDFD_SEND_SIGNAL,       DNR_PIDFD_OPEN,               DNR_PIDFD_GETFD,
    // Opening files, memfds
    56,  /* openat */            DNR_OPENAT2,
    265, /* open_by_handle_at */ 264, /* name_to_handle_at */
    279, /* memfd_create */      DNR_MEMFD_SECRET,
    // Filesystem mutations
    35,  /* unlinkat */          38,  /* renameat */           276, /* renameat2 */
    37,  /* linkat */            36,  /* symlinkat */
    34,  /* mkdirat */           33,  /* mknodat */
    49,  /* chdir */             50,  /* fchdir */             51,  /* chroot */
    41,  /* pivot_root */
    // chmod, chown, truncate, utime families (by path and by fd)
    52,  /* fchmod */            53,  /* fchmodat */           DNR_FCHMODAT2,
    55,  /* fchown */            54,  /* fchownat */
    45,  /* truncate */          46,  /* ftruncate */
    88,  /* utimensat */
    // Extended attributes (all 12)
    5,   /* setxattr */          6,   /* lsetxattr */          7,   /* fsetxattr */
    8,   /* getxattr */          9,   /* lgetxattr */          10,  /* fgetxattr */
    11,  /* listxattr */         12,  /* llistxattr */         13,  /* flistxattr */
    14,  /* removexattr */       15,  /* lremovexattr */       16,  /* fremovexattr */
    // Resource limits (prlimit64 checked conditionally below)
    DNR_SETRLIMIT,
    // Filesystem watchers and process control (the helper is single-threaded and needs none after sandbox apply)
    DNR_INOTIFY_INIT1,           27,  /* inotify_add_watch */  28,  /* inotify_rm_watch */
    DNR_FANOTIFY_INIT,           263, /* fanotify_mark */      DNR_PRCTL,
    // New sockets and connecting sockets
    198, /* socket */            199, /* socketpair */         200, /* bind */
    201, /* listen */            202, /* accept */             242, /* accept4 */
    203, /* connect */
    // Kernel interfaces, mounts, namespaces, io_uring, IPC, privileges
    280, /* bpf */               219, /* keyctl */             217, /* add_key */
    218, /* request_key */
    40,  /* mount */             39,  /* umount2 */
    DNR_OPEN_TREE,               DNR_MOVE_MOUNT,               DNR_FSOPEN,
    DNR_FSCONFIG,                DNR_FSMOUNT,                  DNR_FSPICK,
    DNR_MOUNT_SETATTR,
    97,  /* unshare */           268, /* setns */
    224, /* swapon */            225, /* swapoff */            142, /* reboot */
    104, /* kexec_load */        294, /* kexec_file_load */
    105, /* init_module */       273, /* finit_module */       106, /* delete_module */
    116, /* syslog */            89,  /* acct */               60,  /* quotactl */
    DNR_IO_URING_SETUP,          DNR_IO_URING_ENTER,           DNR_IO_URING_REGISTER,
    194, /* shmget */            196, /* shmat */              186, /* msgget */
    190, /* semget */            180, /* mq_open */
    146, /* setuid */            144, /* setgid */             145, /* setreuid */
    143, /* setregid */          147, /* setresuid */          149, /* setresgid */
    151, /* setfsuid */          152, /* setfsgid */           91,  /* capset */
};
#else
#define DIRECT_AUDIT_ARCH 0
#endif

void direct_sandbox_early(void) {
    (void)prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    struct rlimit rl = {0, 0};
    (void)setrlimit(RLIMIT_CORE, &rl);
}

#if DIRECT_AUDIT_ARCH != 0
typedef struct {
    struct sock_filter insns[512];
    size_t len;
    int overflow;
} BpfBuf;

static void bpf_emit(BpfBuf *b, struct sock_filter f) {
    if (b->len < sizeof b->insns / sizeof *b->insns) b->insns[b->len++] = f;
    else b->overflow = 1;
}

static int install_seccomp(uint32_t kill_action, int use_tsync) {
    BpfBuf b;
    memset(&b, 0, sizeof b);
    uint32_t own_pid = (uint32_t)getpid();

    // 1. Verify native architecture (kills 32-bit compat int 0x80 on x86_64).
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, arch)));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DIRECT_AUDIT_ARCH, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));

    // Load syscall number.
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)));

#ifdef DIRECT_X32_BIT
    // 2. Reject x32 ABI syscalls (nr >= 0x40000000).
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, DIRECT_X32_BIT, 0, 1));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
#endif

    // 3. Explicit unconditional denylist (local 1-insn jumps never overflow uint8_t).
    for (size_t i = 0; i < sizeof k_deny_syscalls / sizeof *k_deny_syscalls; i++) {
        bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, k_deny_syscalls[i], 0, 1));
        bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    }

    // 4. Conditional: tgkill allowed ONLY for own_pid (abort() uses it).
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DNR_TGKILL, 0, 7));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0])));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, own_pid, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0]) + 4u));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    // 5. Conditional: prlimit64 allowed ONLY with pid == 0 and new_limit == NULL (read-only query of own limits).
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DNR_PRLIMIT64, 0, 13));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0])));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[0]) + 4u));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[2])));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[2]) + 4u));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    // 6. Conditional: mmap, mprotect, pkey_mprotect killed if args[2] has PROT_EXEC (or upper 32 bits set).
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DNR_MMAP, 2, 0));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DNR_MPROTECT, 1, 0));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, DNR_PKEY_MPROTECT, 0, 6));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[2])));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 3, 0));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, args[2]) + 4u));
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, kill_action));

    // 7. Unknown / future syscalls >= 424 return ENOSYS (not kill, so newer glibc probes fall back cleanly).
    bpf_emit(&b, (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, DNR_HIGH_CUTOFF, 0, 1));
    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & 0xFFFFu)));

    bpf_emit(&b, (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    if (b.overflow) return 0;
    struct sock_fprog prog = {.len = (unsigned short)b.len, .filter = b.insns};
    unsigned long flags = use_tsync ? SECCOMP_FILTER_FLAG_TSYNC : 0UL;
    if (syscall(DNR_SECCOMP, SECCOMP_SET_MODE_FILTER, flags, &prog) == 0) return 1;
    if (use_tsync) return 0;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0;
}
#else
static int install_seccomp(uint32_t kill_action, int use_tsync) {
    (void)kill_action;
    (void)use_tsync;
    return 0;
}
#endif

int direct_sandbox_apply(DirectSandboxInfo *info) {
    memset(info, 0, sizeof *info);
    info->platform = DIRECT_SANDBOX_LINUX;
    info->wanted = DIRECT_SB_LIN_NO_NEW_PRIVS | DIRECT_SB_LIN_NO_DUMP | DIRECT_SB_LIN_CORE_ZERO |
                   DIRECT_SB_LIN_SECCOMP | DIRECT_SB_LIN_SECCOMP_TSYNC | DIRECT_SB_LIN_SECCOMP_KILL;

    if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) == 0 && prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) == 0)
        info->applied |= DIRECT_SB_LIN_NO_DUMP;

    struct rlimit rl = {0, 0};
    if (setrlimit(RLIMIT_CORE, &rl) == 0)
        info->applied |= DIRECT_SB_LIN_CORE_ZERO;

    // Mandatory: no_new_privs must succeed.
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return 0;
    info->applied |= DIRECT_SB_LIN_NO_NEW_PRIVS;

    // Mandatory: seccomp filter must succeed (no network without it).
    if (install_seccomp(SECCOMP_RET_KILL_PROCESS, 1)) {
        info->applied |= DIRECT_SB_LIN_SECCOMP | DIRECT_SB_LIN_SECCOMP_TSYNC | DIRECT_SB_LIN_SECCOMP_KILL;
        return 1;
    }
    if (install_seccomp(SECCOMP_RET_KILL_PROCESS, 0)) {
        info->applied |= DIRECT_SB_LIN_SECCOMP | DIRECT_SB_LIN_SECCOMP_KILL;
        return 1;
    }
    if (install_seccomp(SECCOMP_RET_KILL, 1)) {
        info->applied |= DIRECT_SB_LIN_SECCOMP | DIRECT_SB_LIN_SECCOMP_TSYNC;
        return 1;
    }
    if (install_seccomp(SECCOMP_RET_KILL, 0)) {
        info->applied |= DIRECT_SB_LIN_SECCOMP;
        return 1;
    }
    return 0;
}

#ifdef DIRECT_TEST
static pid_t parse_other_pid(const char *s) {
    if (s && *s) {
        long v = strtol(s, NULL, 10);
        if (v > 0) return (pid_t)v;
    }
    pid_t me = getpid();
    return me > 1 ? me - 1 : 2;
}

void direct_sandbox_probe(uint32_t op, const char *path, uint32_t *blocked, uint32_t *err_code) {
    *blocked = 0;
    *err_code = 0;
    if (op == DIRECT_SB_OP_QUERY) return;

    if (op == DIRECT_SB_OP_LIN_VERIFY) {
        uint32_t mask = 0;
        // prctl is denied by seccomp; NoNewPrivs and dumpable are verified externally and before install_seccomp.
        struct rlimit rl = {1, 1};
        if (getrlimit(RLIMIT_CORE, &rl) == 0 && rl.rlim_cur == 0 && rl.rlim_max == 0)
            mask |= DIRECT_SB_LIN_CORE_ZERO;
        // Verify benign self-calls still work through conditional filters:
        // tgkill(own_pid, own_tid, 0), prlimit64(0, ...), and RW (non-exec) mmap + mprotect.
        pid_t me = getpid();
        pid_t tid = (pid_t)syscall(SYS_gettid);
        if (syscall(DNR_TGKILL, me, tid, 0) == 0) mask |= (1u << 16);
        struct rlimit cur = {0, 0};
        if (syscall(DNR_PRLIMIT64, 0, RLIMIT_CORE, NULL, &cur) == 0) mask |= (1u << 17);
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            if (mprotect(p, 4096, PROT_READ) == 0) mask |= (1u << 18);
            munmap(p, 4096);
        }
        *blocked = 0;
        *err_code = mask;
        return;
    }

    switch (op) {
    case DIRECT_SB_OP_WRITE_FILE: {
        int fd = open(path && *path ? path : "/tmp/spr_direct_probe", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) { *blocked = 1; *err_code = (uint32_t)errno; }
        else { ssize_t w = write(fd, "x", 1); (void)w; close(fd); }
        return;
    }
    case DIRECT_SB_OP_OPEN_FILE: {
        int fd = open(path && *path ? path : "/etc/passwd", O_RDONLY);
        if (fd < 0) { *blocked = 1; *err_code = (uint32_t)errno; }
        else close(fd);
        return;
    }
    case DIRECT_SB_OP_SPAWN_PROC: {
        char *const argv[] = {(char *)(path && *path ? path : "/bin/true"), NULL};
        char *const envp[] = {NULL};
        execve(argv[0], argv, envp);
        *blocked = 1;
        *err_code = (uint32_t)errno;
        return;
    }
    case DIRECT_SB_OP_EXTRA: {
        int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s < 0) { *blocked = 1; *err_code = (uint32_t)errno; }
        else close(s);
        return;
    }
    case DIRECT_SB_OP_LIN_FORK: {
        pid_t pid = fork();
        if (pid < 0) { *blocked = 1; *err_code = (uint32_t)errno; }
        else if (pid == 0) _exit(0);
        return;
    }
    case DIRECT_SB_OP_LIN_CLONE3: {
        long r = syscall(DNR_CLONE3, NULL, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_EXECVEAT: {
        char *const argv[] = {"/bin/true", NULL};
        char *const envp[] = {NULL};
        long r = syscall(SYS_execveat, AT_FDCWD, "/bin/true", argv, envp, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_OPENAT2: {
        uint64_t how[3] = {O_RDONLY, 0, 0};
        long r = syscall(DNR_OPENAT2, AT_FDCWD, "/etc/passwd", how, sizeof how);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_MEMFD: {
        long r = syscall(SYS_memfd_create, "probe", 0);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_MEMFD_SEC: {
        long r = syscall(DNR_MEMFD_SECRET, 0);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_UNLINK: {
        int r = unlinkat(AT_FDCWD, path && *path ? path : "/tmp/spr_no_such_file", 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_CHMOD_PATH: {
        long r = syscall(DNR_FCHMODAT2, AT_FDCWD, path && *path ? path : "/tmp/spr_no_such_file", 0600, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_CHMOD_FD: {
        int r = fchmod(0, 0600);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_CHOWN_FD: {
        int r = fchown(0, (uid_t)-1, (gid_t)-1);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_TRUNCATE: {
        int r = ftruncate(0, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_UTIME: {
        int r = utimensat(AT_FDCWD, path && *path ? path : "/tmp/spr_no_such_file", NULL, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_XATTR: {
        int r = setxattr(path && *path ? path : "/tmp/spr_no_such_file", "user.p", "x", 1, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_PTRACE: {
        long r = ptrace(PTRACE_TRACEME, 0, NULL, NULL);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_VM_WRITE: {
        long r = syscall(SYS_process_vm_writev, parse_other_pid(path), NULL, 0, NULL, 0, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_KILL: {
        int r = kill(parse_other_pid(path), 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_TKILL: {
        long r = syscall(SYS_tkill, parse_other_pid(path), 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_TGKILL_OTH: {
        pid_t other = parse_other_pid(path);
        long r = syscall(DNR_TGKILL, other, other, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_SIGQ: {
        long r = syscall(SYS_rt_sigqueueinfo, parse_other_pid(path), 0, NULL);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_PIDFD: {
        long r = syscall(DNR_PIDFD_OPEN, getpid(), 0);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_SETRLIMIT: {
        // Invoke raw SYS_setrlimit directly because glibc's setrlimit() wrapper routes to prlimit64().
        struct rlimit rl = {0, 0};
        long r = syscall(DNR_SETRLIMIT, RLIMIT_CORE, &rl);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_PRLIMIT_SET: {
        struct rlimit rl = {0, 0};
        long r = syscall(DNR_PRLIMIT64, 0, RLIMIT_CORE, &rl, NULL);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_PRLIMIT_OTH: {
        struct rlimit rl = {0, 0};
        long r = syscall(DNR_PRLIMIT64, parse_other_pid(path), RLIMIT_NOFILE, NULL, &rl);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_MMAP_EXEC: {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { *blocked = 1; *err_code = (uint32_t)errno; }
        else { munmap(p, 4096); }
        return;
    }
    case DIRECT_SB_OP_LIN_MPROT_EXEC: {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            int r = mprotect(p, 4096, PROT_READ | PROT_EXEC);
            *blocked = r < 0 ? 1 : 0;
            *err_code = r < 0 ? (uint32_t)errno : 0;
            munmap(p, 4096);
        }
        return;
    }
    case DIRECT_SB_OP_LIN_PKEY_EXEC: {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            long r = syscall(DNR_PKEY_MPROTECT, p, 4096, PROT_READ | PROT_EXEC, -1);
            *blocked = r < 0 ? 1 : 0;
            *err_code = r < 0 ? (uint32_t)errno : 0;
            munmap(p, 4096);
        }
        return;
    }
    case DIRECT_SB_OP_LIN_CONNECT: {
        int r = connect(3, NULL, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_BPF: {
        long r = syscall(SYS_bpf, 0, NULL, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_IO_URING: {
        long r = syscall(DNR_IO_URING_SETUP, 0, NULL);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_MOUNT: {
        long r = syscall(DNR_MOUNT_SETATTR, -1, "", 0, NULL, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_KEYCTL: {
        long r = syscall(SYS_keyctl, 0, 0, 0, 0, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_HIGH_ENOSYS: {
        // Syscalls >= 424 not in the kill list (e.g., 467 open_tree_attr, 440 process_madvise) must return ENOSYS.
        errno = 0;
        long r1 = syscall(467, -1, "", 0, NULL, 0);
        int e1 = errno;
        errno = 0;
        long r2 = syscall(440, -1, NULL, 0, 0, 0);
        int e2 = errno;
        *blocked = (r1 < 0 && e1 == ENOSYS && r2 < 0 && e2 == ENOSYS) ? 1 : 0;
        *err_code = (uint32_t)(e1 == ENOSYS ? e2 : e1);
        return;
    }
    case DIRECT_SB_OP_LIN_ARCH_IA32: {
#ifdef __x86_64__
        long r = 0;
        __asm__ volatile("int $0x80" : "=a"(r) : "a"(20) : "cc", "memory");
        *blocked = 0;
        *err_code = (uint32_t)r;
#else
        *blocked = 1;
        *err_code = ENOSYS;
#endif
        return;
    }
    case DIRECT_SB_OP_LIN_ARCH_X32: {
#ifdef DIRECT_X32_BIT
        long r = syscall((long)(DIRECT_X32_BIT | SYS_getpid));
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
#else
        *blocked = 1;
        *err_code = ENOSYS;
#endif
        return;
    }
    case DIRECT_SB_OP_LIN_INOTIFY: {
        long r = syscall(DNR_INOTIFY_INIT1, 0);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_FANOTIFY: {
        long r = syscall(DNR_FANOTIFY_INIT, 0, 0);
        if (r >= 0) close((int)r);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    case DIRECT_SB_OP_LIN_PRCTL: {
        int r = prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
        *blocked = r < 0 ? 1 : 0;
        *err_code = r < 0 ? (uint32_t)errno : 0;
        return;
    }
    default:
        *blocked = 1;
        *err_code = EINVAL;
        return;
    }
}
#endif
#else
typedef int direct_sandbox_linux_unused;
#endif
