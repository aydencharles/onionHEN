#include <stdio.h>
#include <sys/types.h>
#include <unistd.h>
#include <elf.h>
#include <signal.h>

#include <ps5/kernel.h>
#include "../include/ucred.h"
#include "../include/injector.h"
#include "../include/notify.h"
#include "../include/server.h"

#include "ps5/mdbg.h"

#include <dlfcn.h>

bool inject_toolbox(int pid, uint8_t * elf)
{                                  
    if(pid < 0 || !elf){
        notify_send("Invalid ToolBox arguments");
        return false;
    } 
    bool success = true;
    const intptr_t target_proc = kernel_get_proc(pid);
    if (target_proc != 0 && target_proc != -1)
    {
        if (!(success = inject_elf(pid, elf)))
            notify_send("ELF failed to inject!");
    }
    else{
        notify_send("unable to find shellui");
        return false;
    }

    return success;
}
