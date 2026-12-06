// Test fixture: a "VST3 plugin" that segfaults as soon as it is loaded.
// The scanner has to survive this: only its helper process may die.
#include <signal.h>

__attribute__((constructor)) static void crash_on_load (void)
{
    raise (SIGSEGV);
}

// The entry points a VST3 host looks up
void* GetPluginFactory (void);
int ModuleEntry (void* sharedLibraryHandle);
int ModuleExit (void);

void* GetPluginFactory (void) { return 0; }
int ModuleEntry (void* sharedLibraryHandle) { (void) sharedLibraryHandle; return 1; }
int ModuleExit (void) { return 1; }
