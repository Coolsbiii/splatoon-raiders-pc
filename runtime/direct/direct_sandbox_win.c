// Windows sandbox for spr-direct-bridge: crash/dump suppression, single-process job object,
// SetProcessMitigationPolicy hardening, and Low integrity token.
#include "direct_sandbox.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>

#ifndef WER_FAULT_REPORTING_FLAG_NOHEAP
#define WER_FAULT_REPORTING_FLAG_NOHEAP 1u
#endif
#ifndef WER_FAULT_REPORTING_NO_UI
#define WER_FAULT_REPORTING_NO_UI 32u
#endif
#ifndef WER_FAULT_REPORTING_DISABLE_SNAPSHOT_CRASH
#define WER_FAULT_REPORTING_DISABLE_SNAPSHOT_CRASH 128u
#endif
#ifndef WER_FAULT_REPORTING_DISABLE_SNAPSHOT_HANG
#define WER_FAULT_REPORTING_DISABLE_SNAPSHOT_HANG 256u
#endif

// Kept open for the lifetime of the process so JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE stays armed.
static HANDLE g_job;

static LONG WINAPI silent_crash_filter(EXCEPTION_POINTERS *ep) {
    (void)ep;
    // End directly so Windows Error Reporting does not write a crash dump containing session keys.
    TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_EXECUTE_HANDLER;
}

void direct_sandbox_early(void) {
    UINT mode = SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX;
    SetErrorMode(mode);
    SetThreadErrorMode(mode, NULL);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetUnhandledExceptionFilter(silent_crash_filter);

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
        typedef HRESULT(WINAPI *WerSetFlagsFn)(DWORD);
        WerSetFlagsFn wer_set_flags = (WerSetFlagsFn)(void *)GetProcAddress(k32, "WerSetFlags");
        if (wer_set_flags) {
            wer_set_flags(WER_FAULT_REPORTING_NO_UI | WER_FAULT_REPORTING_FLAG_NOHEAP |
                          WER_FAULT_REPORTING_DISABLE_SNAPSHOT_CRASH | WER_FAULT_REPORTING_DISABLE_SNAPSHOT_HANG);
        }
    }
}

static int apply_job_object(DirectSandboxInfo *info) {
    if (g_job) {
        info->applied |= DIRECT_SB_WIN_JOB;
        return 1;
    }
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (!job) return 0;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext;
    memset(&ext, 0, sizeof ext);
    ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ext.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &ext, sizeof ext)) {
        CloseHandle(job);
        return 0;
    }

    JOBOBJECT_BASIC_UI_RESTRICTIONS ui;
    memset(&ui, 0, sizeof ui);
    ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                             JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                             JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    int ui_ok = SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof ui) != 0;

    // Keep only a non-inheritable query handle so the sandboxed helper cannot clear its own job limits or UI blocks,
    // while KILL_ON_JOB_CLOSE remains armed until the process exits.
    HANDLE self = GetCurrentProcess();
    HANDLE ro = NULL;
    if (!DuplicateHandle(self, job, self, &ro, JOB_OBJECT_QUERY, FALSE, 0)) {
        CloseHandle(job);
        return 0;
    }
    if (!AssignProcessToJobObject(job, self)) {
        CloseHandle(ro);
        CloseHandle(job);
        return 0;
    }
    CloseHandle(job);
    g_job = ro;
    info->applied |= DIRECT_SB_WIN_JOB;
    if (ui_ok) info->applied |= DIRECT_SB_WIN_JOB_UI;
    return 1;
}

static void apply_mitigations(DirectSandboxInfo *info) {
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return;
    typedef BOOL(WINAPI *SetMitFn)(PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);
    SetMitFn set_mit = (SetMitFn)(void *)GetProcAddress(k32, "SetProcessMitigationPolicy");
    if (!set_mit) return;

    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dyn;
    memset(&dyn, 0, sizeof dyn);
    dyn.ProhibitDynamicCode = 1;
    if (set_mit(ProcessDynamicCodePolicy, &dyn, sizeof dyn))
        info->applied |= DIRECT_SB_WIN_NO_DYN_CODE;

    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ext;
    memset(&ext, 0, sizeof ext);
    ext.DisableExtensionPoints = 1;
    if (set_mit(ProcessExtensionPointDisablePolicy, &ext, sizeof ext))
        info->applied |= DIRECT_SB_WIN_NO_EXT_PTS;

    int skip_child = 0;
#ifdef DIRECT_TEST
    // Lets tests verify the Job Object's ActiveProcessLimit=1 blocks CreateProcessW by itself.
    const char *env = getenv("SPRD_TEST_SKIP_CHILD_POLICY");
    if (env && env[0] == '1') skip_child = 1;
#endif
    if (!skip_child) {
        PROCESS_MITIGATION_CHILD_PROCESS_POLICY child;
        memset(&child, 0, sizeof child);
        child.NoChildProcessCreation = 1;
        if (set_mit(ProcessChildProcessPolicy, &child, sizeof child))
            info->applied |= DIRECT_SB_WIN_NO_CHILD;
    }

    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY hchk;
    memset(&hchk, 0, sizeof hchk);
    hchk.RaiseExceptionOnInvalidHandleReference = 1;
    hchk.HandleExceptionsPermanentlyEnabled = 1;
    if (set_mit(ProcessStrictHandleCheckPolicy, &hchk, sizeof hchk))
        info->applied |= DIRECT_SB_WIN_STRICT_HANDLES;

    PROCESS_MITIGATION_IMAGE_LOAD_POLICY img;
    memset(&img, 0, sizeof img);
    img.NoRemoteImages = 1;
    img.NoLowMandatoryLabelImages = 1;
    img.PreferSystem32Images = 1;
    if (set_mit(ProcessImageLoadPolicy, &img, sizeof img))
        info->applied |= DIRECT_SB_WIN_IMAGE_LOAD;

    PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY sig;
    memset(&sig, 0, sizeof sig);
    sig.MicrosoftSignedOnly = 1;
    if (set_mit(ProcessSignaturePolicy, &sig, sizeof sig))
        info->applied |= DIRECT_SB_WIN_MS_SIGNED;
}

static void apply_low_integrity(DirectSandboxInfo *info) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_DEFAULT | TOKEN_QUERY, &tok)) return;

    SID_IDENTIFIER_AUTHORITY auth = SECURITY_MANDATORY_LABEL_AUTHORITY;
    PSID low_sid = NULL;
    if (AllocateAndInitializeSid(&auth, 1, SECURITY_MANDATORY_LOW_RID, 0, 0, 0, 0, 0, 0, 0, &low_sid)) {
        TOKEN_MANDATORY_LABEL tml;
        memset(&tml, 0, sizeof tml);
        tml.Label.Attributes = SE_GROUP_INTEGRITY;
        tml.Label.Sid = low_sid;
        DWORD size = (DWORD)(sizeof tml + GetLengthSid(low_sid));
        if (SetTokenInformation(tok, TokenIntegrityLevel, &tml, size))
            info->applied |= DIRECT_SB_WIN_LOW_IL;
        FreeSid(low_sid);
    }
    CloseHandle(tok);
}

int direct_sandbox_apply(DirectSandboxInfo *info) {
    memset(info, 0, sizeof *info);
    info->platform = DIRECT_SANDBOX_WIN;
    info->wanted = DIRECT_SB_WIN_JOB | DIRECT_SB_WIN_JOB_UI | DIRECT_SB_WIN_NO_DYN_CODE |
                   DIRECT_SB_WIN_NO_EXT_PTS | DIRECT_SB_WIN_NO_CHILD | DIRECT_SB_WIN_STRICT_HANDLES |
                   DIRECT_SB_WIN_MS_SIGNED | DIRECT_SB_WIN_IMAGE_LOAD | DIRECT_SB_WIN_LOW_IL;

    // Warm up the system RNG provider so its DLL is loaded before signature and integrity restrictions take effect.
    volatile uint8_t warm = 0;
    uint8_t tmp = 0;
    (void)BCryptGenRandom(NULL, &tmp, 1, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    warm = tmp;
    (void)warm;
    SecureZeroMemory(&tmp, sizeof tmp);

    if (!apply_job_object(info)) return 0;
    apply_mitigations(info);
#ifdef DIRECT_TEST
    const char *skip = getenv("SPRD_TEST_SKIP_LOW_INTEGRITY");
    if (!skip || skip[0] != '1')
#endif
        apply_low_integrity(info);
    // Every supported Windows has these three. Without them the helper does not serve the network.
    const uint32_t must = DIRECT_SB_WIN_JOB | DIRECT_SB_WIN_NO_DYN_CODE | DIRECT_SB_WIN_LOW_IL;
    return (info->applied & must) == must;
}

#ifdef DIRECT_TEST
static int widen_utf8(const char *s, wchar_t *w, int cap) {
    if (!s || !*s) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap);
    if (n <= 0) w[0] = 0;
    return n;
}

// Queries the Windows kernel directly for every sandbox step (independent of DirectSandboxInfo.applied).
static uint32_t verify_win_kernel_state(void) {
    uint32_t mask = 0;

    if (g_job) {
        BOOL in_job = FALSE;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext;
        memset(&ext, 0, sizeof ext);
        if (IsProcessInJob(GetCurrentProcess(), g_job, &in_job) && in_job &&
            QueryInformationJobObject(g_job, JobObjectExtendedLimitInformation, &ext, sizeof ext, NULL)) {
            DWORD want = JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if ((ext.BasicLimitInformation.LimitFlags & want) == want &&
                ext.BasicLimitInformation.ActiveProcessLimit == 1)
                mask |= DIRECT_SB_WIN_JOB;
        }
        JOBOBJECT_BASIC_UI_RESTRICTIONS ui;
        memset(&ui, 0, sizeof ui);
        if (QueryInformationJobObject(g_job, JobObjectBasicUIRestrictions, &ui, sizeof ui, NULL)) {
            DWORD want_ui = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_HANDLES |
                            JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
            if ((ui.UIRestrictionsClass & want_ui) == want_ui)
                mask |= DIRECT_SB_WIN_JOB_UI;
        }
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    typedef BOOL(WINAPI *GetMitFn)(HANDLE, PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);
    GetMitFn get_mit = k32 ? (GetMitFn)(void *)GetProcAddress(k32, "GetProcessMitigationPolicy") : NULL;
    HANDLE self = GetCurrentProcess();
    if (get_mit) {
        PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dyn = {0};
        if (get_mit(self, ProcessDynamicCodePolicy, &dyn, sizeof dyn) && dyn.ProhibitDynamicCode)
            mask |= DIRECT_SB_WIN_NO_DYN_CODE;

        PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ext = {0};
        if (get_mit(self, ProcessExtensionPointDisablePolicy, &ext, sizeof ext) && ext.DisableExtensionPoints)
            mask |= DIRECT_SB_WIN_NO_EXT_PTS;

        PROCESS_MITIGATION_CHILD_PROCESS_POLICY child = {0};
        if (get_mit(self, ProcessChildProcessPolicy, &child, sizeof child) && child.NoChildProcessCreation)
            mask |= DIRECT_SB_WIN_NO_CHILD;

        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY hchk = {0};
        if (get_mit(self, ProcessStrictHandleCheckPolicy, &hchk, sizeof hchk) &&
            hchk.RaiseExceptionOnInvalidHandleReference && hchk.HandleExceptionsPermanentlyEnabled)
            mask |= DIRECT_SB_WIN_STRICT_HANDLES;

        PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY sig = {0};
        if (get_mit(self, ProcessSignaturePolicy, &sig, sizeof sig) && sig.MicrosoftSignedOnly)
            mask |= DIRECT_SB_WIN_MS_SIGNED;

        PROCESS_MITIGATION_IMAGE_LOAD_POLICY img = {0};
        if (get_mit(self, ProcessImageLoadPolicy, &img, sizeof img) &&
            img.NoRemoteImages && img.NoLowMandatoryLabelImages && img.PreferSystem32Images)
            mask |= DIRECT_SB_WIN_IMAGE_LOAD;
    }

    HANDLE tok = NULL;
    if (OpenProcessToken(self, TOKEN_QUERY, &tok)) {
        uint8_t buf[256];
        DWORD got = 0;
        if (GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof buf, &got)) {
            TOKEN_MANDATORY_LABEL *tml = (TOKEN_MANDATORY_LABEL *)buf;
            if (tml->Label.Sid && IsValidSid(tml->Label.Sid)) {
                UCHAR sub_cnt = *GetSidSubAuthorityCount(tml->Label.Sid);
                if (sub_cnt > 0) {
                    DWORD rid = *GetSidSubAuthority(tml->Label.Sid, (DWORD)(sub_cnt - 1));
                    if (rid <= SECURITY_MANDATORY_LOW_RID)
                        mask |= DIRECT_SB_WIN_LOW_IL;
                }
            }
        }
        CloseHandle(tok);
    }
    return mask;
}

void direct_sandbox_probe(uint32_t op, const char *path, uint32_t *blocked, uint32_t *err_code) {
    *blocked = 0;
    *err_code = 0;
    if (op == DIRECT_SB_OP_QUERY) return;

    if (op == DIRECT_SB_OP_WIN_VERIFY) {
        *blocked = 0;
        *err_code = verify_win_kernel_state();
        return;
    }

    if (op == DIRECT_SB_OP_WRITE_FILE) {
        wchar_t wp[1024];
        if (!widen_utf8(path, wp, 1024)) { *blocked = 1; *err_code = ERROR_INVALID_PARAMETER; return; }
        HANDLE h = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            *blocked = 1;
            *err_code = (uint32_t)GetLastError();
        } else {
            DWORD put = 0;
            BOOL ok = WriteFile(h, "x", 1, &put, NULL);
            *err_code = ok ? 0 : (uint32_t)GetLastError();
            *blocked = ok ? 0 : 1;
            CloseHandle(h);
        }
        return;
    }

    if (op == DIRECT_SB_OP_OPEN_FILE) {
        wchar_t wp[1024];
        if (!widen_utf8(path, wp, 1024)) { *blocked = 1; *err_code = ERROR_INVALID_PARAMETER; return; }
        HANDLE h = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            *blocked = 1;
            *err_code = (uint32_t)GetLastError();
        } else {
            CloseHandle(h);
            *blocked = 0;
            *err_code = 0;
        }
        return;
    }

    if (op == DIRECT_SB_OP_SPAWN_PROC) {
        wchar_t cmd[1024];
        if (!widen_utf8(path && *path ? path : "cmd.exe /c exit 0", cmd, 1024)) {
            *blocked = 1;
            *err_code = ERROR_INVALID_PARAMETER;
            return;
        }
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        memset(&pi, 0, sizeof pi);
        si.cb = sizeof si;
        BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
        if (!ok) {
            *blocked = 1;
            *err_code = (uint32_t)GetLastError();
        } else {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            *blocked = 0;
            *err_code = 0;
        }
        return;
    }

    if (op == DIRECT_SB_OP_EXTRA) {
        void *p = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!p) {
            *blocked = 1;
            *err_code = (uint32_t)GetLastError();
        } else {
            VirtualFree(p, 0, MEM_RELEASE);
            *blocked = 0;
            *err_code = 0;
        }
        return;
    }

    if (op == DIRECT_SB_OP_WIN_BAD_HANDLE) {
        // With ProcessStrictHandleCheckPolicy, passing an invalid handle to SetEvent raises STATUS_INVALID_HANDLE
        // (unlike CloseHandle, which returns FALSE without raising), causing silent_crash_filter to exit cleanly.
        BOOL ok = SetEvent((HANDLE)(uintptr_t)0x12345674u);
        *blocked = ok ? 0 : 1;
        *err_code = ok ? 0 : (uint32_t)GetLastError();
        return;
    }

    if (op == DIRECT_SB_OP_WIN_LOAD_DLL) {
        wchar_t wp[1024];
        if (!widen_utf8(path, wp, 1024)) { *blocked = 1; *err_code = ERROR_INVALID_PARAMETER; return; }
        HMODULE m = LoadLibraryW(wp);
        if (!m) {
            *blocked = 1;
            *err_code = (uint32_t)GetLastError();
        } else {
            FreeLibrary(m);
            *blocked = 0;
            *err_code = 0;
        }
        return;
    }

    if (op == DIRECT_SB_OP_WIN_JOB_LOCK) {
        if (!g_job) { *blocked = 0; *err_code = ERROR_INVALID_HANDLE; return; }
        JOBOBJECT_BASIC_UI_RESTRICTIONS zero_ui;
        memset(&zero_ui, 0, sizeof zero_ui);
        if (SetInformationJobObject(g_job, JobObjectBasicUIRestrictions, &zero_ui, sizeof zero_ui)) {
            *blocked = 0;
            *err_code = 1;
            return;
        }
        DWORD ui_err = GetLastError();
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION zero_ext;
        memset(&zero_ext, 0, sizeof zero_ext);
        if (SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &zero_ext, sizeof zero_ext)) {
            *blocked = 0;
            *err_code = 2;
            return;
        }
        DWORD ext_err = GetLastError();
        DWORD hflags = 0;
        if (!GetHandleInformation(g_job, &hflags) || (hflags & HANDLE_FLAG_INHERIT)) {
            *blocked = 0;
            *err_code = 3;
            return;
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION q_ext;
        memset(&q_ext, 0, sizeof q_ext);
        DWORD want_ext = JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!QueryInformationJobObject(g_job, JobObjectExtendedLimitInformation, &q_ext, sizeof q_ext, NULL) ||
            (q_ext.BasicLimitInformation.LimitFlags & want_ext) != want_ext ||
            q_ext.BasicLimitInformation.ActiveProcessLimit != 1) {
            *blocked = 0;
            *err_code = 4;
            return;
        }
        JOBOBJECT_BASIC_UI_RESTRICTIONS q_ui;
        memset(&q_ui, 0, sizeof q_ui);
        DWORD want_ui = JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
        if (!QueryInformationJobObject(g_job, JobObjectBasicUIRestrictions, &q_ui, sizeof q_ui, NULL) ||
            (q_ui.UIRestrictionsClass & want_ui) != want_ui) {
            *blocked = 0;
            *err_code = 6;
            return;
        }
        *blocked = (ui_err == ERROR_ACCESS_DENIED && ext_err == ERROR_ACCESS_DENIED) ? 1 : 0;
        *err_code = (ui_err == ERROR_ACCESS_DENIED) ? ext_err : ui_err;
        return;
    }

    *blocked = 1;
    *err_code = ERROR_CALL_NOT_IMPLEMENTED;
}
#endif
#else
typedef int direct_sandbox_win_unused;
#endif
