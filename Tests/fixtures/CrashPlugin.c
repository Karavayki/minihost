// Test fixture: a "VST3 plugin" that segfaults as soon as it is loaded.
// The scanner has to survive this: only its helper process may die.
#include <signal.h>

__attribute__((constructor)) static void crash_on_load (void)
{
    raise (SIGSEGV);
}

void* GetPluginFactory (void) { return 0; }
int ModuleEntry (void* p) { (void) p; return 1; }
int ModuleExit (void) { return 1; }
