/* Headless test of the module loader's file reads (runtime_module.c): exact contents and sizes for empty, small,
 * unseekable and short-read files, export tables read without the rest of the module, and (with a path) the same on a
 * real module with its times. No game is started. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../src/runtime_module.c"

int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int result = vfprintf(stdout, format, args);
    va_end(args);
    return result;
}
FILE *sos_stderr_stream(void) { return stdout; }
void runtime_log_exit_request(const char *api, int status, uintptr_t caller) { (void)api; (void)status; (void)caller; }
void runtime_log_flush(void) {}
const char *sos_startup_phase_current(void) { return "test"; }
void runtime_describe_guest_address(uintptr_t address, char *out, size_t size) { (void)address; snprintf(out, size, "test"); }
uint64_t runtime_add_module_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align) { (void)data; (void)filesz; (void)memsz; (void)align; return 0; }
void runtime_remove_module_tls(uint64_t module) { (void)module; }
uint32_t runtime_thread_tcb_offset(void) { return 0; }
uint32_t runtime_thread_thread_offset(void) { return 0; }
void runtime_history_note(const char *api, const char *library, uintptr_t caller) { (void)api; (void)library; (void)caller; }
uintptr_t runtime_resolve(const char *name, int is_data) { (void)name; (void)is_data; return 0; }
void runtime_symbol_to_nid(const char *symbol, char *out) { (void)symbol; out[0] = 0; }
const char *runtime_import_name(const char *name) { return name; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(table[i].name, name)) return (uintptr_t)table[i].function;
    return 0;
}

/* fd 7: an in-memory file; seekable or not, and reads of at most `chunk` bytes. fd 8: a real host file. */
static unsigned char *memory_file;
static size_t memory_size, memory_position, chunk;
static int seekable, opens, closes, reads;
static uint64_t bytes_read;
static FILE *host_file;
int64_t runtime_file_open(const char *path, int flags, int mode) {
    (void)flags; (void)mode;
    ++opens;
    if (!strcmp(path, "/memory")) { memory_position = 0; return 7; }
    host_file = fopen(path, "rb");
    return host_file ? 8 : -2;
}
int64_t runtime_file_close(int fd) {
    ++closes;
    if (fd == 8 && host_file) { fclose(host_file); host_file = NULL; }
    return 0;
}
int64_t runtime_file_read(int fd, void *buffer, uint64_t size) {
    ++reads;
    if (fd == 8) {
        const size_t got = fread(buffer, 1, (size_t)size, host_file);
        bytes_read += got;
        return (int64_t)got;
    }
    size_t n = memory_size - memory_position;
    if (n > size) n = (size_t)size;
    if (chunk && n > chunk) n = chunk;
    memcpy(buffer, memory_file + memory_position, n);
    memory_position += n;
    bytes_read += n;
    return (int64_t)n;
}
int64_t runtime_file_lseek(int fd, int64_t offset, int whence) {
    if (fd == 8) {
        if (_fseeki64(host_file, offset, whence)) return -22;
        return _ftelli64(host_file);
    }
    if (!seekable) return -29;
    memory_position = whence == 2 ? memory_size + (size_t)offset : (size_t)offset;
    return (int64_t)memory_position;
}

static int failures;
static void check(const char *name, int condition) {
    printf(condition ? "  [ok]   %s\n" : "  [fail] %s\n", name);
    if (!condition) ++failures;
}
static void case_read(const char *name, size_t size, int can_seek, size_t chunk_size, int max_reads) {
    memory_file = malloc(size ? size : 1);
    for (size_t i = 0; i < size; ++i) memory_file[i] = (unsigned char)(i * 131 + 7);
    memory_size = size; seekable = can_seek; chunk = chunk_size; reads = 0;
    const int closes_before = closes;
    uint64_t got = 12345;
    unsigned char *data = (unsigned char *)read_file("/memory", &got);
    char what[160];
    snprintf(what, sizeof(what), "%s: every byte, in order, and the size", name);
    check(what, data && got == size && (!size || !memcmp(data, memory_file, size)));
    snprintf(what, sizeof(what), "%s: at most %d reads (%d)", name, max_reads, reads);
    check(what, reads <= max_reads);
    snprintf(what, sizeof(what), "%s: the file is closed", name);
    check(what, closes == closes_before + 1);
    free(data);
    free(memory_file);
}

static void put16(unsigned char *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(unsigned char *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(unsigned char *p, uint64_t v) { memcpy(p, &v, 8); }

/* A SELF with one LOAD segment (code, then the dynamic section) and the dynlib data, both far from the headers. */
enum { SELF_SEGMENTS = 3, SELF_PHDRS = 3, LOAD_BYTES = 6 << 20, DYNLIB_BYTES = 4 << 20, SYMBOLS = 8 };
enum { ELF_LOAD = 0x4000, ELF_DYNLIB = ELF_LOAD + LOAD_BYTES, DYNAMIC_AT = LOAD_BYTES - 0x400, STRINGS_AT = 0x1000, SYMBOLS_AT = 0x300000 };
enum { RAW_LOAD = 0x8000, RAW_DYNLIB = RAW_LOAD + LOAD_BYTES };
static unsigned char *segment_entry(int i) { return memory_file + 32 + i * 32; }
static void make_self(void) {
    memory_size = RAW_DYNLIB + DYNLIB_BYTES;
    memory_file = malloc(memory_size);
    for (size_t i = 0; i < memory_size; ++i) memory_file[i] = (unsigned char)(i * 37 + 11);
    unsigned char *raw = memory_file, *elf = raw + 32 + SELF_SEGMENTS * 32;
    memset(raw, 0, 0x1000);
    put32(raw, SELF_MAGIC);
    put16(raw + 24, SELF_SEGMENTS);
    /* Segment 0 carries no blocks (a digest entry); 1 and 2 are program headers 0 and 2. */
    put64(segment_entry(0), 0x10000);
    put64(segment_entry(1), 0x800 | 0ull << 20);
    put64(segment_entry(1) + 8, RAW_LOAD); put64(segment_entry(1) + 16, LOAD_BYTES); put64(segment_entry(1) + 24, LOAD_BYTES);
    put64(segment_entry(2), 0x800 | 2ull << 20);
    put64(segment_entry(2) + 8, RAW_DYNLIB); put64(segment_entry(2) + 16, DYNLIB_BYTES); put64(segment_entry(2) + 24, DYNLIB_BYTES);
    memcpy(elf, "\x7f" "ELF\x02\x01\x01", 7);
    put16(elf + 18, 62); put64(elf + 32, 64); put16(elf + 54, 56); put16(elf + 56, SELF_PHDRS);
    const struct { uint32_t type; uint64_t offset, vaddr, size; } headers[SELF_PHDRS] = {
        {PT_LOAD, ELF_LOAD, 0, LOAD_BYTES},
        {PT_DYNAMIC, ELF_LOAD + DYNAMIC_AT, DYNAMIC_AT, 0x100},
        {PT_SCE_DYNLIBDATA, ELF_DYNLIB, 0, DYNLIB_BYTES},
    };
    for (int i = 0; i < SELF_PHDRS; ++i) {
        unsigned char *p = elf + 64 + i * 56;
        put32(p, headers[i].type); put64(p + 8, headers[i].offset); put64(p + 16, headers[i].vaddr);
        put64(p + 32, headers[i].size); put64(p + 40, headers[i].size);
    }
    unsigned char *strings = raw + RAW_DYNLIB + STRINGS_AT, *symbols = raw + RAW_DYNLIB + SYMBOLS_AT;
    size_t used = 1;
    strings[0] = 0;
    const uint32_t library = (uint32_t)used;
    used += (size_t)snprintf((char *)strings + used, 64, "libOne") + 1;
    const uint32_t module = (uint32_t)used;
    used += (size_t)snprintf((char *)strings + used, 64, "ModuleOne") + 1;
    for (int i = 0; i < SYMBOLS; ++i) {
        unsigned char *s = symbols + i * 24;
        memset(s, 0, 24);
        put32(s, (uint32_t)used);
        /* The last but one is an import and the last has a plain name. */
        s[4] = 1 << 4 | 2;
        put16(s + 6, i == SYMBOLS - 2 ? 0 : 1);
        put64(s + 8, 0x100 + (uint64_t)i * 16);
        used += (size_t)snprintf((char *)strings + used, 64, i == SYMBOLS - 1 ? "plain_name%d" : "nidnidnid%02d#B#C", i) + 1;
    }
    unsigned char *dynamic = raw + RAW_LOAD + DYNAMIC_AT;
    memset(dynamic, 0, 0x100);
    const uint64_t tags[][2] = {
        {0x61000015, (uint64_t)1 << 48 | library}, {0x6100000d, (uint64_t)2 << 48 | module},
        {DT_SCE_STRTAB, STRINGS_AT}, {DT_SCE_STRSZ, used}, {DT_SCE_SYMTAB, SYMBOLS_AT}, {DT_SCE_SYMTABSZ, SYMBOLS * 24},
    };
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); ++i) { put64(dynamic + i * 16, tags[i][0]); put64(dynamic + i * 16 + 8, tags[i][1]); }
}

static int exports_from(int (*load)(const char *, ElfFile *), const char *path, LoadedModule *m) {
    ElfFile elf;
    memset(&elf, 0, sizeof(elf));
    memset(m, 0, sizeof(*m));
    m->base = 0x10000000;
    int ok = load(path, &elf);
    m->size = elf.image_size;
    ok = ok && load_exports(m, &elf);
    free(elf.data);
    return ok;
}
static void drop_exports(LoadedModule *m) {
    for (size_t i = 0; i < m->export_count; ++i) free(m->exports[i].name);
    free(m->exports);
    memset(m, 0, sizeof(*m));
}
static int exports_equal(const LoadedModule *a, const LoadedModule *b) {
    if (a->export_count != b->export_count || a->size != b->size) return 0;
    for (size_t i = 0; i < a->export_count; ++i)
        if (strcmp(a->exports[i].name, b->exports[i].name) || a->exports[i].address != b->exports[i].address ||
            !identity_same(&a->exports[i].identity, &b->exports[i].identity, 1)) return 0;
    return 1;
}

static void export_table_cases(void) {
    LoadedModule whole, sparse;
    make_self();
    seekable = 1; chunk = 0;
    check("SELF: the whole module loads", exports_from(load_elf, "/memory", &whole) && whole.export_count == SYMBOLS - 1);
    check("SELF: names resolve to their library and module",
          whole.export_count && !strcmp(whole.exports[0].identity.nid, "nidnidnid00") &&
              !strcmp(whole.exports[0].identity.library, "libOne") && !strcmp(whole.exports[0].identity.module, "ModuleOne") &&
              !whole.exports[whole.export_count - 1].identity.nid[0]);
    bytes_read = 0; reads = 0;
    const int closes_before = closes, opens_before = opens;
    check("export tables: the same exports as the whole module", exports_from(load_elf_exports, "/memory", &sparse) && exports_equal(&whole, &sparse));
    check("export tables: only the headers and tables are read", bytes_read < SELF_HEADER_BYTES + 4096 && reads == 4);
    check("export tables: the file is opened and closed once", opens == opens_before + 1 && closes == closes_before + 1);
    drop_exports(&sparse);
    chunk = 100;
    check("export tables: short reads give the same exports", exports_from(load_elf_exports, "/memory", &sparse) && exports_equal(&whole, &sparse));
    drop_exports(&sparse);
    chunk = 0; seekable = 0;
    check("export tables: an unseekable file gives the same exports", exports_from(load_elf_exports, "/memory", &sparse) && exports_equal(&whole, &sparse));
    drop_exports(&sparse);
    seekable = 1;

    unsigned char saved[8];
    memcpy(saved, segment_entry(1) + 16, 8);
    put64(segment_entry(1) + 16, LOAD_BYTES - 1);
    check("export tables: a segment that disagrees with its program header is refused", !exports_from(load_elf_exports, "/memory", &sparse));
    drop_exports(&sparse);
    memcpy(segment_entry(1) + 16, saved, 8);
    const size_t full = memory_size;
    memory_size = RAW_DYNLIB + SYMBOLS_AT + 24;
    check("export tables: a truncated file is refused", !exports_from(load_elf_exports, "/memory", &sparse));
    drop_exports(&sparse);
    memory_size = full;
    unsigned char *size_tag = memory_file + RAW_LOAD + DYNAMIC_AT + 3 * 16 + 8;
    put64(size_tag, DYNLIB_BYTES);
    check("export tables: a string table past the dynlib data is refused", !exports_from(load_elf_exports, "/memory", &sparse));
    drop_exports(&sparse);
    check("export tables: a missing file is refused", !exports_from(load_elf_exports, "/missing", &sparse));
    drop_exports(&sparse);
    drop_exports(&whole);
    free(memory_file);
}

static double elapsed_ms(LARGE_INTEGER from) {
    LARGE_INTEGER now, hz;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - from.QuadPart) * 1000.0 / (double)hz.QuadPart;
}

int main(int argc, char **argv) {
    case_read("empty file", 0, 1, 0, 1);
    case_read("small file", 1000, 1, 0, 2);
    case_read("4 MiB file", 4u << 20, 1, 0, 2);
    case_read("4 MiB file, 64 KiB reads", 4u << 20, 1, 65536, 66);
    case_read("unseekable 5 MiB file", 5u << 20, 0, 0, 5);
    case_read("unseekable 5 MiB file, 64 KiB reads", 5u << 20, 0, 65536, 82);
    uint64_t size = 0;
    check("a missing file fails", !read_file("/missing", &size));
    export_table_cases();
    if (argc > 1) {
        LARGE_INTEGER t0, t1, hz;
        QueryPerformanceFrequency(&hz);
        QueryPerformanceCounter(&t0);
        unsigned char *data = (unsigned char *)read_file(argv[1], &size);
        QueryPerformanceCounter(&t1);
        const double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)hz.QuadPart;
        printf("  %s: %llu bytes in %.1f ms\n", argv[1], (unsigned long long)size, ms);
        check("the real module is read whole", data && size > (100u << 20));
        check("the real module reads in under 1 s", ms < 1000.0);
        free(data);
        LoadedModule whole, sparse;
        const int loaded = exports_from(load_elf, argv[1], &whole);
        bytes_read = 0;
        QueryPerformanceCounter(&t0);
        const int tables = exports_from(load_elf_exports, argv[1], &sparse);
        printf("  export tables: %zu exports from %llu bytes in %.1f ms\n", sparse.export_count, (unsigned long long)bytes_read, elapsed_ms(t0));
        check("the real module's export tables give the same exports", loaded && tables && whole.export_count > 300 && exports_equal(&whole, &sparse));
        check("the real module's export tables read under 1 MiB", bytes_read < (1u << 20));
        drop_exports(&whole);
        drop_exports(&sparse);
    }
    printf("%s\n", failures ? "module read tests FAILED" : "all module read tests passed");
    return failures != 0;
}
