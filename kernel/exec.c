#include <stdint.h>
#include "../include/fs.h"

extern void print(const char* s);
extern void print_dec(uint32_t n);
extern void execute_command(const char* cmd_line);
extern int elf_run(const uint8_t* image, uint32_t size, const char* path, const char* args);
extern int elf_is_elf32(const uint8_t* image, uint32_t size);
extern int linux_run(const uint8_t* image, uint32_t size,
                     const char* path, const char* args);

/* Depth 0 must hold the largest Linux ELF binaries (>= 4 MiB per the
 * project requirement). Nested execs (a script running a script, an
 * applet spawning another applet) are always small, so depths 1..3
 * get compact buffers: 4 execution levels without 4 x 4 MiB.
 *
 * exec_file re-enters itself: a script line can run a /bin applet, which is
 * itself loaded by exec_file, and scripts can call other scripts. One shared
 * buffer would make the nested call wipe the script text the outer call is
 * still iterating, so each nesting level gets its own buffer.
 *
 * The buffers used to be static arrays (8 MiB of BSS), which on a 32 MiB
 * machine left almost nothing for programs.  They are now taken from the
 * boot allocator in exec_alloc_buffers(), sized from the RAM that is free:
 * the full 4 MiB / 1 MiB on a machine with 64 MiB or more free, smaller
 * below that (a file too big for its buffer is refused with a message, and
 * files that can be used in place never go through a buffer at all). */
#define EXEC_BUFFER_TOP_MAX   (4u * 1024u * 1024u)
#define EXEC_BUFFER_NEST_MAX  (1u * 1024u * 1024u)
#define EXEC_MAX_DEPTH 4
extern void* kernel_boot_alloc(uint32_t bytes);

static uint8_t* exec_buf_top;
static uint32_t exec_top_cap;
static uint8_t* exec_bufs[EXEC_MAX_DEPTH - 1];
static uint32_t exec_nest_cap;

static uint32_t exec_pick(uint32_t want, uint32_t lo, uint32_t hi)
{
    if (want < lo) want = lo;
    if (want > hi) want = hi;
    return want & ~0xFFFu;
}

void exec_alloc_buffers(uint32_t free_bytes)
{
    uint32_t top = exec_pick(free_bytes / 16, 256u * 1024u, EXEC_BUFFER_TOP_MAX);
    uint32_t nest = exec_pick(free_bytes / 64, 128u * 1024u, EXEC_BUFFER_NEST_MAX);
    int i;

    while (top >= 64u * 1024u && !(exec_buf_top = (uint8_t*)kernel_boot_alloc(top + 1))) top /= 2;
    exec_top_cap = exec_buf_top ? top + 1 : 0;

    for (i = 0; i < EXEC_MAX_DEPTH - 1; i++) {
        uint32_t n = nest;
        while (n >= 32u * 1024u && !(exec_bufs[i] = (uint8_t*)kernel_boot_alloc(n + 1))) n /= 2;
        if (!exec_bufs[i]) break;
        if (i == 0 || n + 1 < exec_nest_cap) exec_nest_cap = n + 1;
    }
}
static int exec_depth = 0;

/* last path component, for "<name>: exec format error" style messages */
static const char* exec_base_name(const char* path)
{
    const char* b = path;
    const char* p;
    if (!path) return "";
    for (p = path; *p; p++)
        if (*p == '/') b = p + 1;
    return b;
}

static int exec_file_at(const char* path, const char* args,
                        uint8_t* exec_buffer, uint32_t exec_cap)
{
    if (!path || !path[0]) {
        print("exec: missing file\n");
        return -1;
    }

    uint32_t size = exec_cap;
    const uint8_t* image = exec_buffer;

    /* Prefer a zero-copy view of the file. Large packages (Doom is
 * ~26 MiB) do not fit in the 4 MiB exec buffer; reading them
 * truncated the ELF and failed with "section table out of bounds". */
    {
        uint32_t fsz = 0;
        const char* ptr = fs_file_data_ptr(path, &fsz);
        if (ptr && fsz > 0) {
            image = (const uint8_t*)ptr;
            size = fsz;
        } else {
            /* No pointer means the bytes live on the disk (the file did
 * not fit the RAM pool), so the image has to be read through
 * the exec buffer. Say so plainly instead of letting the
 * truncated copy fail later with a confusing ELF error. */
            uint32_t real = fs_get_file_size(path);
            if (real > exec_cap - 1) {
                /* Too big for the exec buffer. If it is a real Linux ELF,
 * stream it: the loader reads each segment straight from
 * the disk into the address it will run at, so there is no
 * copy of the image in RAM and no size limit here. */
                uint8_t hdr[64];
                uint32_t got = sizeof hdr;
                if (real < sizeof hdr ||
                    fs_read_file_range(path, 0, (char*)hdr, sizeof hdr,
                                       &got) != 0 ||
                    got < sizeof hdr ||
                    !(hdr[0] == 0x7f && hdr[1] == 'E' && hdr[2] == 'L' &&
                      hdr[3] == 'F')) {
                    print("exec: ");
                    print(path);
                    print(": too large to load, and it is not an ELF image\n");
                    return -1;
                }
                if (hdr[16] == 1) {          /* ET_REL: a TanjaOS applet */
                    print("exec: ");
                    print(path);
                    print(": applet is too large to load\n");
                    return -1;
                }
                return linux_run(0, real, path, args);
            }
            if (fs_read_file(path, (char*)exec_buffer, &size) != 0) {
                print("exec: file not found: ");
                print(path);
                print("\n");
                return -1;
            }
        }
    }

    /* Real ELF32: relocatable objects run through the TanjaOS program
 * driver; EXEC images are real Linux binaries - run them through
 * the Linux compat layer (kernel/linux.c). */
    if (elf_is_elf32(image, size)) {
        uint16_t e_type = *(uint16_t*)(image + 16);
        uint16_t e_machine = *(uint16_t*)(image + 18);

        /* ET_REL i386 objects are TanjaOS applets. Everything else is
 * subjected to the real ELF rules by the Linux loader, which
 * diagnoses foreign/malformed images (wrong class, machine,
 * byte order, broken program headers) instead of silently
 * treating them as applets. */
        if (e_type == 1 /* ET_REL */ && e_machine == 3 /* EM_386 */)
            return elf_run(image, size, path, args);
        return linux_run(image, size, path, args);
    }

    /* Not an ELF and not text: a real kernel reports ENOEXEC ("exec
 * format error") rather than feeding binary junk to the shell. */
    {
        uint32_t lim = size < 128 ? size : 128;
        uint32_t k;
        for (k = 0; k < lim; k++) {
            uint8_t c = image[k];
            if (c == 0 || (c < 0x20 && c != '\n' && c != '\r' && c != '\t')) {
                print(exec_base_name(path));
                print(": exec format error\n");
                return -1;
            }
        }
    }

    /* Text files are shell scripts. Execute one command per line.
 * Zero-copy images must not be mutated; use a local scan. */
    if (image == exec_buffer)
        exec_buffer[size] = 0;

    char line[256];
    int pos = 0;

    for (uint32_t i = 0; ; i++) {
        if (image[i] == '\n' || image[i] == 0 || i >= size) {
            line[pos] = 0;

            /* Ignore blank lines and simple # comments. */
            int p = 0;
            while (line[p] == ' ' || line[p] == '\t') p++;
            if (line[p] && line[p] != '#')
                execute_command(line);

            pos = 0;
            if (i >= size || image[i] == 0)
                break;
            continue;
        }

        if (pos < 255)
            line[pos++] = (char)image[i];
    }

    return 0;
}

/* Ctrl+Alt+F3 jumps out of a running program straight to init, past the
 * exec_depth-- that follows elf_run: nothing is running any more, so start
 * counting from zero again. */
int exec_get_depth(void)
{
    return exec_depth;
}

void exec_reset(void)
{
    exec_depth = 0;
}

int exec_file(const char* path, const char* args)
{
    int r;
    if (exec_depth >= EXEC_MAX_DEPTH) {
        print("exec: nesting too deep\n");
        return -1;
    }
    uint8_t* buf; uint32_t cap;
    if (exec_depth == 0) { buf = exec_buf_top;   cap = exec_top_cap; }
    else                 { buf = exec_bufs[exec_depth - 1]; cap = exec_nest_cap; }
    if (!buf) { print("exec: no memory for the program buffer\n"); return -1; }
    exec_depth++;
    r = exec_file_at(path, args, buf, cap);
    exec_depth--;
    return r;
}
