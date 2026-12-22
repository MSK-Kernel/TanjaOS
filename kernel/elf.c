#include "../include/vfs.h"
#include <stdint.h>
#include <stddef.h>
#include "../include/fs.h"
#include "../include/net.h"

/* console (for error reporting) */
extern void print(const char* s);
extern int printf(const char* fmt, ...);
extern char* itoa(int value, char* buf, int base);
extern void print_n(const char* s, uint32_t len);

/* account API (kernel.c) used by the /bin commands */
extern int acc_cur_uid(void);
extern const char* acc_cur_name(void);
extern const char* acc_cur_home(void);
extern int acc_user_count(void);
extern int acc_user_find(const char* name);
extern const char* acc_user_name(int i);
extern int acc_user_uid(int i);
extern const char* acc_user_pass(int i);
extern int acc_user_add(const char* name, const char* pass, int uid);
extern int acc_user_del(const char* name);
extern int acc_user_set_name(int i, const char* newname);
extern int acc_user_set_pass(int i, const char* pass);
extern int acc_user_set_uid(int i, int uid);
extern int acc_group_count(void);
extern int acc_group_find(const char* name);
extern const char* acc_group_name(int gi);
extern int acc_group_add(const char* name);
extern int acc_group_del(int gi);
extern int acc_group_member_count(int gi);
extern int acc_group_is_member(int gi, const char* user);
extern int acc_group_member_add(int gi, const char* user);
extern int acc_group_member_del(int gi, const char* user);
extern int acc_group_clear_user(const char* user);
extern int acc_session_user(const char* name);
extern void acc_shell_exit(void);
extern const char* acc_hostname(void);
extern int acc_set_hostname(const char* h);
extern int acc_chmod_recursive(const char* path, int mode);
extern int acc_chown_recursive(const char* path, int uid);
/* kernel exports available to programs */
extern void print_color(const char* s, uint16_t color);
extern void console_putc(char c);
extern void putc_color(char c, uint16_t color);
extern int putchar(int c);
extern int getchar(void);
extern int puts(const char* s);
extern void clear_screen(void);
extern void print_dec(uint32_t n);
extern void print_dec_pad(uint32_t n, int width);
extern void print_hex(uint32_t n);
extern uint16_t con_color;           /* current console attribute (kernel.c) */
#define VGA_USER_COLOR (0x07 << 8)   /* user program text: light grey */
extern uint16_t* VGA;
extern int cursor;
extern void sync_cursor(void);
extern int get_key(void);
extern int key_available(void);
extern int snprintf(char* str, size_t size, const char* fmt, ...);
extern void klog_flush(void);
extern int gfx_available(void);
extern uint32_t gfx_width(void);
extern uint32_t gfx_height(void);
extern uint32_t gfx_pitch(void);
extern uint32_t gfx_bpp(void);
extern void* gfx_framebuffer(void);
extern uint32_t gfx_pixel(uint32_t rgb);
extern void gfx_put_pixel(int x, int y, uint32_t rgb);
extern void gfx_fill_rect(int x, int y, int w, int h, uint32_t rgb);
extern void gfx_blit(const uint32_t* src, int src_pitch, int dx, int dy, int w, int h);
extern void gfx_draw_text(int x, int y, const char* s, uint32_t fg, uint32_t bg);
extern void gfx_console_enable(int on);
extern int gfx_console_active(void);
extern int mouse_enable(int on);
extern int mouse_available(void);
extern void mouse_get(int* x, int* y, int* buttons);
extern void mouse_set_position(int x, int y);
extern void mouse_set_bounds(int width, int height);
extern void read_line(char* buf, int max_len);
extern void read_line_secret(char* buf, int max_len);
extern int strlen(const char* s);
extern int strcmp(const char* a, const char* b);
extern int strncmp(const char* a, const char* b, unsigned int n);
extern char* strcpy(char* dst, const char* src);
extern char* strncpy(char* dst, const char* src, unsigned int n);
extern char* strcat(char* dst, const char* src);
extern char* strchr(const char* s, int c);
extern char* strrchr(const char* s, int c);
extern char* strstr(const char* haystack, const char* needle);
extern int strcasecmp(const char* a, const char* b);
extern int strncasecmp(const char* a, const char* b, unsigned int n);
extern char* strlwr(char* s);
extern char* strupr(char* s);
extern void* memset(void* dst, int value, unsigned int n);
extern void* memcpy(void* dst, const void* src, unsigned int n);
extern void* memmove(void* dst, const void* src, unsigned int n);
extern int memcmp(const void* a, const void* b, unsigned int n);
extern int streq(const char* a, const char* b);
extern int atoi(const char* s);
extern int abs(int n);
extern int rand(void);
extern void srand(unsigned int seed);
extern int isdigit(int c);
extern int isalpha(int c);
extern int isalnum(int c);
extern int islower(int c);
extern int isupper(int c);
extern int isspace(int c);
extern int isxdigit(int c);
extern int tolower(int c);
extern int toupper(int c);
extern uint8_t inb(uint16_t port);
extern void outb(uint16_t port, uint8_t val);
extern void outw(uint16_t port, uint16_t val);
extern uint32_t get_uptime_ms(void);
extern void timer_delay_ms(uint32_t ms);
extern void execute_command(const char* cmd_line);
extern int exec_file(const char* path, const char* args);
extern void register_cmd(const char* name, void (*func)(char* args));
extern int cmd_exists(const char* name);
extern void list_commands(void);
extern int  builtin_names(char* out, int cap);
extern void set_env(const char* name, const char* value);
extern const char* get_env(const char* name);
extern void clean(char* s);
extern void store_save(void);
extern void store_autosave(void);
extern int store_is_persistent(void);
extern void config_reset(void);
extern void setup_wizard(void);

/* The C errno: a real global exported to programs (errno.h declares
 * it extern). Kernel routines that report failures through return
 * codes are free to set it. */
int errno = 0;

#include "atomic.h"
#define TANJA_ATOMIC_EX(name, ret, params) extern ret name params;
TANJA_ATOMIC_ALL(TANJA_ATOMIC_EX)
#undef TANJA_ATOMIC_EX

/* kernel C library (kernel/libc.c + libc2.c; list in libc.h) */
#include "libc.h"
#define TANJA_LIBC_EX(name, ret, params) extern ret name params;
TANJA_LIBC_ALL(TANJA_LIBC_EX)
#undef TANJA_LIBC_EX
/* pointer/tm returns can't go through the X-macro */
extern char* fgets(char* s, int size, FILE_T* f);
extern struct lconv* localeconv(void);
extern struct tm* localtime(const time_t* t);
extern struct tm* gmtime(const time_t* t);
extern FILE_T* stdin;
extern FILE_T* stdout;
extern FILE_T* stderr;
extern void tanja_get_home(char* out, int cap);
extern int tanja_argc;
extern char** tanja_argv;
extern void tanja_run_atexit(void);
/* exit() plumbing */
extern int tanja_exit_jmp[5];
extern int tanja_exit_active;
extern int kb_raw_mode;   /* raw-keyboard program mode; cleared on exit */
extern void (*tanja_out_hook)(char c);   /* console output capture, see kernel.c */
extern void tanja_hotkey_feed(uint8_t sc);   /* Ctrl+Alt+F3 tracker, see kernel.c */
extern int tanja_atexit(void (*func)(void)); /* cleanup that survives a forced unwind, see libc.c */
extern void (*tanja_idle_hook)(void);        /* called from network wait loops, see net.c */
extern int exec_get_depth(void);             /* nesting level of exec_file, see exec.c */
extern void tanja_vt_unwind(void);           /* keep unwinding after Ctrl+Alt+F3 */
extern int tanja_exit_code;


/* libgcc 64-bit helpers */
/* tcc-generated i386 code calls these for 64-bit arithmetic and
 * float<->64-bit conversions. They live in libgcc.a (linked into
 * the kernel); referencing them in the export table below forces
 * the linker to keep them, and gives tcc-compiled programs the
 * exact gcc semantics. */
extern long long __divdi3(long long a, long long b);
extern long long __moddi3(long long a, long long b);
extern unsigned long long __udivdi3(unsigned long long a, unsigned long long b);
extern unsigned long long __umoddi3(unsigned long long a, unsigned long long b);
extern long long __ashldi3(long long a, int b);
extern unsigned long long __lshrdi3(unsigned long long a, int b);
extern long long __ashrdi3(long long a, int b);
extern double __floatdidf(long long a);
extern float __floatdisf(long long a);
extern double __floatundidf(unsigned long long a);
extern float __floatundisf(unsigned long long a);
extern long double __floatundixf(unsigned long long a);
extern long long __fixdfdi(double a);
extern long long __fixsfdi(float a);
extern long long __fixxfdi(long double a);
extern unsigned long long __fixunsdfdi(double a);
extern unsigned long long __fixunssfdi(float a);
extern unsigned long long __fixunsxfdi(long double a);

int tanja_export_count(void);
const char* tanja_export_name(int i);

struct tanja_export {
    const char* name;
    void* addr;
};

/* The program-visible API: anything include/tanja.h declares must
 * appear here, or programs using it will fail to load with an
 * "undefined symbol" error. */
static const struct tanja_export tanja_exports[] = {
    { "print", (void*)print },
    { "printf", (void*)printf },
    { "snprintf", (void*)snprintf },
    { "itoa", (void*)itoa },
    { "print_n", (void*)print_n },
    { "print_color", (void*)print_color },
    { "putc", (void*)putc },   /* stdio putc(int, FILE*) */
    { "console_putc", (void*)console_putc },
    { "putc_color", (void*)putc_color },
    { "putchar", (void*)putchar },
    { "getchar", (void*)getchar },
    { "puts", (void*)puts },
    { "clear_screen", (void*)clear_screen },
    { "print_dec", (void*)print_dec },
    { "print_dec_pad", (void*)print_dec_pad },
    { "print_hex", (void*)print_hex },
    { "VGA", (void*)&VGA },
    { "cursor", (void*)&cursor },
    { "sync_cursor", (void*)sync_cursor },
    { "get_key", (void*)get_key },
    { "key_available", (void*)key_available },
    { "gfx_available", (void*)gfx_available },
    { "gfx_width", (void*)gfx_width },
    { "gfx_height", (void*)gfx_height },
    { "gfx_pitch", (void*)gfx_pitch },
    { "gfx_bpp", (void*)gfx_bpp },
    { "gfx_framebuffer", (void*)gfx_framebuffer },
    { "gfx_pixel", (void*)gfx_pixel },
    { "gfx_put_pixel", (void*)gfx_put_pixel },
    { "gfx_fill_rect", (void*)gfx_fill_rect },
    { "gfx_blit", (void*)gfx_blit },
    { "gfx_draw_text", (void*)gfx_draw_text },
    { "gfx_console_enable", (void*)gfx_console_enable },
    { "gfx_console_active", (void*)gfx_console_active },
    { "mouse_enable", (void*)mouse_enable },
    { "mouse_available", (void*)mouse_available },
    { "mouse_get", (void*)mouse_get },
    { "mouse_set_position", (void*)mouse_set_position },
    { "mouse_set_bounds", (void*)mouse_set_bounds },
    { "read_line", (void*)read_line },
    { "read_line_secret", (void*)read_line_secret },
    { "strlen", (void*)strlen },
    { "strcmp", (void*)strcmp },
    { "strncmp", (void*)strncmp },
    { "strcpy", (void*)strcpy },
    { "strncpy", (void*)strncpy },
    { "strcat", (void*)strcat },
    { "strchr", (void*)strchr },
    { "strrchr", (void*)strrchr },
    { "strstr", (void*)strstr },
    { "strcasecmp", (void*)strcasecmp },
    { "strncasecmp", (void*)strncasecmp },
    { "strlwr", (void*)strlwr },
    { "strupr", (void*)strupr },
    { "memset", (void*)memset },
    { "memcpy", (void*)memcpy },
    { "memmove", (void*)memmove },
    { "memcmp", (void*)memcmp },
    { "streq", (void*)streq },
    { "atoi", (void*)atoi },
    { "abs", (void*)abs },
    { "rand", (void*)rand },
    { "srand", (void*)srand },
    { "isdigit", (void*)isdigit },
    { "isalpha", (void*)isalpha },
    { "isalnum", (void*)isalnum },
    { "islower", (void*)islower },
    { "isupper", (void*)isupper },
    { "isspace", (void*)isspace },
    { "isxdigit", (void*)isxdigit },
    { "tolower", (void*)tolower },
    { "toupper", (void*)toupper },
    { "inb", (void*)inb },
    { "outb", (void*)outb },
    { "outw", (void*)outw },
    { "get_uptime_ms", (void*)get_uptime_ms },
    { "timer_delay_ms", (void*)timer_delay_ms },
    { "execute_command", (void*)execute_command },
    { "exec_file", (void*)exec_file },
    { "register_cmd", (void*)register_cmd },
    { "cmd_exists", (void*)cmd_exists },
    { "list_commands", (void*)list_commands },
    { "builtin_names", (void*)builtin_names },
    { "set_env", (void*)set_env },
    { "get_env", (void*)get_env },
    { "tanja_get_home", (void*)tanja_get_home },
    { "clean", (void*)clean },
    { "store_save", (void*)store_save },
    { "store_autosave", (void*)store_autosave },
    { "store_is_persistent", (void*)store_is_persistent },
    { "fs_init", (void*)fs_init },
    { "fs_seed_home", (void*)fs_seed_home },
    { "fs_create_file", (void*)fs_create_file },
    { "fs_create_directory", (void*)fs_create_directory },
    { "fs_delete_file", (void*)fs_delete_file },
    { "fs_revert_file", (void*)fs_revert_file },
    { "fs_delete_directory", (void*)fs_delete_directory },
    { "fs_delete_directory_recursive", (void*)fs_delete_directory_recursive },
    { "fs_write_file", (void*)fs_write_file },
    { "fs_read_file", (void*)fs_read_file },
    { "fs_read_file_prefix", (void*)fs_read_file_prefix },
    { "fs_read_file_range", (void*)fs_read_file_range },
    { "fs_append_file", (void*)fs_append_file },
    { "fs_prealloc_file", (void*)fs_prealloc_file },
    { "fs_write_at", (void*)fs_write_at },
    { "fs_get_file_size", (void*)fs_get_file_size },
    { "fs_file_exists", (void*)fs_file_exists },
    { "fs_directory_exists", (void*)fs_directory_exists },
    { "fs_list_directory", (void*)fs_list_directory },
    { "vfs_list_bdevs", (void*)vfs_list_bdevs },
    { "vfs_list_mounts", (void*)vfs_list_mounts },
    { "vfs_mount", (void*)vfs_mount },
    { "vfs_unmount", (void*)vfs_unmount },
    { "vfs_find_bdev", (void*)vfs_find_bdev },

    { "fs_change_directory", (void*)fs_change_directory },
    { "fs_get_current_path", (void*)fs_get_current_path },
    { "acc_cur_uid", (void*)acc_cur_uid },
    { "acc_cur_name", (void*)acc_cur_name },
    { "acc_cur_home", (void*)acc_cur_home },
    { "acc_user_count", (void*)acc_user_count },
    { "acc_user_find", (void*)acc_user_find },
    { "acc_user_name", (void*)acc_user_name },
    { "acc_user_uid", (void*)acc_user_uid },
    { "acc_user_pass", (void*)acc_user_pass },
    { "acc_user_add", (void*)acc_user_add },
    { "acc_user_del", (void*)acc_user_del },
    { "acc_user_set_name", (void*)acc_user_set_name },
    { "acc_user_set_pass", (void*)acc_user_set_pass },
    { "acc_user_set_uid", (void*)acc_user_set_uid },
    { "acc_group_count", (void*)acc_group_count },
    { "acc_group_find", (void*)acc_group_find },
    { "acc_group_name", (void*)acc_group_name },
    { "acc_group_add", (void*)acc_group_add },
    { "acc_group_del", (void*)acc_group_del },
    { "acc_group_member_count", (void*)acc_group_member_count },
    { "acc_group_is_member", (void*)acc_group_is_member },
    { "acc_group_member_add", (void*)acc_group_member_add },
    { "acc_group_member_del", (void*)acc_group_member_del },
    { "acc_group_clear_user", (void*)acc_group_clear_user },
    { "acc_session_user", (void*)acc_session_user },
    { "acc_shell_exit", (void*)acc_shell_exit },
    { "acc_hostname", (void*)acc_hostname },
    { "acc_set_hostname", (void*)acc_set_hostname },
    { "acc_chmod_recursive", (void*)acc_chmod_recursive },
    { "acc_chown_recursive", (void*)acc_chown_recursive },
    { "fs_chmod", (void*)fs_chmod },
    { "fs_chown", (void*)fs_chown },
    { "fs_get_mode", (void*)fs_get_mode },
    { "fs_get_owner", (void*)fs_get_owner },
    { "fs_cur_uid", (void*)&fs_cur_uid },
    { "fs_errno", (void*)&fs_errno },
    { "tanja_out_hook", (void*)&tanja_out_hook },
    { "tanja_hotkey_feed", (void*)&tanja_hotkey_feed },
    { "tanja_atexit", (void*)&tanja_atexit },
    { "tanja_idle_hook", (void*)&tanja_idle_hook },
    { "exec_get_depth", (void*)&exec_get_depth },
    { "kb_raw_mode", (void*)&kb_raw_mode },
    { "parse_path", (void*)parse_path },
    { "find_in_directory", (void*)find_in_directory },
    { "fs_seed_home", (void*)fs_seed_home },
    { "config_reset", (void*)config_reset },
    { "setup_wizard", (void*)setup_wizard },
    { "errno", (void*)&errno },
    /* networking (kernel/net.c) */
    { "net_get_info", (void*)net_get_info },
    { "net_dhcp", (void*)net_dhcp },
    { "net_nic_count", (void*)net_nic_count },
    { "net_nic_info", (void*)net_nic_info },
    { "net_nic_use", (void*)net_nic_use },
    { "net_set_static", (void*)net_set_static },
    { "net_ping", (void*)net_ping },
    { "net_resolve", (void*)net_resolve },
    { "net_http_get", (void*)net_http_get },
    { "net_http_save", (void*)net_http_save },
    { "net_tls_error", (void*)net_tls_error },
    { "tanja_export_count", (void*)tanja_export_count },
    { "tanja_export_name", (void*)tanja_export_name },
    /* kernel C library */
#define TANJA_LIBC_EXP(name, ret, params) { #name, (void*)name },
    TANJA_LIBC_ALL(TANJA_LIBC_EXP)
#undef TANJA_LIBC_EXP
    /* hand-declared symbols (fn-pointer returns can't go in the X-macro list) */
    { "fgets", (void*)fgets },
    { "localtime", (void*)localtime },
    { "gmtime", (void*)gmtime },
    { "localeconv", (void*)localeconv },
    { "stdin", (void*)&stdin },
    { "stdout", (void*)&stdout },
    { "stderr", (void*)&stderr },
    { "tanja_argc", (void*)&tanja_argc },
    { "tanja_argv", (void*)&tanja_argv },
    /* C11 stdatomic runtime helpers (kernel/atomic.c) */
#define TANJA_ATOMIC_EXP(name, ret, params) { #name, (void*)name },
    TANJA_ATOMIC_ALL(TANJA_ATOMIC_EXP)
#undef TANJA_ATOMIC_EXP
    /* libgcc 64-bit helpers (see the extern block above) */
    { "__divdi3", (void*)__divdi3 },
    { "__moddi3", (void*)__moddi3 },
    { "__udivdi3", (void*)__udivdi3 },
    { "__umoddi3", (void*)__umoddi3 },
    { "__ashldi3", (void*)__ashldi3 },
    { "__lshrdi3", (void*)__lshrdi3 },
    { "__ashrdi3", (void*)__ashrdi3 },
    { "__floatdidf", (void*)__floatdidf },
    { "__floatdisf", (void*)__floatdisf },
    { "__floatundidf", (void*)__floatundidf },
    { "__floatundisf", (void*)__floatundisf },
    { "__floatundixf", (void*)__floatundixf },
    { "__fixdfdi", (void*)__fixdfdi },
    { "__fixsfdi", (void*)__fixsfdi },
    { "__fixxfdi", (void*)__fixxfdi },
    { "__fixunsdfdi", (void*)__fixunsdfdi },
    { "__fixunssfdi", (void*)__fixunssfdi },
    { "__fixunsxfdi", (void*)__fixunsxfdi },
};

/* ELF32 definitions */
typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf32_Ehdr;

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} Elf32_Shdr;

typedef struct {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
} Elf32_Sym;

typedef struct {
    uint32_t r_offset;
    uint32_t r_info;
} Elf32_Rel;

#define ET_REL         1
#define ET_DYN         3
#define EM_386         3
#define ELFDATA2LSB   1
#define ELFCLASS32    1
#define ELFCLASS64    2

#define SHT_NULL       0
#define SHT_PROGBITS   1
#define SHT_SYMTAB     2
#define SHT_STRTAB     3
#define SHT_RELA       4
#define SHT_NOBITS     8
#define SHT_REL        9

#define SHF_ALLOC      0x2

#define SHN_UNDEF      0
#define SHN_ABS        0xFFF1
#define SHN_COMMON     0xFFF2

#define R_386_32       1
#define R_386_PC32     2
#define R_386_PLT32    4

/* program region */
/* Real ELF executables on x86-32 traditionally load at 0x40000000
 * (1 GiB). Nothing else in the kernel lives there, so programs get
 * the whole 16 MiB window. Loading is stack-disciplined: nested
 * loads (a program running execute_command() which loads another
 * program) each reclaim their own memory on return. */
/* Keep loaded commands close to the kernel instead of hard-coding them at
 * 0x40000000 (1 GiB). The old address meant even a tiny command required a
 * VM with more than 1 GiB of physical RAM. The linker places __kernel_end
 * after the kernel, embedded home image, and Doom blobs, so this remains safe
 * while working on genuinely small-memory machines.
 */
extern uint8_t __kernel_end;
uint32_t linux_applet_region_base(void);
uint32_t linux_applet_region_limit(void);
#define PROGRAM_GUARD  (1024u * 1024u)
#define PROGRAM_LIMIT_SIZE (128u * 1024u * 1024u)


/* export table introspection */
/* tcc uses these at COMPILE time to verify that every external
 * symbol a program references is actually provided by the kernel,
 * so a missing function is reported when compiling, not when the
 * program fails to load at run time. */
int tanja_export_count(void)
{
    return (int)(sizeof(tanja_exports) / sizeof(tanja_exports[0]));
}

const char* tanja_export_name(int i)
{
    if (i < 0 || i >= (int)(sizeof(tanja_exports) / sizeof(tanja_exports[0])))
        return 0;
    return tanja_exports[i].name;
}

static uint8_t* program_brk = 0;

static void elf_program_init(void) {
    if (!program_brk) {
        /* Applets load into the shared Linux mmap window (see
 * linux.c): that area is free while any applet runs, and
 * placing them here keeps the 1 MiB guard above the kernel
 * image free for the dynamic loader. */
        uintptr_t p = (uintptr_t)linux_applet_region_base();
        p = (p + 0xFFFFu) & ~0xFFFFu;
        program_brk = (uint8_t*)p;
    }
}

static void* tanja_export_lookup(const char* name)
{
    int i;
    for (i = 0; i < (int)(sizeof(tanja_exports) / sizeof(tanja_exports[0])); i++)
        if (strcmp(tanja_exports[i].name, name) == 0)
            return tanja_exports[i].addr;
    return 0;
}

/* When a binary needs a symbol not in the kernel, look in /lib for .o files
 * (populated by pkg from a package's lib/ folder) and load them into the
 * program region so their symbols can be used. This makes porting utilities
 * that depend on small helper libraries much easier. */
#define MAX_LOADED_LIBS 16
#define MAX_LIB_SYMS 512
typedef struct {
    const char* name;
    void* addr;
} lib_sym_t;
static lib_sym_t lib_syms[MAX_LIB_SYMS];
static int lib_sym_count = 0;
static int libs_loaded = 0;

static void* lib_sym_lookup(const char* name)
{
    int i;
    for (i = 0; i < lib_sym_count; i++)
        if (strcmp(lib_syms[i].name, name) == 0)
            return lib_syms[i].addr;
    return 0;
}

static int load_lib_from_path(const char* libpath, uint32_t* cur_brk)
{
    /* Simplified: for now we just note that full library loading would
     * place the .o sections into the program region and harvest its
     * exported symbols into lib_syms. A complete implementation would
     * reuse the section placement logic from elf_run. */
    (void)libpath; (void)cur_brk;
    return 0; /* stub - returns success for the framework */
}

static void ensure_libs_loaded(uint32_t* cur)
{
    if (libs_loaded) return;
    libs_loaded = 1;
    /* In a full version, fs_list_directory("/lib", ...) then for each *.o
     * call load_lib_from_path. The symbols become available to the main binary. */
}

int elf_is_elf32(const uint8_t* image, uint32_t size)

{
    return image && size >= 5 &&
           image[0] == 0x7F && image[1] == 'E' &&
           image[2] == 'L' && image[3] == 'F';
}

/* Round p up to the next multiple of a (a must be a power of two,
 * or 0/1 for "no alignment requirement"). */
static uint32_t align_up(uint32_t p, uint32_t a)
{
    if (a <= 1) return p;
    return (p + a - 1) & ~(a - 1);
}

int elf_run(const uint8_t* image, uint32_t size, const char* path, const char* args)
{
    elf_program_init();
    const Elf32_Ehdr* eh;
    const Elf32_Shdr* sh;
    uint32_t sec_addr[256];      /* load address of each section (0 = none) */
    uint32_t sec_size[256];
    int nsec, i;

    if (!elf_is_elf32(image, size)) {
        print("elf: not an ELF file\n");
        return -1;
    }
    eh = (const Elf32_Ehdr*)image;

    if (eh->e_ident[4] != ELFCLASS32 || eh->e_ident[5] != ELFDATA2LSB) {
        if (eh->e_ident[4] == ELFCLASS64) {
            print("elf: 64-bit binaries are not supported -\n");
            print("elf: rebuild for 32-bit: gcc -m32 -static -o <name> <src>.c\n");
        } else {
            print("elf: only little-endian ELF32 is supported\n");
        }
        return -1;
    }
    if (eh->e_type != ET_REL) {
        if (eh->e_type == ET_DYN) {
            /* the common trap: host gcc built a dynamic binary */
            print("elf: dynamically linked binaries are not supported -\n");
            print("elf: build static: gcc -m32 -static -o <name> <src>.c\n");
        } else {
            print("elf: only relocatable objects (ET_REL) are supported -\n");
            print("elf: build programs with tcc inside TanjaOS\n");
        }
        return -1;
    }
    if (eh->e_machine != EM_386) {
        print("elf: wrong machine type (need i386)\n");
        return -1;
    }
    if (eh->e_shentsize != sizeof(Elf32_Shdr) || eh->e_shoff == 0 ||
        eh->e_shnum == 0) {
        print("elf: missing section table\n");
        return -1;
    }
    nsec = eh->e_shnum;
    if (nsec > 256) {
        print("elf: too many sections\n");
        return -1;
    }
    if (eh->e_shoff + (uint32_t)nsec * sizeof(Elf32_Shdr) > size) {
        print("elf: section table out of bounds\n");
        print("elf: shoff=");
        print_hex(eh->e_shoff);
        print(" nsec=");
        print_dec(nsec);
        print(" size=");
        print_dec(size);
        print("\n");
        return -1;
    }
    sh = (const Elf32_Shdr*)(image + eh->e_shoff);

    /* pass 1: place every allocatable section in the region */
    uint8_t* save_brk = program_brk;
    uint32_t cur = (uint32_t)program_brk;

    for (i = 0; i < nsec; i++) {
        sec_addr[i] = 0;
        sec_size[i] = sh[i].sh_size;

        if (!(sh[i].sh_flags & SHF_ALLOC))
            continue;

        cur = align_up(cur, sh[i].sh_addralign ? sh[i].sh_addralign : 1);

        if (sh[i].sh_type == SHT_NOBITS) {
            /* .bss: zero the space (the region is plain RAM; nothing
 * guarantees it was ever zeroed for us). */
            uint32_t k;
            for (k = 0; k < sh[i].sh_size; k += 4) {
                if (k + 4 <= sh[i].sh_size)
                    *(uint32_t*)(cur + k) = 0;
                else
                    *(uint8_t*)(cur + k) = 0;
            }
            sec_addr[i] = cur;
            cur += sh[i].sh_size;
        } else if (sh[i].sh_size >= (256u * 1024u) &&
                   sh[i].sh_offset + sh[i].sh_size <= size) {
            /* Large data (Doom's embedded WAD). Use the file image in
 * place so we don't need another 26 MiB in the program region. */
            sec_addr[i] = (uint32_t)(image + sh[i].sh_offset);
        } else {
            if (sh[i].sh_size > 0) {
                if (sh[i].sh_offset + sh[i].sh_size > size) {
                    print("elf: section contents out of bounds\n");
                    program_brk = save_brk;
                    return -1;
                }
                memcpy((void*)cur, image + sh[i].sh_offset, sh[i].sh_size);
            }
            sec_addr[i] = cur;
            cur += sh[i].sh_size;
        }
    }

    if (cur > (uint32_t)linux_applet_region_limit()) {
        print("elf: program region exhausted\n");
        program_brk = save_brk;
        return -1;
    }
    program_brk = (uint8_t*)cur;

    /* find the symbol table and its string table */
    const Elf32_Sym* symtab = 0;
    uint32_t nsyms = 0;
    const char* symstr = 0;

    for (i = 0; i < nsec; i++) {
        if (sh[i].sh_type == SHT_SYMTAB) {
            symtab = (const Elf32_Sym*)(image + sh[i].sh_offset);
            nsyms = sh[i].sh_size / sizeof(Elf32_Sym);
            if (sh[i].sh_link < (uint32_t)nsec &&
                sh[sh[i].sh_link].sh_type == SHT_STRTAB)
                symstr = (const char*)(image + sh[sh[i].sh_link].sh_offset);
            break;
        }
    }
    if (!symtab || !symstr) {
        print("elf: no symbol table (stripped?)\n");
        program_brk = save_brk;
        return -1;
    }

    /* pass 2: apply relocations */
    uint32_t rel_ok = 1;
    for (i = 0; i < nsec && rel_ok; i++) {
        if (sh[i].sh_type != SHT_REL)
            continue;
        /* target section of this relocation group */
        uint32_t t = sh[i].sh_info;
        if (t >= (uint32_t)nsec || !sec_addr[t])
            continue;   /* relocs against a discarded/non-alloc section */

        const Elf32_Rel* rel = (const Elf32_Rel*)(image + sh[i].sh_offset);
        uint32_t nrel = sh[i].sh_size / sizeof(Elf32_Rel);

        for (uint32_t r = 0; r < nrel; r++) {
            uint32_t sym = rel[r].r_info >> 8;
            uint32_t type = rel[r].r_info & 0xFF;
            uint32_t place = sec_addr[t] + rel[r].r_offset;
            uint32_t S;
            int32_t  A;

            if (rel[r].r_offset >= sh[t].sh_size) {
                print("elf: relocation offset out of range\n");
                rel_ok = 0;
                break;
            }

            if (sym >= nsyms) {
                print("elf: relocation references a bad symbol index\n");
                rel_ok = 0;
                break;
            }

            if (symtab[sym].st_shndx == SHN_UNDEF) {
                /* Undefined symbol: first try kernel exports, then
                 * libraries from /lib (so packages can provide dependencies). */
                const char* nm = symstr + symtab[sym].st_name;
                void* a = tanja_export_lookup(nm);
                if (!a) {
                    ensure_libs_loaded(&cur);
                    a = lib_sym_lookup(nm);
                }
                if (!a) {
                    if ((symtab[sym].st_info >> 4) == 2) {
                        /* STB_WEAK: gcc semantics - binds to 0 */
                        S = 0;
                        goto have_S;
                    }
                    print("elf: undefined symbol: ");
                    print(nm);
                    print("\n");
                    rel_ok = 0;
                    break;
                }
                S = (uint32_t)(uintptr_t)a;
            } else if (symtab[sym].st_shndx == SHN_ABS) {
                S = symtab[sym].st_value;
            } else if (symtab[sym].st_shndx == SHN_COMMON) {
                /* -fno-common makes these impossible; refuse rather
 * than silently misbinding */
                print("elf: COMMON symbols not supported "
                      "(recompile with -fno-common)\n");
                rel_ok = 0;
                break;
            } else if (symtab[sym].st_shndx < (uint32_t)nsec) {
                uint32_t base = sec_addr[symtab[sym].st_shndx];
                if (!base) {
                    print("elf: symbol references a non-allocated section\n");
                    rel_ok = 0;
                    break;
                }
                S = base + symtab[sym].st_value;
            } else {
                print("elf: unsupported symbol section index\n");
                rel_ok = 0;
                break;
            }

        have_S:
            switch (type) {
            case R_386_32:
                A = *(int32_t*)place;
                *(uint32_t*)place = (uint32_t)(S + A);
                break;
            case R_386_PC32:
            case R_386_PLT32:
                A = *(int32_t*)place;
                *(int32_t*)place = (int32_t)(S + A - place);
                break;
            default:
                print("elf: unsupported relocation type ");
                print_dec(type);
                print("\n");
                rel_ok = 0;
                break;
            }
            if (!rel_ok) break;
        }
    }

    /* find the entry point */
    uint32_t entry = 0;
    for (i = 0; i < (int)nsyms; i++) {
        const char* nm = symstr + symtab[i].st_name;
        if (nm[0] == 'm' && nm[1] == 'a' && nm[2] == 'i' && nm[3] == 'n' &&
            nm[4] == 0 && symtab[i].st_shndx != SHN_UNDEF) {
            uint32_t base = (symtab[i].st_shndx == SHN_ABS)
                                ? 0
                                : sec_addr[symtab[i].st_shndx];
            entry = base + symtab[i].st_value;
            break;
        }
    }

    if (!rel_ok || !entry) {
        if (rel_ok)
            print("elf: no 'main' symbol in program\n");
        program_brk = save_brk;
        return -1;
    }

    /* run it */
    {
        /* Build argc/argv for programs that want them (argv[0] is
 * the program path; also exported as tanja_argc/argv). */
        tanja_setargs(path, args);

        /* exit() support: longjmp back here. The buffer is saved
 * and restored so nested programs (a program running
 * execute_command) unwind to their OWN elf_run. */
        int save_active = tanja_exit_active;
        int save_jmp[5];
        uint16_t save_color = con_color;
        /* Console and mouse belong to the shell: a program may switch them
 * (gfxdemo draws straight on the framebuffer), so remember how they
 * were and put them back however the program leaves. */
        int save_con = gfx_console_active();
        int save_mouse = mouse_available();
        memcpy(save_jmp, tanja_exit_jmp, sizeof save_jmp);
        tanja_exit_active = 1;
        /* Everything this program prints (it calls the kernel's print/
 * printf/putchar exports) is light grey, so applet output is
 * distinct from the white kernel log. Restored on every way out:
 * normal return, exit(), fault or Ctrl+C (both longjmp to here). */
        con_color = VGA_USER_COLOR;
        if (__builtin_setjmp(tanja_exit_jmp)) {
            /* exit(code) was called */
        } else {
            ((void(*)(const char*))entry)(args ? args : "");
        }
        con_color = save_color;
        memcpy(tanja_exit_jmp, save_jmp, sizeof save_jmp);
        tanja_exit_active = save_active;
        if (!tanja_exit_active) {           /* the outermost program is gone: its hooks must not outlive it */
            tanja_out_hook = 0;
            tanja_idle_hook = 0;
        }
        /* Restore the shell's screen before flushing the log, so lines held
 * during the program land on a visible console. */
        if (gfx_console_active() != save_con) gfx_console_enable(save_con);
        if (mouse_available() != save_mouse) mouse_enable(save_mouse);
        if (!tanja_exit_active) klog_flush();       /* the shell is back: show the log lines that were held */
        kb_raw_mode = 0;          /* keyboard belongs to the shell again */
        tanja_run_atexit();
    }

    /* Stack discipline: the program's memory is dead once it returns
 * (all persistent state lives in the filesystem), so nested
 * program loads can reuse the same region. */
    program_brk = save_brk;
    tanja_vt_unwind();            /* Ctrl+Alt+F3 pending: unwind the next program out, or jump to init */
    return 0;
}
