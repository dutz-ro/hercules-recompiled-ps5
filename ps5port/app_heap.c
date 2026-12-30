/* Guarded debugging heap over a direct-memory SceLibcMspace, to find the
 * allocation that corrupts the heap during psxrecomp startup. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *address, size_t size);
void __real_free(void *address);
int __real_posix_memalign(void **address, size_t alignment, size_t size);
size_t __real_malloc_usable_size(const void *address);
void *sceLibcMspaceCreate(const char *name, void *base, size_t size, unsigned flags);
void *sceLibcMspaceMalloc(void *mspace, size_t size);
void sceLibcMspaceFree(void *mspace, void *address);
size_t sceLibcMspaceMallocUsableSize(const void *address);
int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAllocateDirectMemory(int64_t a, int64_t b, size_t length, size_t alignment, int memory_type, int64_t *physical_start);
int32_t sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags, int64_t physical_start, size_t alignment);
extern int sceKernelDebugOutText(int channel, const char *text);

void __wrap_free(void *address);
void *__wrap_malloc(size_t size);
static void hlog(const char *fmt, ...)
{
    char b[256]; va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    int fd = open("/app0/heap.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { if (n > 0) { ssize_t r = write(fd, b, n); (void)r; } close(fd); }
    sceKernelDebugOutText(0, b);
}

static atomic_int g_state;
static void *g_base, *g_mspace;
static size_t g_size;

#define MAGIC 0x4845524348454150ull
#define TAILMAGIC 0x5441494c47415552ull
#define HDR 32
struct Hdr { uint64_t magic; void *raw; uint64_t total; uint64_t req; };

static int heap_init(void)
{
    int st = atomic_load(&g_state);
    if (st == 2) return 1;
    if (st != 0) return 0;
    int exp = 0;
    if (!atomic_compare_exchange_strong(&g_state, &exp, 1)) return exp == 2;
    size_t want = 512u << 20;
    void *base = MAP_FAILED;
    int64_t phys = 0, dmsize = sceKernelGetDirectMemorySize();
    size_t align = 2u << 20;
    if (sceKernelAllocateDirectMemory(0, dmsize, want, align, 12, &phys) == 0) {
        void *mapped = NULL;
        if (sceKernelMapDirectMemory(&mapped, want, PROT_READ | PROT_WRITE, 0, phys, align) == 0 && mapped)
            base = mapped;
    }
    if (base == MAP_FAILED) base = mmap(NULL, want, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (base == MAP_FAILED) { hlog("[heap] alloc failed\n"); atomic_store(&g_state, -1); return 0; }
    g_base = base; g_size = want;
    g_mspace = sceLibcMspaceCreate("HERC-DBG", base, want, 0);
    if (!g_mspace) { hlog("[heap] mspace create failed\n"); atomic_store(&g_state, -1); return 0; }
    hlog("[heap] ready base=%p size=%zu mspace=%p wrap_free=%p wrap_malloc=%p\n", base, want, g_mspace, (void*)&__wrap_free, (void*)&__wrap_malloc);
    atomic_store(&g_state, 2);
    return 1;
}

static int owned(const void *p) { return p && (uintptr_t)p >= (uintptr_t)g_base && (uintptr_t)p - (uintptr_t)g_base < g_size; }
static size_t r16(size_t n) { return (n + 15u) & ~(size_t)15u; }

static void *alloc_raw(size_t req)
{
    if (!heap_init()) return NULL;
    size_t body = r16(req ? req : 1);
    size_t total = HDR + body + 16;
    struct Hdr *h = (struct Hdr *)sceLibcMspaceMalloc(g_mspace, total);
    if (!h) { hlog("[heap] mspace OOM req=%zu\n", req); return NULL; }
    h->magic = MAGIC; h->raw = h; h->total = total; h->req = req;
    uint64_t *tail = (uint64_t *)((char *)h + HDR + body);
    tail[0] = TAILMAGIC; tail[1] = req;
    return (char *)h + HDR;
}
static int check(void *ptr, const char *who)
{
    if (!ptr) return 0;
    if (!owned(ptr)) return 2; /* foreign */
    struct Hdr *h = (struct Hdr *)((char *)ptr - HDR);
    if (h->magic != MAGIC || h->raw != h) {
        hlog("[heap] BAD FREE/REALLOC %s ptr=%p magic=%llx raw=%p ra=%p\n", who, ptr, (unsigned long long)h->magic, h->raw, __builtin_return_address(0));
        return 0;
    }
    size_t body = r16(h->req ? h->req : 1);
    uint64_t *tail = (uint64_t *)((char *)h + HDR + body);
    if (tail[0] != TAILMAGIC || tail[1] != h->req) {
        hlog("[heap] OVERFLOW %s ptr=%p req=%llu tail=%llx/%llx ra=%p\n", who, ptr, (unsigned long long)h->req, (unsigned long long)tail[0], (unsigned long long)tail[1], __builtin_return_address(0));
        return 0;
    }
    return 1;
}
static void free_inner(void *ptr, const char *who)
{
    if (!ptr) return;
    int c = check(ptr, who);
    if (c == 2) { __real_free(ptr); return; }
    if (c != 1) return; /* corrupted: leak instead of crashing SceLibc */
    struct Hdr *h = (struct Hdr *)((char *)ptr - HDR);
    h->magic = 0;
    sceLibcMspaceFree(g_mspace, h);
}

void *__wrap_malloc(size_t size) { void *p = alloc_raw(size); return p ? p : __real_malloc(size); }
void *__wrap_calloc(size_t count, size_t size) { size_t n = count * size; void *p = alloc_raw(n); if (p) memset(p, 0, n); return p ? p : __real_calloc(count, size); }
void *__wrap_realloc(void *address, size_t size)
{
    if (!address) return __wrap_malloc(size);
    if (!owned(address)) return __real_realloc(address, size);
    if (check(address, "realloc") != 1) return NULL;
    struct Hdr *h = (struct Hdr *)((char *)address - HDR);
    void *n = alloc_raw(size);
    if (!n) return NULL;
    size_t cp = h->req < size ? h->req : size;
    memcpy(n, address, cp);
    free_inner(address, "realloc-old");
    return n;
}
void __wrap_free(void *address) { free_inner(address, "free"); }
int __wrap_posix_memalign(void **out, size_t alignment, size_t size)
{
    if (!heap_init()) return __real_posix_memalign(out, alignment, size);
    size_t al = alignment < 16 ? 16 : alignment;
    size_t body = r16(size ? size : 1);
    size_t total = HDR + al + body + 16;
    void *raw = sceLibcMspaceMalloc(g_mspace, total);
    if (!raw) { hlog("[heap] mspace OOM memalign size=%zu\n", size); return __real_posix_memalign(out, alignment, size); }
    uintptr_t base = (uintptr_t)raw + HDR;
    uintptr_t aligned = (base + al - 1) & ~(uintptr_t)(al - 1);
    struct Hdr *h = (struct Hdr *)(aligned - HDR);
    h->magic = MAGIC; h->raw = raw; h->total = total; h->req = size;
    uint64_t *tail = (uint64_t *)(aligned + body);
    tail[0] = TAILMAGIC; tail[1] = size;
    *out = (void *)aligned;
    return 0;
}
size_t __wrap_malloc_usable_size(const void *address)
{
    if (!owned(address)) return __real_malloc_usable_size(address);
    const struct Hdr *h = (const struct Hdr *)((const char *)address - HDR);
    if (h->magic != MAGIC) return 0;
    return h->req;
}
