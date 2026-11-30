extern "C" {
#include <onion/ucred.h>
}
#include <mutex>

#define UCRED_SIZE 0x200

namespace {
std::mutex g_ptrace_auth_mutex;
uint32_t g_ptrace_auth_depth = 0;
uintptr_t g_saved_authid = 0;
} // namespace

extern "C" uintptr_t set_ucred_to_ptrace(void)
{
    return set_proc_authid(getpid(), PTRACE_AUTHID);
}

extern "C" bool onion_ptrace_auth_acquire(void)
{
    std::lock_guard<std::mutex> lock(g_ptrace_auth_mutex);
    if (g_ptrace_auth_depth == 0) {
        const uintptr_t prev = set_ucred_to_ptrace();
        if (prev == 0) {
            return false;
        }
        g_saved_authid = prev;
        g_ptrace_auth_depth = 1;
        return true;
    }
    ++g_ptrace_auth_depth;
    return true;
}

extern "C" void onion_ptrace_auth_release(void)
{
    std::lock_guard<std::mutex> lock(g_ptrace_auth_mutex);
    if (g_ptrace_auth_depth == 0) {
        return;
    }
    --g_ptrace_auth_depth;
    if (g_ptrace_auth_depth == 0 && g_saved_authid != 0) {
        (void)set_proc_authid(getpid(), g_saved_authid);
        g_saved_authid = 0;
    }
}

//
// Search process entry on the allproc linked list, acquire ucred, set authid.
// Returns previous authid, or 0 on failure.
//
extern "C" uintptr_t set_proc_authid(pid_t pid, uintptr_t new_authid)
{
    struct proc *proc = get_proc_by_pid(pid);
    if (!proc) {
        return 0;
    }

    uintptr_t authid = 0;
    kernel_copyout((uintptr_t)proc->p_ucred + 0x58, &authid, sizeof(uintptr_t));
    kernel_copyin(&new_authid, (uintptr_t)proc->p_ucred + 0x58, sizeof(uintptr_t));
    free(proc);
    return authid;
}

extern "C" uint8_t* jailbreak_process(pid_t pid)
{
    uint8_t* backup_ucred = (uint8_t*) malloc(UCRED_SIZE);

    if (!backup_ucred)
    {
        return NULL;
    }

    uintptr_t ucred = kernel_get_proc_ucred(pid);
    //
    // Backup it
    //
    kernel_copyout(ucred, backup_ucred, UCRED_SIZE);

    uint32_t uid_store = 0;
    uint32_t ngroups_store = 0;
    int64_t caps_store = -1;
    uint8_t attr_store[] = {0x80, 0, 0, 0, 0, 0, 0, 0};

    kernel_copyin(&uid_store, ucred + 0x04, 0x4);
    kernel_copyin(&uid_store, ucred + 0x08, 0x4);
    kernel_copyin(&uid_store, ucred + 0x0C, 0x4);
    kernel_copyin(&ngroups_store, ucred + 0x0C, 0x4);
    kernel_copyin(&uid_store, ucred + 0x14, 0x4);


    // Escalate sony privileges
    // kernel_copyin(&authid_store, ucred + 0x58, 0x8);	 // cr_sceAuthID
    kernel_copyin(&caps_store, ucred + 0x60, 0x8);		 // cr_sceCaps[0]
    kernel_copyin(&caps_store, ucred + 0x68, 0x8);		 // cr_sceCaps[1]
    kernel_copyin(attr_store, ucred + 0x83, 0x1);		 // cr_sceAttr[0]

    return backup_ucred;
}


//
// Restore
//
extern "C" void jail_process(pid_t pid, uint8_t* old_ucred)
{
    uintptr_t ucred = kernel_get_proc_ucred(pid);
    kernel_copyin(old_ucred, ucred, UCRED_SIZE);
}

