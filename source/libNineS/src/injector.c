#include <onion/log.h>
#include <errno.h>
#include <unistd.h>

#include "../include/injector.h"
#include "ps5/klog.h"
#include <ps5/kernel.h>

int attached = false;
intptr_t remote_malloc = 0;
intptr_t remote_pthread_create = 0;
void* remote_pthread_join = NULL;
SCEFunctions sce_functions = {0};

/*
 * Scoped reference-counted PTRACE_AUTHID for the inject_elf() window via
 * onion_ptrace_auth_acquire/release so concurrent ptrace users inside daemon
 * never clobber each other's saved authid.
 */


int __attribute__((section(".stager_shellcode$1")))  stager(SCEFunctions* functions)
{
    pthread_t thread;
    functions->pthread_create_ptr(&thread, 0, (void *(*)(void *)) functions->elf_main, functions->payload_args);

    asm("int3");

    return 0;
}

//
// Just used to calculate stager size
//
int __attribute__((section(".stager_shellcode$2"))) stager_end()
{
    return 0;
}

//
// Poor man function size counter, temp stuff
//
uint32_t get_shellcode_size()
{
    return &stager_end - &stager;
}


//
// Init all remote function pointers needed for injection
//
void init_remote_function_pointers(pid_t pid)
{
    if (!attached)
    {
        if (pt_attach(pid) < 0)
        {
            LOG_ERROR("Error attaching PID %d! aborting...", pid);
            return;
        }
    }

    char nid[12] = {0};
    //
    // Injector/loader specifics
    //
    nid_encode("malloc", nid);
    remote_malloc = pt_resolve(pid, nid);
    nid_encode("pthread_create", nid);
    remote_pthread_create = pt_resolve(pid, nid);
    nid_encode("nid_pthread_join", nid);
    remote_pthread_join = (void*) pt_resolve(pid, nid);

    //
    // Shellcode function pointers
    //
    nid_encode("sceKernelDebugOutText", nid);
    sce_functions.sceKernelDebugOutText = (void*) pt_resolve(pid, nid);
    sce_functions.pthread_create_ptr = (void*) remote_pthread_create;

}


int inject_elf(pid_t pid, void* elf)
{
    int status = true;
    int ptrace_auth_acquired = 0;
    uint64_t sce_ptr_mem;
    uint64_t shellcode_size = get_shellcode_size();

    LOG_DEBUG("[+] Elevating for ptrace (PTRACE_AUTHID)...[+]");

    if (pid <= 1 || elf == NULL)
    {
        LOG_ERROR("[-] invalid args pid=%d elf=%p", (int)pid, elf);
        status = false;
        goto exit;
    }

    if (!onion_ptrace_auth_acquire())
    {
        LOG_ERROR("[-] inject: onion_ptrace_auth_acquire failed");
        status = false;
        goto exit;
    }
    ptrace_auth_acquired = 1;

    if (pt_attach(pid) < 0)
    {
        LOG_ERROR("Error attaching into PID: %d errno=%d", pid, errno);
        status = false;
        goto exit;
    }

    LOG_DEBUG("[+] Attached to %d! [+]", pid);
    attached = true;

    init_remote_function_pointers(pid);

    LOG_DEBUG("[+] Loading ELF on %d...[+]", pid);
    /* Crash window: remote mmap/mprotect via pt_syscall while ShellUI is stopped. */
    intptr_t entry = elfldr_load(pid, (uint8_t*) elf);

    if (entry <= 0)
    {
        LOG_ERROR("[-] Failed to load ELF! [-]");
        status = false;
        goto detach;
    }
    LOG_DEBUG("[+] elfldr_load ok entry=%#lx", (unsigned long)entry);

    LOG_DEBUG("[+] Allocating payload args on %d...[+]", pid);
    intptr_t args = elfldr_payload_args(pid);
    LOG_DEBUG("[+] ELF entrypoint: %#02lx [+]\n[+] Payload Args: %#02lx [+]", entry, args);
    if (args <= 0)
    {
        LOG_ERROR("[-] Failed to allocate payload args! [-]");
        status = false;
        goto detach;
    }

    //
    // Copy shellcode thread parameters & boot code
    //
    sce_functions.elf_main = (void*) entry;
    sce_functions.payload_args = (void*) args;

    uint64_t bootstrap = pt_mmap(pid, 0, shellcode_size, PROT_READ|PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

    /* MAP_FAILED is (void*)-1; also reject NULL. (kylin-core) */
    if (!bootstrap || bootstrap == (uint64_t)-1)
    {
        LOG_ERROR("Unable to allocate bootstrap code, injection aborted!");
        status = false;
        goto detach;
    }

    //
    // Make it executable
    //
    if (kernel_mprotect(pid, bootstrap, shellcode_size, PROT_EXEC|PROT_WRITE|PROT_READ) != 0)
    {
        LOG_ERROR("[-] bootstrap mprotect failed pid=%d addr=%#lx",
                    pid, (unsigned long)bootstrap);
        status = false;
        goto detach;
    }
    if (pt_copyin(pid, stager, bootstrap, shellcode_size) != 0)
    {
        LOG_ERROR("[-] bootstrap copyin failed pid=%d addr=%#lx",
                    pid, (unsigned long)bootstrap);
        status = false;
        goto detach;
    }

    LOG_DEBUG("[+] Bootstrap code allocated at %#02lx [+]", bootstrap);
    //
    // Write the sce functions data
    //
    sce_ptr_mem = pt_mmap(pid, 0, sizeof(sce_functions), PROT_READ|PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (!sce_ptr_mem || sce_ptr_mem == (uint64_t)-1)
    {
        LOG_ERROR("[-] sce_functions mmap failed pid=%d", pid);
        status = false;
        goto detach;
    }
    if (pt_copyin(pid, &sce_functions, sce_ptr_mem, sizeof(SCEFunctions)) != 0)
    {
        LOG_ERROR("[-] sce_functions copyin failed pid=%d", pid);
        status = false;
        goto detach;
    }

    LOG_DEBUG("[+] Triggering entrypoint... [+]");
    //
    // Call until hit a breakpoint (stager ends with int3; pt_call2 waits)
    //
    if (pt_call2(pid, bootstrap, sce_ptr_mem) == -1)
    {
        LOG_ERROR("[-] pt_call2 failed pid=%d errno=%d", pid, errno);
        status = false;
        goto detach;
    }

detach:
    if (pt_detach(pid, 0) == 0)
    {
        attached = false;
    }
    else
    {
        LOG_ERROR("[-] pt_detach failed pid=%d errno=%d", pid, errno);
    }

    LOG_DEBUG("[+] ELF injection finished! [+]");
    LOG_DEBUG("[+] Detached [+]");
exit:
    if (ptrace_auth_acquired)
    {
        onion_ptrace_auth_release();
        LOG_DEBUG("[+] inject: released ptrace authid [+]");
    }
    return status;
}
