// Test fixture: a "VST3 plugin" that hangs forever when loaded.
// The scanner has to time out, kill the helper and move on.
#include <unistd.h>

__attribute__((constructor)) static void hang_on_load (void)
{
    for (;;)
        pause();
}

// The entry points a VST3 host looks up
void* GetPluginFactory (void);
int ModuleEntry (void* sharedLibraryHandle);
int ModuleExit (void);

void* GetPluginFactory (void) { return 0; }
int ModuleEntry (void* sharedLibraryHandle) { (void) sharedLibraryHandle; return 1; }
int ModuleExit (void) { return 1; }
