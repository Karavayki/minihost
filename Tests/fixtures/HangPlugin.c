// Test fixture: a "VST3 plugin" that hangs forever when loaded.
// The scanner has to time out, kill the helper and move on.
#include <unistd.h>

__attribute__((constructor)) static void hang_on_load (void)
{
    for (;;)
        pause();
}

void* GetPluginFactory (void) { return 0; }
int ModuleEntry (void* p) { (void) p; return 1; }
int ModuleExit (void) { return 1; }
