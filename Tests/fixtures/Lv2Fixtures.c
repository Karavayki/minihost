// Test fixture: an LV2 bundle with three deliberately broken effect plugins.
//   urn:minihost:test:crash  -> segfaults in instantiate()
//   urn:minihost:test:hang   -> never returns from run()
//   urn:minihost:test:nan    -> outputs NaN
// LV2 scanning only reads the .ttl metadata, so all three scan fine; the
// validator has to catch them by actually running them in a helper process.
// Minimal LV2 declarations are inlined so no LV2 headers are needed.
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

typedef void* LV2_Handle;
typedef struct { const char* URI; void* data; } LV2_Feature;
typedef struct LV2_Descriptor
{
    const char* URI;
    LV2_Handle (*instantiate) (const struct LV2_Descriptor*, double, const char*, const LV2_Feature* const*);
    void (*connect_port) (LV2_Handle, uint32_t, void*);
    void (*activate) (LV2_Handle);
    void (*run) (LV2_Handle, uint32_t);
    void (*deactivate) (LV2_Handle);
    void (*cleanup) (LV2_Handle);
    const void* (*extension_data) (const char*);
} LV2_Descriptor;

typedef struct { float* in; float* out; } Fixture;

static LV2_Handle make (const LV2_Descriptor* d, double sr, const char* path, const LV2_Feature* const* f)
{
    (void) d; (void) sr; (void) path; (void) f;
    return calloc (1, sizeof (Fixture));
}

static LV2_Handle make_crash (const LV2_Descriptor* d, double sr, const char* path, const LV2_Feature* const* f)
{
    (void) d; (void) sr; (void) path; (void) f;
    raise (SIGSEGV);
    return 0;
}

static void connect (LV2_Handle h, uint32_t port, void* data)
{
    Fixture* x = (Fixture*) h;
    if (port == 0) x->in = (float*) data;
    else           x->out = (float*) data;
}

static void run_hang (LV2_Handle h, uint32_t n) { (void) h; (void) n; for (;;) pause(); }

static void run_nan (LV2_Handle h, uint32_t n)
{
    Fixture* x = (Fixture*) h;
    for (uint32_t i = 0; i < n; ++i)
        x->out[i] = NAN;
}

static void nothing (LV2_Handle h) { (void) h; }
static void cleanup (LV2_Handle h) { free (h); }
static const void* ext (const char* uri) { (void) uri; return 0; }

static const LV2_Descriptor descriptors[] = {
    { "urn:minihost:test:crash", make_crash, connect, nothing, run_nan,  nothing, cleanup, ext },
    { "urn:minihost:test:hang",  make,       connect, nothing, run_hang, nothing, cleanup, ext },
    { "urn:minihost:test:nan",   make,       connect, nothing, run_nan,  nothing, cleanup, ext },
};

// The entry point an LV2 host looks up
__attribute__((visibility ("default"))) const LV2_Descriptor* lv2_descriptor (uint32_t index);

const LV2_Descriptor* lv2_descriptor (uint32_t index)
{
    return index < 3 ? &descriptors[index] : 0;
}
