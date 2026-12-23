// The game finds nearly everything by name in std::map<std::string, ...>: thousands
// of steps down such trees per frame, each with a call to memcmp().  The compiler put
// the same 15-instruction loop (lower_bound) inline wherever a map is searched.
// Those loops are found by their pattern and replaced with one call to native code.
#include "lookup.h"
#include "reimpl/compat_extra.h"
#include "reimpl/fast_lookup.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <kubridge.h>
#include <stdlib.h>
#include <psp2/kernel/sysmem.h>

typedef struct Node {                           // std::_Rb_tree_node
    uint32_t color;
    struct Node *parent, *left, *right;
    const uint8_t *key;
} Node;

static inline uint32_t length(const uint8_t *s) { return *(const uint32_t *) (s - 12); }

typedef struct { Node *found, *last; } Found;   // returned in r0 and r1

// The main thread mostly looks for what it found a frame ago (every object of a level,
// by name, each time it is drawn), so results are remembered.  As keys are unique, a
// node with the right key is the answer for as long as it is in the tree, and nodes
// only leave a tree to be freed: free() reports the nodes that are referred to here.
typedef struct { Node *root, *found; uint32_t count; } Known;   // count: see counts()
enum { KNOWN_BITS = 10 };
static Known known[2][1 << KNOWN_BITS];             // the main thread's and the drawing one's
TreeGroup tree_groups[TREE_GROUPS] __attribute__((aligned(32)));    // the nodes referred to, see lookup.h

// Both only grow, so the sum is the same as long as both are.  To be read before the nodes
// are noted: whatever happens to their groups from then on is noticed.
static inline uint32_t counts(const Node *root, const Node *found) {
    return __atomic_load_n(&tree_group(root)->count, __ATOMIC_ACQUIRE) + __atomic_load_n(&tree_group(found)->count, __ATOMIC_ACQUIRE);
}

uint32_t tree_placed_count[64] __attribute__((aligned(32)));
void *tree_placed[TREE_PLACED] __attribute__((aligned(32)));

static void remember(void *node) {
    TreeGroup *const g = tree_group(node);
    for (int i = 0; i < 7; i++) if (g->at[i] == node) return;
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 7; i++) {
            void *none = NULL;                      // two threads come here
            if (!g->at[i] && __atomic_compare_exchange_n(&g->at[i], &none, node, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
        }
        // Full, mostly of what was needed a while ago: start again.  Counted before and
        // after, so nothing the other thread notes meanwhile outlives this.
        STAT(tree_full, 1);
        __atomic_fetch_add(&g->count, 1, __ATOMIC_ACQ_REL);
        for (int i = 0; i < 7; i++) __atomic_store_n(&g->at[i], NULL, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g->count, 1, __ATOMIC_ACQ_REL);
    }
}

// Copies of a std::string share their text, so mostly the very pointer is known.
static Known same_text[2][1 << KNOWN_BITS];

#ifdef ABSPACE_CHECKS
static void check_known(Node *root, Node *header, const uint8_t *key, uint32_t kn, const Node *known_as) {
    Node *n = root, *f = header;                    // test builds: is it really?
    do if (string_order(n->key, length(n->key), key, kn) >= 0) { f = n; n = n->left; } else n = n->right; while (n);
    if (f != known_as) { static int told; if (told++ < 20) l_error("lookup: remembered node is wrong"); }
}
#endif

static inline __attribute__((always_inline)) uint64_t find(Node *node, const uint8_t *key, Node *found, bool *exact) {
    union { Found f; uint64_t v; } r;
    STAT(tree, 1);
    Node *const root = node, *const header = found;
    Known *k = NULL;
    const int who = guest_thread();
    const bool mine = who >= 0;
    __typeof__(&same_text[0][0]) const q = &same_text[who & 1][((uint32_t) (uintptr_t) key + (uint32_t) (uintptr_t) root * 5) * 0x9e3779b1u >> (32 - KNOWN_BITS)];
    if (mine) {
        if (q->root == root && q->count == counts(root, q->found) && q->found->key == key) {
            STAT(tree_known, 1); STAT(tree_same, 1);
#ifdef ABSPACE_CHECKS
            check_known(root, header, key, length(key), q->found);
#endif
            r.f.found = r.f.last = q->found;
            *exact = true;
            return r.v;
        }
    }
    const uint32_t kn = length(key);
    if (mine && kn >= 4) {
        const uint32_t h = load_word(key) * 31 + load_word(key + kn - 4) + kn + (uint32_t) (uintptr_t) root * 5;
        k = &known[who][h * 0x9e3779b1u >> (32 - KNOWN_BITS)];
        if (k->root == root && k->count == counts(root, k->found)) {
            const uint8_t *fk = k->found->key;
            if (length(fk) == kn && !fast_memcmp(fk, key, kn)) {
                STAT(tree_known, 1);
#ifdef ABSPACE_CHECKS
                check_known(root, header, key, kn, k->found);
#endif
                r.f.found = r.f.last = k->found;
                if (fk == key) *q = *k;
                *exact = true;
                return r.v;
            }
        }
    }
    do {
        r.f.last = node;
        if (string_order(node->key, length(node->key), key, kn) >= 0) {
            found = node;
            node = node->left;
        } else node = node->right;
    } while (node);
    r.f.found = found;
#ifdef ABSPACE_CHECKS
    if (found == header || length(found->key) != kn || fast_memcmp(found->key, key, kn)) STAT(tree_none, 1);
    else if (!k) STAT(tree_short, 1);
    stats_caller((void *) (uintptr_t) (((const uint32_t *) __builtin_return_address(0))[7] - 15 * 4));
#endif
    *exact = found != header && length(found->key) == kn && !fast_memcmp(found->key, key, kn);
    if (k && *exact) {
        const uint32_t c = counts(root, found);
        remember(found);
        remember(root);
        *k = (Known) { root, found, c };
    }
    return r.v;
}

static uint64_t tree_find(Node *node, const uint8_t *key, Node *found) {
    bool exact;
    return find(node, key, found, &exact);
}

void *tree_get(void *root, const uint8_t *key) {
    bool exact;
    union { uint64_t v; Found f; } r = { find((Node *) root, key, NULL, &exact) };
    return exact ? r.f.found : NULL;
}

// Drawing asks for the same names from the same places in every frame.  The text is not even
// looked at: like the node it is reported when it is freed, and until then it is the same.
static void placed_mark(void *p) {                  // drawing thread only
    static uint32_t used;
    uint32_t i = tree_place(p);
    for (const void *q; (q = __atomic_load_n(&tree_placed[i], __ATOMIC_ACQUIRE)); i = (i + 1) % TREE_PLACED) if (q == p) return;
    if (++used > TREE_PLACED / 2) {                 // mostly of levels gone by: start again
        STAT(tree_full, 1);
        for (int k = 0; k < 64; k++) __atomic_fetch_add(&tree_placed_count[k], 1, __ATOMIC_ACQ_REL);
        for (int k = 0; k < TREE_PLACED; k++) __atomic_store_n(&tree_placed[k], NULL, __ATOMIC_RELAXED);
        used = 1;
        i = tree_place(p);
    }
    __atomic_store_n(&tree_placed[i], p, __ATOMIC_RELEASE);
}

void *tree_get_placed(void *root, const uint8_t *const *name) {
    static struct { const uint8_t *text; void *root; Node *found; uint32_t count; } placed[1024] __attribute__((aligned(32)));
    if (guest_thread() != 1) return tree_get(root, *name);
    const uint8_t *const text = *name;
    const uint32_t at = (uint32_t) (uintptr_t) text >> 4;       // made one after the other, side by side here
    __typeof__(&placed[0]) const q = &placed[(at ^ at >> 10) & 1023];
    const uint32_t of_text = __atomic_load_n(tree_placed_counter(text - 12), __ATOMIC_ACQUIRE);     // where the string's memory begins
    if (q->text == text && q->root == root && q->count == of_text + __atomic_load_n(tree_placed_counter(q->found), __ATOMIC_ACQUIRE)) {
        STAT(tree_placed, 1);
#ifdef ABSPACE_CHECKS
        if (q->found != tree_get(root, text)) { static int told; if (told++ < 20) l_error("lookup: remembered node is wrong (placed)"); }
#endif
        return q->found;
    }
    Node *const found = tree_get(root, text);
    if (!found) return NULL;
    const uint32_t count = of_text + __atomic_load_n(tree_placed_counter(found), __ATOMIC_ACQUIRE);
    if (q->text != text || q->root != root || q->found != found) {      // the first time: some live for one frame only
        q->text = text; q->root = root; q->found = found;
        q->count = count + 0x80000000u;             // not valid
        return found;
    }
    placed_mark(found);
    placed_mark((void *) (text - 12));
    q->count = count;                               // from before the marks: whatever went since then is noticed
    return found;
}

// The same for a script's string: its text stays where it is as long as the script lives.
void *tree_get_text(void *root, const char *text, uint32_t len) {
    static struct { Node *root, *found; const char *text; uint32_t count; } known_text[2][256];
    const uint8_t *const key = (const uint8_t *) text;
    const int who = guest_thread();
    const bool mine = who >= 0;
    __typeof__(&known_text[0][0]) const q = &known_text[who & 1][((uint32_t) (uintptr_t) text + (uint32_t) (uintptr_t) root * 5) * 0x9e3779b1u >> 24];
    if (mine && q->root == root && q->text == text && q->count == counts(q->root, q->found) && length(q->found->key) == len && !fast_memcmp(q->found->key, key, len))
        return q->found;
    Node *found = NULL;
    for (Node *n = (Node *) root; n;) {             // a script's text is word aligned and padded, too
        if (string_order(n->key, length(n->key), key, len) >= 0) { found = n; n = n->left; } else n = n->right;
    }
    if (!found || length(found->key) != len || fast_memcmp(found->key, key, len)) return NULL;
    if (mine) {
        const uint32_t c = counts(root, found);
        remember(found);
        remember(root);
        q->root = (Node *) root; q->found = found; q->text = text; q->count = c;
    }
    return found;
}

static int string_compare(const uint8_t *const *a, const uint8_t *const *b) {
    return string_order(*a, length(*a), *b, length(*b));
}

static int string_compare_c(const uint8_t *const *a, const uint8_t *s) {
    return string_order_c(*a, length(*a), s);
}

#define LOOP 15                                 // instructions

// Recognises the loop at p; n, k, f, y = registers of node, key, result, node's length.
static bool match(const uint32_t *p, uint32_t memcmp_plt, int *n, int *k, int *f, int *y) {
    if ((p[0] & 0xfff0ffffu) != 0xe5900010u) return false;              // ldr r0, [N, #16]
    *n = p[0] >> 16 & 15;
    if ((p[1] & 0xfffffff0u) != 0xe1a01000u) return false;              // mov r1, K
    *k = p[1] & 15;
    if ((p[2] & 0xffff0fffu) != 0xe510000cu) return false;              // ldr Y, [r0, #-12]
    *y = p[2] >> 12 & 15;
    int len;                                                            // key's length
    if (p[3] >> 20 != 0xe15 || (p[3] & 0xfff0u)) return false;          // cmp A, B
    int a = p[3] >> 16 & 15, b = p[3] & 15;
    if (a == *y) len = b; else if (b == *y) len = a; else return false;
    if (p[4] != (0x31a02000u | a) || p[5] != (0x21a02000u | b)) return false;   // r2 = the smaller one
    if (p[6] >> 24 != 0xeb) return false;                               // bl memcmp
    if ((uint32_t) (uintptr_t) (p + 8) + ((int32_t) (p[6] << 8) >> 6) != memcmp_plt) return false;
    if (p[7] != 0xe3500000u || p[8] != (0x00600000u | len << 16 | *y) || p[9] != 0xe3500000u) return false;
    if ((p[10] & 0xffff0fffu) != (0xa1a00000u | *n)) return false;      // movge F, N
    *f = p[10] >> 12 & 15;
    if (p[11] != (0xb590000cu | *n << 16 | *n << 12)) return false;     // ldrlt N, [N, #12]
    if (p[12] != (0xa5900008u | *n << 16 | *n << 12)) return false;     // ldrge N, [N, #8]
    if (p[13] != (0xe3500000u | *n << 16) || p[14] != 0x1afffff0u) return false;
    // All of them must survive a call, which they do in the original code too.
    int regs[5] = { *n, *k, *f, *y, len };
    for (int i = 0; i < 5; i++) {
        if (regs[i] < 4 || regs[i] > 11) return false;
        for (int j = 0; j < i; j++) if (regs[i] == regs[j]) return false;
    }
    return true;
}

void lookup_install(so_module *mod) {
    // Offsets in the supported .so; the code there is checked before use.
    enum { MEMCMP_PLT = 0x301b0, COMPARE = 0x54dd50, COMPARE_C = 0x54ddf8 };
    const uint32_t base = (uint32_t) mod->text_base, size = (uint32_t) mod->text_size;
    if (size < COMPARE_C + 64) return;

    // The stubs are put together in ordinary memory, then copied next to the .so.
    enum { STUB = 13, ROOM = 300 };
    uint32_t *built = malloc(ROOM * STUB * 4), *arena = (uint32_t *) so_alloc_code(mod, ROOM * STUB * 4);
    if (!built || !arena) {
        l_warn("lookup: no memory for stubs; keeping the original code");
        free(built);
        return;
    }

    int sites = 0;
    uint32_t *s = built;
    for (uint32_t *p = (uint32_t *) base, *end = (uint32_t *) (base + size) - LOOP; p < end && sites < ROOM; p++) {
        int n, k, f, y;
        if (p[14] != 0x1afffff0u || !match(p, base + MEMCMP_PLT, &n, &k, &f, &y)) continue;
        uint32_t *stub = arena + (s - built);
        *s++ = 0xe1a00000u | n;                             // mov r0, N
        *s++ = 0xe1a01000u | k;                             // mov r1, K
        *s++ = 0xe1a02000u | f;                             // mov r2, F
        *s++ = 0xe59fc018u;                                 // ldr ip, =tree_find
        *s++ = 0xe12fff3cu;                                 // blx ip
        *s++ = 0xe1a00000u | f << 12;                       // mov F, r0
        *s++ = 0xe5910010u | y << 12;                       // ldr Y, [r1, #16]
        *s++ = 0xe510000cu | y << 16 | y << 12;             // ldr Y, [Y, #-12]
        *s++ = 0xe3a00000u | n << 12;                       // mov N, #0
        *s++ = 0xe3500000u | n << 16;                       // cmp N, #0, as the loop leaves it
        *s++ = 0xe59ff000u;                                 // ldr pc, =after the loop
        *s++ = (uint32_t) (uintptr_t) tree_find;
        *s++ = (uint32_t) (uintptr_t) (p + LOOP);
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) stub };
        so_write(p, jump, sizeof(jump));
        sites++;
        p += LOOP - 1;
    }
    so_write(arena, built, (s - built) * 4);
    free(built);

    // std::string::compare(const std::string &) and compare(const char *), Thumb code
    static const uint16_t c1[4] = { 0x6800, 0x6809, 0xb538, 0xf850 }, c2[4] = { 0xb570, 0x460d, 0x6804, 0x4608 };
    if (!memcmp((void *) (base + COMPARE), c1, sizeof(c1)) && !memcmp((void *) (base + COMPARE_C), c2, sizeof(c2))) {
        const uint32_t to1[2] = { 0xf000f8dfu, (uint32_t) (uintptr_t) string_compare };
        const uint32_t to2[2] = { 0xf000f8dfu, (uint32_t) (uintptr_t) string_compare_c };
        so_write((void *) (base + COMPARE), to1, sizeof(to1));
        so_write((void *) (base + COMPARE_C), to2, sizeof(to2));
    } else l_warn("lookup: string compare not found");
    l_success("lookup: %d map searches made native", sites);
}
