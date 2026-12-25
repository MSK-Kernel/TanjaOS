#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "../include/fs.h"
#include "../include/store.h"
#include "../include/idt.h"
#include "../include/multiboot.h"
#include "../include/utf8.h"
#include "../include/gfx.h"
#include "../include/mouse.h"

// VGA CONSTANTS

/* Console text attributes.
 *
 * Kernel boot/log/shell text is bright white; text produced by user
 * programs (Linux binaries writing to fd 1/2 and /bin applets) is light
 * grey, so it is obvious at a glance which side of the fence a line came
 * from. Network ("Internet") logging is the single exception: the kernel
 * emits those lines in light grey too (see net_log() in net.c).
 *
 * con_color is the attribute the console uses for ordinary text right
 * now; whoever is printing swaps it around its own output. It defaults to
 * light grey: the shell prompt, typed commands, login/setup prompts, shell
 * errors and user program output are all light grey.
 *
 * The only white on screen is the kernel's own log: boot_log() lines are
 * drawn in con_log_color, which defaults to white. Network ("Internet")
 * logging is the one exception - net_log() in net.c swaps con_log_color to
 * light grey for its lines. Kernel panics and real kernel fault dumps
 * force white as well. */
#define VGA_COLOR (0x0F << 8)          /* kernel log text: white        */
#define VGA_USER_COLOR (0x07 << 8)     /* everything else: light grey   */
#define VGA_WIDTH 80
#define VGA_HEIGHT 25

uint16_t* VGA = (uint16_t*)0xB8000;
int cursor = 0;
uint16_t con_color = VGA_USER_COLOR;      /* default text attribute      */
uint16_t con_log_color = VGA_COLOR;       /* boot_log() line attribute   */
/* The attribute of the last character the console drew. The hardware text
 * cursor has no colour of its own: it is drawn in the foreground colour of
 * the cell it sits on, so sync_cursor() gives the empty cell under it this
 * colour - the cursor always matches the text printed just before it. */
static uint16_t last_text_attr = VGA_USER_COLOR;

// FPU INIT

// Loaded ELF32 programs can use float/double via x87 FPU
// instructions (fld/fadd/fstp/etc). The FPU is present on any CPU
// this kernel targets, but its control state isn't guaranteed sane
// coming out of reset/bootloader handoff: EM (CR0 bit 2) must be
// clear so FPU opcodes execute natively instead of faulting, MP
// (CR0 bit 1) should be set per the standard convention, and FNINIT
// resets the FPU to a clean state (empty stack, all exceptions
// masked, default control word) so a stray uninitialized FPU state
// can't corrupt the first floating-point program that runs.
static inline void fpu_init(void) {
    uint32_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1u << 2); // clear EM
    cr0 |= (1u << 1);  // set MP
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile("fninit");
    /* SSE/SSE2 for Linux binaries (glibc's IFUNC-optimized string and
 * math functions use them): without CR4.OSFXSR every SSE insn
 * raises #UD. OSXMMEXCPT lets #XM (SIMD FP exceptions) reach the
 * handler instead of aborting. */
    {
        uint32_t cr4;
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= (1u << 9) | (1u << 10);   /* OSFXSR | OSXMMEXCPT */
        __asm__ volatile("mov %0, %%cr4" :: "r"(cr4));
        __asm__ volatile("emms");
        {
            /* default MXCSR: all exception masks on */
            static uint32_t mxcsr_init = 0x1F80;
            __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr_init));
        }
    }
}

// GLOBAL VARIABLES

uint32_t boot_ticks = 0;

typedef struct Command {
    char name[32];
    void (*func)(char* args);
    struct Command* next;
} Command;

Command* cmd_table = 0;
int cmd_count = 0;

#define CMD_POOL_SIZE 128

Command cmd_pool[CMD_POOL_SIZE];
int cmd_pool_index = 0;

int caps_lock = 0;

#define KEY_UP     0x80
#define KEY_DOWN   0x81
#define KEY_LEFT   0x82
#define KEY_RIGHT  0x83
#define KEY_ENTER  0x84
#define KEY_BACKSPACE 0x85

// USER CONFIGURATION

#define MAX_USERNAME 32
#define MAX_PASSWORD 32
#define MAX_HOSTNAME 64

typedef struct {
    char username[MAX_USERNAME];
    char password[MAX_PASSWORD];
    int uid;
} user_t;

#define MAX_USERS 8

/* Supplementary groups (like /etc/group): named groups with username
 * members. A "wheel" group with members gates sudo, like real Unix:
 * while wheel is absent or empty every user may sudo (the historical
 * TanjaOS behavior); once wheel has members, only they may. */
#define MAX_GROUPS 8
#define MAX_GMEM   16

typedef struct {
    char name[MAX_USERNAME];
    int count;
    char members[MAX_GMEM][MAX_USERNAME];
} group_t;

static group_t groups[MAX_GROUPS];
static int groups_count = 0;

/* hostname + setup-done flag (the login itself lives in users[]) */
typedef struct {
    char hostname[MAX_HOSTNAME];
    int is_setup;
} user_config_t;

/* The account table. users[0] is ALWAYS root (uid 0, home /root):
 * root exists from the moment the system boots - only its password
 * is set during setup. users[1..] are the created accounts. */
/* Statically initialized so root exists even on a store-less boot
 * (config_deserialize/config_reset rebuild the table too, for
 * persistent and factory-reset boots respectively). */
static user_t users[MAX_USERS] = { { "root", {0}, 0 } };
static int users_count = 1;      /* including root */
static int next_uid = 1000;

user_config_t config = { .is_setup = 0 };

int shell_exit_flag = 0;

/* Account management
 * The account table lives in the store blob next to the filesystem
 * so it survives reboots on persistent installs. Blob format v2:
 * [0] 2 (format version; anything else = legacy)
 * [1..64] hostname (64)
 * [65] is_setup
 * [66..97] root password (32)
 * [98] users_count (incl. root)
 * then per user: username(32) + password(32) + uid(4)
 * A legacy (v1) blob carries the old single-user login; it is
 * migrated on load: that user keeps their password as uid 1000
 * and root's password starts empty, so the next boot asks for
 * one before the shell starts. */
#define CFG_VERSION 2

int streq(const char* a, const char* b);
char* strncpy(char* dst, const char* src, unsigned int n);
void store_save(void);

uint32_t config_store_size(void) {
    return 99 + (uint32_t)(MAX_USERS * (MAX_USERNAME + MAX_PASSWORD + 4))
         /* groups: count + per group (name, member count, members) */
         + 1 + (uint32_t)(MAX_GROUPS * (MAX_USERNAME + 1 + MAX_GMEM * MAX_USERNAME));
}

static int group_find(const char* name);
static int group_member_add(int gi, const char* name);
static void group_member_remove(int gi, const char* name);
static int group_has_member(int gi, const char* name);
int user_find(const char* name);

int config_serialize(uint8_t* buf, uint32_t buf_size) {
    if (!buf || buf_size < config_store_size()) return -1;
    uint32_t p = 0;
    int i, j;
    buf[p++] = CFG_VERSION;
    for (i = 0; i < MAX_HOSTNAME; i++) buf[p++] = (uint8_t)config.hostname[i];
    buf[p++] = (uint8_t)(config.is_setup ? 1 : 0);
    for (i = 0; i < MAX_PASSWORD; i++) buf[p++] = (uint8_t)users[0].password[i];
    buf[p++] = (uint8_t)users_count;
    for (i = 0; i < users_count && i < MAX_USERS; i++) {
        for (j = 0; j < MAX_USERNAME; j++) buf[p++] = (uint8_t)users[i].username[j];
        for (j = 0; j < MAX_PASSWORD; j++) buf[p++] = (uint8_t)users[i].password[j];
        buf[p++] = (uint8_t)(users[i].uid & 0xFF);
        buf[p++] = (uint8_t)((users[i].uid >> 8) & 0xFF);
        buf[p++] = (uint8_t)((users[i].uid >> 16) & 0xFF);
        buf[p++] = (uint8_t)((users[i].uid >> 24) & 0xFF);
    }
    buf[p++] = (uint8_t)groups_count;
    for (i = 0; i < groups_count && i < MAX_GROUPS; i++) {
        int k;
        for (j = 0; j < MAX_USERNAME; j++) buf[p++] = (uint8_t)groups[i].name[j];
        buf[p++] = (uint8_t)groups[i].count;
        for (j = 0; j < groups[i].count && j < MAX_GMEM; j++) {
            for (k = 0; k < MAX_USERNAME; k++)
                buf[p++] = (uint8_t)groups[i].members[j][k];
        }
    }
    return 0;
}

/* internal: blank the table, root first */
static void users_reset_table(void) {
    int i, j;
    groups_count = 0;
    for (i = 0; i < MAX_GROUPS; i++) {
        int t;
        groups[i].name[0] = 0;
        groups[i].count = 0;
        for (t = 0; t < MAX_USERNAME; t++) groups[i].members[0][t] = 0;
    }
    for (i = 0; i < MAX_USERS; i++) {
        for (j = 0; j < MAX_USERNAME; j++) users[i].username[j] = 0;
        for (j = 0; j < MAX_PASSWORD; j++) users[i].password[j] = 0;
        users[i].uid = 0;
    }
    strncpy(users[0].username, "root", MAX_USERNAME);
    users[0].uid = 0;
    users_count = 1;
    next_uid = 1000;
}

int config_deserialize(const uint8_t* buf, uint32_t buf_size) {
    if (!buf || buf_size < 2) return -1;
    int i, j;
    users_reset_table();
    if (buf[0] == CFG_VERSION) {
        if (buf_size < config_store_size()) return -1;
        uint32_t p = 1;
        for (i = 0; i < MAX_HOSTNAME; i++) config.hostname[i] = (char)buf[p++];
        config.is_setup = buf[p++] ? 1 : 0;
        for (i = 0; i < MAX_PASSWORD; i++) users[0].password[i] = (char)buf[p++];
        int cnt = buf[p++];
        if (cnt < 1 || cnt > MAX_USERS) cnt = 1;
        users_count = 1;   /* root was just loaded above */
        /* The serializer writes ALL users as records, root included:
 * record 0 IS root (whose password was already read above), so
 * skip over it before loading the regular users. The old code
 * started reading at record 0, re-creating root as a phantom
 * "root" account and dropping every real user. */
        p += MAX_USERNAME + MAX_PASSWORD + 4;
        for (i = 1; i < cnt; i++) {
            int ui = users_count;
            for (j = 0; j < MAX_USERNAME; j++) users[ui].username[j] = (char)buf[p++];
            for (j = 0; j < MAX_PASSWORD; j++) users[ui].password[j] = (char)buf[p++];
            users[ui].uid = (int)((uint32_t)buf[p]
                    | ((uint32_t)buf[p + 1] << 8)
                    | ((uint32_t)buf[p + 2] << 16)
                    | ((uint32_t)buf[p + 3] << 24));
            p += 4;
            if (users[ui].uid <= 0) users[ui].uid = 1000 + i;
            if (users[ui].uid >= next_uid) next_uid = users[ui].uid + 1;
            /* stores written by the buggy loader may carry a phantom
 * duplicate "root"; real users can never be named root, so
 * drop those records instead of resurrecting them */
            if (users[ui].username[0] && !streq(users[ui].username, "root"))
                users_count++;
        }
        /* groups follow the user records */
        {
            int gc = buf[p++];
            int gi;
            if (gc < 0 || gc > MAX_GROUPS) gc = 0;
            for (gi = 0; gi < gc; gi++) {
                char gname[MAX_USERNAME];
                int mj;
                for (mj = 0; mj < MAX_USERNAME; mj++) gname[mj] = (char)buf[p++];
                int mc = buf[p++];
                if (mc < 0 || mc > MAX_GMEM) mc = 0;
                if (gname[0] && groups_count < MAX_GROUPS
                    && group_find(gname) < 0) {
                    int dst = groups_count++;
                    for (mj = 0; mj < MAX_USERNAME; mj++)
                        groups[dst].name[mj] = gname[mj];
                    groups[dst].count = 0;
                    for (mj = 0; mj < mc; mj++) {
                        char mname[MAX_USERNAME];
                        int t;
                        for (t = 0; t < MAX_USERNAME; t++) mname[t] = (char)buf[p++];
                        /* drop members that no longer exist */
                        if (user_find(mname) >= 0)
                            group_member_add(dst, mname);
                    }
                } else {
                    /* duplicate or unusable group: skip its members */
                    p += mc * MAX_USERNAME;
                }
            }
        }
    } else {
        /* legacy v1 blob: username(32) password(32) hostname(64) is_setup */
        if (buf_size < MAX_USERNAME + MAX_PASSWORD + MAX_HOSTNAME + 1) return -1;
        uint32_t p = 0;
        char name[MAX_USERNAME], pass[MAX_PASSWORD];
        for (i = 0; i < MAX_USERNAME; i++) name[i] = (char)buf[p++];
        for (i = 0; i < MAX_PASSWORD; i++) pass[i] = (char)buf[p++];
        for (i = 0; i < MAX_HOSTNAME; i++) config.hostname[i] = (char)buf[p++];
        config.is_setup = buf[p++] ? 1 : 0;
        /* migrate the old login as a regular user, uid 1000 */
        if (name[0] && !streq(name, "root")) {
            strncpy(users[1].username, name, MAX_USERNAME);
            strncpy(users[1].password, pass, MAX_PASSWORD);
            users[1].uid = 1000;
            users_count = 2;
            next_uid = 1001;
        }
    }
    return 0;
}

// Reset the account configuration to the same state as a fresh install.
// This deliberately clears all fields and marks setup as incomplete.
void config_reset(void) {
    int i;
    for (i = 0; i < MAX_HOSTNAME; i++) config.hostname[i] = 0;
    config.is_setup = 0;
    users_reset_table();
}

/* account helpers used by the builtins and login */
int user_find(const char* name) {
    int i;
    for (i = 0; i < users_count; i++)
        if (users[i].username[0] && streq(users[i].username, name)) return i;
    return -1;
}

int user_add_full(const char* name, const char* password, int uid);

int user_add(const char* name, const char* password) {
    return user_add_full(name, password, 0);
}

int user_add_full(const char* name, const char* password, int uid) {
    int i, j;
    if (!name || !name[0] || !password) return -1;
    if (user_find(name) >= 0) return -1;
    if (users_count >= MAX_USERS) return -2;
    int idx = users_count;
    for (i = 0; i < MAX_USERNAME; i++) users[idx].username[i] = 0;
    for (i = 0; i < MAX_PASSWORD; i++) users[idx].password[i] = 0;
    for (i = 0; name[i] && i < MAX_USERNAME - 1; i++) users[idx].username[i] = name[i];
    for (i = 0; password[i] && i < MAX_PASSWORD - 1; i++) users[idx].password[i] = password[i];
    users[idx].uid = (uid > 0) ? uid : next_uid++;
    if (users[idx].uid >= next_uid) next_uid = users[idx].uid + 1;
    users_count++;
    /* home directory: /home/<name>, private to the user */
    {
        char home[80];
        int len = 0, k;
        const char* pre = "/home/";
        for (k = 0; pre[k] && len < 70; k++) home[len++] = pre[k];
        for (k = 0; name[k] && len < 78; k++) home[len++] = name[k];
        home[len] = 0;
        fs_create_home_tree(home, users[idx].uid);
    }
    store_save();
    return 0;
}

int user_del(const char* name) {
    int idx = user_find(name);
    int i, j;
    if (idx <= 0) return -1;      /* 0 = root: refuse */
    for (i = idx; i < users_count - 1; i++) {
        for (j = 0; j < MAX_USERNAME; j++) users[i].username[j] = users[i + 1].username[j];
        for (j = 0; j < MAX_PASSWORD; j++) users[i].password[j] = users[i + 1].password[j];
        users[i].uid = users[i + 1].uid;
    }
    users_count--;
    for (j = 0; j < MAX_USERNAME; j++) users[users_count].username[j] = 0;
    for (j = 0; j < MAX_PASSWORD; j++) users[users_count].password[j] = 0;
    users[users_count].uid = 0;
    /* drop the deleted account from every group */
    {
        int g;
        for (g = 0; g < groups_count; g++)
            group_member_remove(g, name);
    }
    store_save();
    return 0;
}

/* group helpers */

static int group_find(const char* name) {
    int i;
    for (i = 0; i < groups_count; i++)
        if (groups[i].name[0] && streq(groups[i].name, name)) return i;
    return -1;
}

static int group_has_member(int gi, const char* name) {
    int j;
    for (j = 0; j < groups[gi].count; j++)
        if (streq(groups[gi].members[j], name)) return 1;
    return 0;
}

/* add user to group; -1 = group full */
static int group_member_add(int gi, const char* name) {
    if (group_has_member(gi, name)) return 0;
    if (groups[gi].count >= MAX_GMEM) return -1;
    int j = 0;
    for (j = 0; j < MAX_USERNAME - 1; j++) groups[gi].members[groups[gi].count][j] = 0;
    for (j = 0; name[j] && j < MAX_USERNAME - 1; j++)
        groups[gi].members[groups[gi].count][j] = name[j];
    groups[gi].count++;
    return 0;
}

static void group_member_remove(int gi, const char* name) {
    int j, k;
    for (j = 0; j < groups[gi].count; j++) {
        if (streq(groups[gi].members[j], name)) {
            for (k = j; k < groups[gi].count - 1; k++)
                for (int t = 0; t < MAX_USERNAME; t++)
                    groups[gi].members[k][t] = groups[gi].members[k + 1][t];
            for (int t = 0; t < MAX_USERNAME; t++)
                groups[gi].members[groups[gi].count - 1][t] = 0;
            groups[gi].count--;
            return;
        }
    }
}

/* current logged-in user (for the prompt and cd's ~) */
static char cur_username[MAX_USERNAME] = "root";
static int cur_uid = 0;
static char cur_home[96] = "/root";

void tanja_get_home(char* out, int cap) {
    int i;
    for (i = 0; i < cap - 1 && cur_home[i]; i++) out[i] = cur_home[i];
    out[i] = 0;
}
const char* tanja_current_user(void) { return cur_username; }
int tanja_current_uid(void) { return cur_uid; }

// PORT I/O

void outb(uint16_t port, uint8_t val) {
    asm volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

void outw(uint16_t port, uint16_t val) {
    asm volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

void timer_init()
{
    // PIT channel 0, rate generator mode, ~1000Hz (~1ms per tick).
    // idt_init() is what actually turns these ticks into a counted
    // value via IRQ0 - this alone just sets the rate.
    outb(0x43, 0x34);

    uint16_t divisor = 1193180 / 1000; // ~1ms ticks

    outb(0x40, divisor & 0xFF);
    outb(0x40, (divisor >> 8) & 0xFF);
}

extern void (*tanja_idle_hook)(void);

void timer_delay_ms(uint32_t ms)
{
    uint32_t start = get_uptime_ms();
    uint32_t last = start;
    while (get_uptime_ms() - start < ms) {
        asm volatile("hlt"); // sleep until the next interrupt (IRQ0 wakes us every ~1ms)
        /* a windowed program waiting here (sleep, ping) keeps its desktop alive */
        if (tanja_idle_hook && get_uptime_ms() - last >= 30) {
            last = get_uptime_ms();
            tanja_idle_hook();
        }
    }
}

uint8_t inb(uint16_t port) {
    uint8_t ret;
    asm volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

// CURSOR

/* Cursor blinking. Whether the video hardware blinks the text cursor,
 * and how fast, is up to the card and the firmware - a modern board
 * blinks noticeably faster than an old laptop. Drive it from the
 * millisecond tick instead, so the rate is the same everywhere. */
int cursor_blink_on = 1;

void cursor_blink_tick(void);

static void cursor_shape_write(uint8_t start, uint8_t end, int on) {
    outb(0x3D4, 0x0A);
    outb(0x3D5, (uint8_t)(((inb(0x3D5) & 0xC0) & ~0x20) |
                          (start & 0x1F) | (on ? 0 : 0x20)));
    outb(0x3D4, 0x0B);
    outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xE0) | (end & 0x1F)));
}

void cursor_blink_tick(void) {
    /*
     * Do not software-toggle the VGA cursor. The VGA text-mode
     * controller already generates the cursor blink. Toggling its
     * disable bit from the PIT at the same time creates two competing
     * blink phases and makes the cursor appear irregular.
     *
     * Keep the hardware cursor enabled; its blink is now controlled
     * exclusively by the VGA controller.
     */
}

void sync_cursor() {
    int max = VGA_WIDTH * VGA_HEIGHT - 1;
    if (cursor < 0) cursor = 0;
    if (cursor > max) cursor = max;

    // 1. Solid block cursor, on/off per the blink phase (not on a framebuffer:
    //    there the cursor is drawn by gfx.c and no VGA registers are touched)
    if (!gfx_console_active()) {
        uint32_t fl;
        asm volatile ("pushf; pop %0; cli" : "=r"(fl));
        cursor_shape_write(0, 15, cursor_blink_on);
        if (fl & 0x200) asm volatile ("sti");
    }

    // 2. Cursor colour = colour of the text printed last (only for an empty
    //    cell: over a character the cursor already takes that character's colour)
    {
        uint16_t cell = VGA[cursor];
        if ((cell & 0xFF) == ' ' || (cell & 0xFF) == 0) {
            uint16_t want = (uint16_t)((cell & 0xF000) | (last_text_attr & 0x0F00));
            if ((cell & 0xFF00) != want) VGA[cursor] = (uint16_t)(want | ' ');
        }
    }

    // 3. Update Cursor Position
    if (gfx_console_active()) {
        gfx_console_set_cursor(cursor, cursor_blink_on, (uint8_t)((VGA[cursor] >> 8) & 0x0F));
        gfx_console_flush();
        return;
    }
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(cursor & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((cursor >> 8) & 0xFF));
}

/* Ctrl+C support: while a program runs, the timer tick sniffs the
 * keyboard (programs that never read input would otherwise be
 * unkillable). Everything typed is preserved through a small ring
 * so get_key still delivers it. Declared here, defined with the
 * keyboard code below. */
static int ctrlc_poll(void);
void print(const char* s);
extern int tanja_exit_jmp[5];
extern int tanja_exit_active;
extern volatile int tanja_vt_request;   /* Ctrl+Alt+F3 pending, see hk_feed() */
int kb_raw_mode;
/* Linux programs that bring their own line editor (busybox ash, vim...)
 * switch the terminal to no-echo via TCSETS. While that is set the
 * console must not echo too, or every typed line appears twice. */
int read_line_echo = 1;

void timer_handler()
{
    boot_ticks++;

    cursor_blink_tick();          /* fixed 500 ms on/off, every machine */

    outb(0x20, 0x20); // send EOI

    if (tanja_exit_active && !kb_raw_mode && ctrlc_poll()) {
        /* unwinds exactly like exit() / a program fault: back into
 * elf_run, which restores the program break, then the shell
 * prompt continues. Terminal output matches bash: just ^C.
 * It is shell/runtime output, not a kernel log line, so it
 * uses the console's default light grey. */
        if (!tanja_vt_request) print("^C\n");
        asm volatile ("sti");
        __builtin_longjmp((void**)tanja_exit_jmp, 1);
    }
}

void underline_cursor() {
    outb(0x3D4, 0x0A);
    outb(0x3D5, 0x0D);

    outb(0x3D4, 0x0B);
    outb(0x3D5, 0x0F);
}

// SCREEN FUNCTIONS

void scroll() {
    for (int i = 0; i < VGA_WIDTH * (VGA_HEIGHT - 1); i++)
        VGA[i] = VGA[i + VGA_WIDTH];
    for (int i = VGA_WIDTH * (VGA_HEIGHT - 1); i < VGA_WIDTH * VGA_HEIGHT; i++)
        VGA[i] = con_color | ' ';
    cursor = VGA_WIDTH * (VGA_HEIGHT - 1);
}

/* Draw a single already-decoded cell: control codes (newline,
 * backspace, tab) plus one printable character, then scroll if
 * needed. This is the raw drawing primitive both the byte
 * interface and the UTF-8 decoder below funnel into. */
/* Mirror console output to COM1 (115200 8N1) so a log can be captured, e.g. with
 * qemu -serial stdio. Silently does nothing if the machine has no UART. */
static int serial_state;                       /* 0 = untested, 1 = present, -1 = absent */
static void serial_put(char c) {
    int spins;
    if (serial_state == 0) {
        outb(0x3F9, 0x00); outb(0x3FB, 0x80); outb(0x3F8, 0x01); outb(0x3F9, 0x00);
        outb(0x3FB, 0x03); outb(0x3FA, 0xC7); outb(0x3FC, 0x0B);
        outb(0x3FF, 0xAA);
        serial_state = (inb(0x3FF) == 0xAA && inb(0x3FD) != 0xFF) ? 1 : -1;
    }
    if (serial_state < 0) return;
    if (c == '\n') serial_put('\r');
    for (spins = 0; spins < 20000 && !(inb(0x3FD) & 0x20); spins++) ;
    outb(0x3F8, (uint8_t)c);
}


/* minimal ANSI/CSI interpreter
 * Real programs speak in escape sequences: busybox ash redraws its input
 * line with ESC[J / ESC[K and cursor moves, `ls --color` emits SGR. The
 * console used to draw those bytes literally, which is where the "[J"
 * and "[1;34m" noise came from. We honour cursor motion, erase-in-line,
 * erase-in-screen and SGR colours, and swallow everything else. */
static int ansi_state;          /* 0 text, 1 after ESC, 2 inside CSI   */
static int ansi_p[8];           /* numeric parameters                  */
static int ansi_np;             /* how many parameters                 */
static int ansi_digit;          /* a parameter is being accumulated    */
static int ansi_fg = 0x0F, ansi_bg = 0x00, ansi_bold;
static int ansi_color_on;       /* SGR has changed the colour          */

/* The foreground an SGR reset ("\e[0m", "\e[39m", no parameters) returns
 * to: whatever the current default attribute is. Kernel text resets to
 * white, program text to light grey. */
static int ansi_base_fg(void) { return (con_color >> 8) & 0x0F; }

void console_ansi_reset(void) {
    ansi_state = 0; ansi_np = 0; ansi_digit = 0;
    ansi_fg = ansi_base_fg(); ansi_bg = 0x00; ansi_bold = 0; ansi_color_on = 0;
}

static uint16_t ansi_attr(void) {
    int fg = ansi_fg & 0x0F;
    if (ansi_bold) fg |= 0x08;
    return (uint16_t)(((ansi_bg & 0x0F) << 4 | fg) << 8);
}

static void ansi_erase(int from, int to) {
    if (from < 0) from = 0;
    if (to > VGA_WIDTH * VGA_HEIGHT) to = VGA_WIDTH * VGA_HEIGHT;
    for (int i = from; i < to; i++) VGA[i] = con_color | ' ';
}

static void ansi_sgr(void) {
    int i, n = ansi_np;
    if (!n) { ansi_color_on = 0; return; }
    for (i = 0; i < n; i++) {
        int v = ansi_p[i];
        if (v == 0)      { ansi_fg = ansi_base_fg(); ansi_bg = 0; ansi_bold = 0; ansi_color_on = 0; }
        else if (v == 1) { ansi_bold = 1; ansi_color_on = 1; }
        else if (v == 22) ansi_bold = 0;
        else if (v >= 30 && v <= 37) { ansi_fg = v - 30; ansi_color_on = 1; }
        else if (v >= 90 && v <= 97) { ansi_fg = v - 90 + 8; ansi_color_on = 1; }
        else if (v == 39) ansi_fg = ansi_base_fg();
        else if (v >= 40 && v <= 47) { ansi_bg = v - 40; ansi_color_on = 1; }
        else if (v == 49) ansi_bg = 0;
    }
}

static void ansi_csi(char final) {
    int n0 = ansi_p[0] ? ansi_p[0] : 1;
    int n1 = ansi_p[1] ? ansi_p[1] : 1;
    int row, col;

    switch (final) {
    case 'A': cursor -= n0 * VGA_WIDTH; if (cursor < 0) cursor = 0; break;
    case 'B': cursor += n0 * VGA_WIDTH;
              if (cursor >= VGA_WIDTH * VGA_HEIGHT) cursor = VGA_WIDTH * VGA_HEIGHT - 1;
              break;
    case 'C': col = cursor % VGA_WIDTH + n0; if (col > VGA_WIDTH - 1) col = VGA_WIDTH - 1;
              cursor = cursor - cursor % VGA_WIDTH + col; break;
    case 'D': col = cursor % VGA_WIDTH - n0; if (col < 0) col = 0;
              cursor = cursor - cursor % VGA_WIDTH + col; break;
    case 'E': cursor = cursor - cursor % VGA_WIDTH + n0 * VGA_WIDTH; break;
    case 'F': cursor = cursor - cursor % VGA_WIDTH - n0 * VGA_WIDTH;
              if (cursor < 0) cursor = 0; break;
    case 'G': col = n0 - 1; if (col < 0) col = 0; if (col > VGA_WIDTH - 1) col = VGA_WIDTH - 1;
              cursor = cursor - cursor % VGA_WIDTH + col; break;
    case 'H': case 'f':
        row = n0 - 1; col = n1 - 1;
        if (row < 0) row = 0; if (row > VGA_HEIGHT - 1) row = VGA_HEIGHT - 1;
        if (col < 0) col = 0; if (col > VGA_WIDTH - 1) col = VGA_WIDTH - 1;
        cursor = row * VGA_WIDTH + col;
        break;
    case 'J':
        if (ansi_p[0] == 2) ansi_erase(0, VGA_WIDTH * VGA_HEIGHT);
        else if (ansi_p[0] == 1) ansi_erase(0, cursor + 1);
        else ansi_erase(cursor, VGA_WIDTH * VGA_HEIGHT);
        break;
    case 'K':
        if (ansi_p[0] == 2) ansi_erase(cursor - cursor % VGA_WIDTH,
                                       cursor - cursor % VGA_WIDTH + VGA_WIDTH);
        else if (ansi_p[0] == 1) ansi_erase(cursor - cursor % VGA_WIDTH, cursor + 1);
        else ansi_erase(cursor, cursor - cursor % VGA_WIDTH + VGA_WIDTH);
        break;
    case 'm': ansi_sgr(); break;
    default: break;                     /* h/l/H-mode and the rest: ignore */
    }
    ansi_np = 0; ansi_digit = 0;
}

/* returns 1 if the byte was consumed as part of an escape sequence */
static int ansi_feed(char c) {
    if (ansi_state == 0) {
        if (c == 27) { ansi_state = 1; return 1; }
        return 0;
    }
    if (ansi_state == 1) {
        if (c == '[') { ansi_state = 2; ansi_np = 0; ansi_digit = 0;
                        ansi_p[0] = ansi_p[1] = ansi_p[2] = ansi_p[3] = 0; return 1; }
        if (c == ']') { ansi_state = 3; return 1; }     /* OSC: skip to BEL */
        ansi_state = 0;
        return 1;
    }
    if (ansi_state == 3) {                              /* inside OSC */
        if (c == 7 || c == 27) ansi_state = 0;
        return 1;
    }
    /* CSI: parameters, then a final byte in 0x40..0x7E */
    if (c >= '0' && c <= '9') {
        if (ansi_np < 8) {
            ansi_p[ansi_np] = ansi_p[ansi_np] * 10 + (c - '0');
            ansi_digit = 1;
        }
        return 1;
    }
    if (c == ';') { if (ansi_np < 7) ansi_np++; ansi_digit = 0; return 1; }
    if (c == '?' || c == '>' || c == '=' || c == '!') return 1;  /* private */
    if (c >= 0x40 && c <= 0x7E) {
        if (ansi_digit || ansi_np) ansi_np++;
        ansi_state = 0;
        ansi_csi(c);
        return 1;
    }
    ansi_state = 0;                       /* malformed: drop it */
    return 1;
}

/* When non-NULL, every console character (after UTF-8 and ANSI decoding) goes
 * here instead of the screen.  A windowed program (the nanox Terminal) sets it
 * around execute_command() to capture a command's output. */
void (*tanja_out_hook)(char c);

static void putc_draw(char c, uint16_t color) {
    serial_put(c);
    if (ansi_feed(c))
        return;                       /* escape sequence, not text */
    if (tanja_out_hook) {
        tanja_out_hook(c);
        return;
    }
    if (ansi_color_on)
        color = ansi_attr();
    if (c == '\n') {
        cursor = ((cursor / VGA_WIDTH) + 1) * VGA_WIDTH;
    } else if (c == '\b') {
        if (cursor > 0) {
            cursor--;
            VGA[cursor] = color | ' ';
        }
    } else if (c == '\t') {
        // Advance to the next multiple-of-4 column. TanjaOS uses
        // four-column tabs consistently with the editor.
        // Nothing is drawn for the tab itself -
        // previously this fell through every branch below (tab is
        // 0x09, less than ' ' at 0x20) and was silently dropped:
        // not printed, cursor not advanced, as if it never existed.
        int col = cursor % VGA_WIDTH;
        int next = (col / 4 + 1) * 4;
        if (next > VGA_WIDTH) next = VGA_WIDTH;
        cursor += (next - col);
    } else if (c >= ' ') {
        VGA[cursor] = color | (uint8_t)c;
        last_text_attr = color;
        cursor++;
    }
    if (cursor >= VGA_WIDTH * VGA_HEIGHT) scroll();
}

/* One shared UTF-8 decoder for the whole console stream so that
 * sequences are tracked correctly even when output alternates
 * between console_putc(), print() and print_n() (e.g. cat piped output).
 *
 * Why: the VGA console only has CP437 glyphs, so printing UTF-8
 * one raw byte at a time showed punctuation like “ ” — as two or
 * three jumbled characters. Now a full sequence is decoded and
 * drawn as a single ASCII cell: quotes become ", dashes become -,
 * ʼ becomes ', and anything unmappable becomes '?'. Bytes that
 * are not valid UTF-8 (e.g. binary junk) still draw raw, exactly
 * like the old byte-oriented behavior. */
static utf8_feed_t console_utf8 = {{0, 0, 0, 0}, 0, 0};

static void console_feed(char c, uint16_t color) {
    uint32_t cp;
    int r = utf8_feed(&console_utf8, (unsigned char)c, &cp);
    char cell;

    if (r == 0)
        return;                       /* mid-sequence, nothing to draw yet */
    if (r == 2) {
        putc_draw(c, color);          /* not UTF-8: old raw behavior */
        return;
    }
    cell = utf8_to_cell(cp);
    if (cell)
        putc_draw(cell, color);
    else
        putc_draw('?', color);        /* valid UTF-8, no CP437 glyph */
}

void putc_color(char c, uint16_t color) {
    console_feed(c, color);
    sync_cursor();
}

void console_putc(char c) {
    putc_color(c, con_color);
}

/* ISO C-style console functions exposed to TanjaOS C programs. */
int get_key(void);
int putchar(int c) { console_putc((char)c); return c; }
int getchar(void) { return get_key(); }
int puts(const char* s) { if (s) { while (*s) console_putc(*s++); } console_putc('\n'); return 0; }

void print(const char* s) {
    if (!s) return;
    while (*s) console_putc(*s++);
}

/* Fast bulk console output. Unlike print()/console_putc(), this only updates the
 * hardware cursor once for the whole chunk. Commands such as cat can use
 * this to avoid one sync_cursor() call per byte. */
void print_n(const char* s, uint32_t len) {
    if (!s || len == 0) return;

    /* Fast bulk console output: decode UTF-8 (via the shared
 * console decoder, same as putc/print) but only update the
 * hardware cursor once for the whole chunk. */
    for (uint32_t i = 0; i < len; i++)
        console_feed(s[i], con_color);

    sync_cursor();
}

char* itoa(int value, char* buf, int base);
char* strupr(char* s);

/* printf/scanf and the rest of the C library now live in kernel/libc.c */

void print_color(const char* s, uint16_t color) {
    if (!s) return;
    while (*s) putc_color(*s++, color);
}

void clear_screen() {
    for (int i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++)
        VGA[i] = con_color | ' ';
    cursor = 0;
    sync_cursor();
}

// NUMBER PRINTING

void print_hex(uint32_t n) {
    char hex_chars[] = "0123456789ABCDEF";
    char buffer[11];
    buffer[0] = '0'; buffer[1] = 'x'; buffer[10] = 0;
    for (int i = 9; i >= 2; i--) { buffer[i] = hex_chars[n & 0xF]; n >>= 4; }
    print(buffer);
}

void print_dec(uint32_t n) {
    if (n == 0) { console_putc('0'); return; }
    char buffer[11]; int pos = 10; buffer[pos] = 0;
    while (n > 0 && pos > 0) { pos--; buffer[pos] = '0' + (n % 10); n /= 10; }
    print(&buffer[pos]);
}

extern int snprintf(char* str, size_t size, const char* fmt, ...);
void klog_emit(const char* text, int stamped, uint16_t color);

void boot_log(const char* msg)
{
    /* Kernel log lines are the only white text on screen; net.c's net_log()
     * temporarily switches con_log_color to light grey so "Internet" logging
     * stands out. */
    klog_emit(msg, 1, con_log_color);
}

void print_dec_pad(uint32_t n, int width) {
    char buffer[11]; int pos = 10; buffer[pos] = 0;
    if (n == 0) buffer[--pos] = '0';
    while (n > 0 && pos > 0) { pos--; buffer[pos] = '0' + (n % 10); n /= 10; }
    int len = 10 - pos;
    for (int i = 0; i < width - len; i++) console_putc(' ');
    print(&buffer[pos]);
}

// KEYBOARD

int shift = 0;
int ctrl = 0;

/* Programs that need the RAW PS/2 stream (Doom polls 0x60/0x64
 * directly for key-up events and mouse packets) set this; while it is
 * on, the timer's Ctrl+C sniffing leaves the controller alone so the
 * program sees every byte. elf_run clears it when the program ends. */
/* defined above, next to the timer handler */

char keymap[128] = {
    0,27,'1','2','3','4','5','6','7','8','9','0','-','=',
    8,9,'q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0,'a','s','d','f','g','h','j','k','l',';','\'','`',
    0,'\\','z','x','c','v','b','n','m',',','.','/',
    0,'*',0,' '
};

char keymap_shift[128] = {
    0,27,'!','@','#','$','%','^','&','*','(',')','_','+',
    8,9,'Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0,'A','S','D','F','G','H','J','K','L',':','"','~',
    0,'|','Z','X','C','V','B','N','M','<','>','?',
    0,'*',0,' '
};

char keymap_caps[128] = {
    0,27,'1','2','3','4','5','6','7','8','9','0','-','=',
    8,9,'Q','W','E','R','T','Y','U','I','O','P','[',']','\n',
    0,'A','S','D','F','G','H','J','K','L',';','\'','`',
    0,'\\','Z','X','C','V','B','N','M',',','.','/',
    0,'*',0,' '
};

/* Keyboard ring + Ctrl+C sniff (timer context)
 * The timer tick consumes waiting scancodes while a program runs
 * (see ctrlc_poll); they land here and get_key drains this ring
 * BEFORE touching the ports, so nothing typed is lost. */
#define KB_RING 64
static uint8_t kb_ring[KB_RING];
static volatile int kb_head = 0, kb_tail = 0;

static int kb_ring_count(void) {
    return (kb_head - kb_tail + KB_RING) % KB_RING;
}
static void kb_ring_push(uint8_t sc) {
    if (kb_ring_count() < KB_RING) {   /* full: drop newest, beats
 * corrupting old input */
        kb_ring[kb_head] = sc;
        kb_head = (kb_head + 1) % KB_RING;
    }
}
static int kb_ring_pop(uint8_t* out) {
    if (!kb_ring_count()) return 0;
    *out = kb_ring[kb_tail];
    kb_tail = (kb_tail + 1) % KB_RING;
    return 1;
}

/* Ctrl+Alt+F3 goes to a fresh login, then the shell, from anywhere: the shell
 * prompt, a running program (nanox, DOOM, vi), a nested program, or an idle
 * machine.  Every scancode that is read from the keyboard controller goes
 * through hk_feed(), the kernel's own readers directly and programs that read
 * the controller themselves through the exported tanja_hotkey_feed().  A
 * running program is unwound like exit() (elf_run restores the console,
 * mouse and keyboard mode, then keeps unwinding outward through nested
 * programs); with nothing running the jump goes straight to run_init(). */
volatile int tanja_vt_request;
static void* vt_jmp[5];
static int vt_armed;
static int hk_ctrl, hk_alt, hk_f3_down;

static int hk_feed(uint8_t sc) {
    switch (sc) {
    case 0x1D: hk_ctrl = 1; break;
    case 0x9D: hk_ctrl = 0; break;
    case 0x38: hk_alt = 1; break;
    case 0xB8: hk_alt = 0; break;
    case 0xBD: hk_f3_down = 0; break;
    case 0x3D:
        if (hk_ctrl && hk_alt && !hk_f3_down) { hk_f3_down = 1; return 1; }
        break;
    }
    return 0;
}

static void vt_jump(void) {
    if (!vt_armed) { tanja_vt_request = 0; return; }
    asm volatile ("sti");
    __builtin_longjmp(vt_jmp, 1);
}

static void vt_trigger(void) {
    tanja_vt_request = 1;
    if (tanja_exit_active) {
        asm volatile ("sti");
        __builtin_longjmp((void**)tanja_exit_jmp, 1);
    }
    vt_jump();
}

void tanja_hotkey_feed(uint8_t sc) {
    if (hk_feed(sc)) vt_trigger();
}

/* called by elf_run after a program has been cleaned up: keep unwinding */
void tanja_vt_unwind(void) {
    if (!tanja_vt_request) return;
    if (tanja_exit_active) {
        asm volatile ("sti");
        __builtin_longjmp((void**)tanja_exit_jmp, 1);
    }
    vt_jump();
}

/* Consume waiting scancodes, keeping the shift/ctrl/caps state that
 * get_key also maintains exactly in sync, and buffering everything
 * else for get_key. Returns 1 when Ctrl+C is seen. */
static int ctrlc_poll(void) {
    int got_cc = 0;
    for (;;) {
        uint8_t st = inb(0x64), sc;
        if (!(st & 1)) break;
        sc = inb(0x60);
        if (st & 0x20) { mouse_feed(sc); continue; }       /* from the mouse, not the keyboard */
        if (hk_feed(sc)) { tanja_vt_request = 1; got_cc = 1; continue; }
        switch (sc) {
        case 0x2A: case 0x36: shift = 1; break;
        case 0xAA: case 0xB6: shift = 0; break;
        case 0x1D: ctrl = 1; break;
        case 0x9D: ctrl = 0; break;
        case 0x3A: caps_lock = !caps_lock; break;
        case 0x2E:                    /* C */
            if (ctrl) got_cc = 1;
            else kb_ring_push(sc);
            break;
        default: kb_ring_push(sc); break;   /* incl. 0xE0 prefixes */
        }
    }
    return got_cc;
}

extern void net_poll(void);

/* next raw scancode: ring first, then the ports */
static uint8_t next_scancode(void) {
    while (1) {
        uint8_t sc;
        uint8_t st;
        if (kb_ring_pop(&sc)) return sc;
        st = inb(0x64);
        if (!(st & 1)) {
            net_poll();                 /* answer ARP/ping, notice a plugged cable */
            gfx_console_idle();         /* blink the cursor on a framebuffer console */
            asm volatile ("hlt");
            continue;
        }
        sc = inb(0x60);
        if (st & 0x20) { mouse_feed(sc); continue; }        /* a mouse byte, not a key */
        if (hk_feed(sc)) vt_trigger();
        return sc;
    }
}

int get_key() {
    while (1) {
        uint8_t sc = next_scancode();
        if (sc == 0x2A || sc == 0x36) { shift = 1; continue; }
        if (sc == 0x1D) { ctrl = 1; continue; }
        if (sc == 0x9D) { ctrl = 0; continue; }
        if (sc == 0xAA || sc == 0xB6) { shift = 0; continue; }
        if (sc == 0x3A) { caps_lock = !caps_lock; continue; }
        if (sc == 0xE0) {
            uint8_t ext = next_scancode();
            if (ext == 0x48) return KEY_UP;
            if (ext == 0x50) return KEY_DOWN;
            if (ext == 0x4B) return KEY_LEFT;
            if (ext == 0x4D) return KEY_RIGHT;
            continue;
        }
        if (sc & 0x80) continue;
        if (sc >= 128) continue;
        /* Caps Lock should only flip the case of letters, not act like
 * a second shift key for symbols/numbers. So: for letter keys,
 * shift and caps_lock cancel each other out (shift while caps
 * is on types lowercase). For everything else, only shift
 * matters, exactly like caps_lock isn't pressed at all. */
        char res;
        char base = keymap[sc];
        int is_letter = (base >= 'a' && base <= 'z');
        int use_shift_map = is_letter ? (shift ^ caps_lock) : shift;
        res = use_shift_map ? keymap_shift[sc] : keymap[sc];
        if (res == 0) continue;
        if (ctrl && res >= 'a' && res <= 'z')
            return res - 'a' + 1;      /* real control codes (^A..^Z) */
        return res;
    }
}

int key_available(void)
{
    /* The timer's Ctrl+C sniff drains the controller while a program runs and
     * parks the scancodes in kb_ring (get_key drains that ring first), so a key
     * typed during a program is only visible here if the ring is checked too.
     * Without this a program polling key_available() never sees any input. */
    if (kb_ring_count()) return 1;
    for (;;) {
        uint8_t st = inb(0x64);
        if (!(st & 1)) return 0;
        if (!(st & 0x20)) return 1;
        mouse_feed(inb(0x60));          /* a mouse byte is not a key: take it out of the way */
    }
}

// STRING HELPERS

int streq(const char* a, const char* b) {
    if (!a || !b) return a == b;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

void clean(char* s) {
    if (!s) return;
    for (int i = 0; s[i]; i++)
        if (s[i] == '\n' || s[i] == '\r') s[i] = 0;
}

// INPUT

#define INPUT_BUFFER_SIZE 65536

static char input_line[INPUT_BUFFER_SIZE];

int read_line_eof = 0;

/* password masking: while set, read_line echoes one '*' per character
 * typed (and edited) instead of the real text */
static int rl_mask = 0;

/* kernel log lines
 *
 * A log line normally prints where the cursor is. Lines that arrive on their
 * own (the network code noticing a plugged-in cable while the shell waits for
 * a key) are different, they must not trample what the user is doing:
 *   - while the shell is waiting for a command, the line being typed moves
 *     below the log (prompt and typed text are redrawn, the cursor stays in
 *     the text);
 *   - while a program is running (a text editor or any other full-screen
 *     program) the line is held back, and shown when the shell is back,
 *     with the time stamp of when it really happened.
 * Everything a program logs by itself is still printed at once. */
static int rl_active = 0, rl_start = 0, rl_len = 0, rl_pos = 0;
static int rl_shell_prompt;   /* the line being read is the shell's command line */
static int rl_interrupted;    /* a log line was printed under that prompt: Enter or Ctrl+C brings it back */

#define KLOG_MAX 32
struct klog { uint32_t t; uint16_t color; uint8_t stamped; char text[180]; };
static struct klog klog_q[KLOG_MAX];
static int klog_first = 0, klog_count = 0, klog_dropped = 0;
static int klog_async_depth = 0;

void klog_async_begin(void) { klog_async_depth++; }
void klog_async_end(void) { if (klog_async_depth > 0) klog_async_depth--; }

static void klog_print_entry(const struct klog* e)
{
    uint16_t saved = con_color;
    con_color = e->color;
    if (e->stamped) {
        uint32_t ms = e->t % 1000;
        print("[ ");
        print_dec(e->t / 1000);
        print(".");
        if (ms < 100) console_putc('0');
        if (ms < 10) console_putc('0');
        print_dec(ms);
        print(" ] ");
    }
    print(e->text);
    print("\n");
    con_color = saved;
}

/* the log goes where the prompt is, the prompt and the typed text go below it */
static void klog_show_over_prompt(const struct klog* e)
{
    uint16_t saved[VGA_WIDTH];
    int row = rl_start / VGA_WIDTH;
    int plen = rl_start - row * VGA_WIDTH;
    int last_row = (rl_start + rl_len) / VGA_WIDTH;
    int i, c;

    if (last_row >= VGA_HEIGHT) last_row = VGA_HEIGHT - 1;
    for (i = 0; i < plen; i++) saved[i] = VGA[row * VGA_WIDTH + i];
    for (c = row * VGA_WIDTH; c < (last_row + 1) * VGA_WIDTH; c++) VGA[c] = (uint16_t)(con_color | ' ');

    cursor = row * VGA_WIDTH;
    klog_print_entry(e);
    if (cursor >= VGA_WIDTH * VGA_HEIGHT) { scroll(); cursor -= VGA_WIDTH; }

    for (i = 0; i < plen; i++) VGA[cursor + i] = saved[i];
    rl_start = cursor + plen;
    cursor = rl_start;
    for (i = 0; i < rl_len; i++) {
        if (cursor >= VGA_WIDTH * VGA_HEIGHT) {
            scroll();
            rl_start -= VGA_WIDTH;
            cursor = rl_start + i;
        }
        VGA[cursor] = con_color | (rl_mask ? '*' : input_line[i]);
        last_text_attr = con_color;
        cursor++;
    }
    if (rl_start + rl_pos >= VGA_WIDTH * VGA_HEIGHT) {
        scroll();
        rl_start -= VGA_WIDTH;
    }
    cursor = rl_start + rl_pos;
    sync_cursor();
}

void klog_emit(const char* text, int stamped, uint16_t color)
{
    struct klog e;
    int i;
    e.t = get_uptime_ms();
    e.color = color;
    e.stamped = (uint8_t)stamped;
    for (i = 0; text[i] && i < (int)sizeof e.text - 1; i++) e.text[i] = text[i];
    e.text[i] = 0;

    if (klog_async_depth > 0) {
        if (tanja_exit_active) {                         /* a program owns the screen: hold the line */
            struct klog* q;
            if (klog_count == KLOG_MAX) {
                klog_first = (klog_first + 1) % KLOG_MAX;
                klog_count--;
                klog_dropped++;
            }
            q = &klog_q[(klog_first + klog_count) % KLOG_MAX];
            q->t = e.t; q->color = e.color; q->stamped = e.stamped;
            for (i = 0; e.text[i]; i++) q->text[i] = e.text[i];
            q->text[i] = 0;
            klog_count++;
            return;
        }
        if (rl_active && read_line_echo) {               /* the user is at a prompt */
            if (rl_shell_prompt) {
                /* just print the line under the prompt; the prompt is not
                 * redrawn, Enter or Ctrl+C asks for a new one */
                if (cursor % VGA_WIDTH) console_putc('\n');
                klog_print_entry(&e);
                rl_interrupted = 1;
                return;
            }
            klog_show_over_prompt(&e);                   /* login prompt: keep it below the log */
            return;
        }
        if (cursor % VGA_WIDTH) console_putc('\n');      /* never in the middle of a line */
    }
    klog_print_entry(&e);
}

/* the shell is back: show what was held, each with the time it happened */
void klog_flush(void)
{
    int i;
    if (klog_count == 0 && klog_dropped == 0) return;
    if (cursor % VGA_WIDTH) console_putc('\n');
    if (klog_dropped) {
        struct klog d;
        const char* m = " earlier kernel messages were dropped";
        int n = 0, k;
        char num[12];
        int v = klog_dropped, nd = 0;
        d.t = klog_count ? klog_q[klog_first].t : get_uptime_ms();
        d.color = con_log_color;
        d.stamped = 1;
        if (v == 0) num[nd++] = '0';
        while (v > 0) { num[nd++] = (char)('0' + v % 10); v /= 10; }
        while (nd > 0) d.text[n++] = num[--nd];
        for (k = 0; m[k]; k++) d.text[n++] = m[k];
        d.text[n] = 0;
        klog_print_entry(&d);
    }
    for (i = 0; i < klog_count; i++) klog_print_entry(&klog_q[(klog_first + i) % KLOG_MAX]);
    klog_first = 0;
    klog_count = 0;
    klog_dropped = 0;
}


void read_line(char* buffer, int max_len) {
    char* line = input_line;
    int eof = 0;

    /* The editor's state lives in file-scope variables so that a kernel log line
     * arriving while the user types can move the whole line below it (see
     * klog_show_over_prompt). */
    rl_pos = 0;
    rl_len = 0;
    rl_start = cursor;
    rl_active = 1;
    rl_interrupted = 0;

    read_line_eof = 0;

    while (1) {

        int key = get_key();

        if (rl_interrupted) {
            /* a log line was printed under the prompt: the only keys that
             * mean something now are Enter and Ctrl+C, both give a fresh prompt */
            if (key == '\n' || key == KEY_ENTER || key == 3) {
                if (key == 3) { console_putc('^'); console_putc('C'); console_putc('\n'); }
                line[0] = 0;
                rl_len = 0;
                rl_interrupted = 0;
                break;
            }
            continue;
        }

        if (key == '\n' || key == KEY_ENTER) {
            console_putc('\n');
            break;
        }

        if (key == 4) { /* Ctrl-D: EOT - end of input, like a real tty */
            eof = 1;
            read_line_eof = 1;
            break;
        }

        if (key == 3) { /* Ctrl+C: cancel the line, like a real tty */
            line[0] = 0;
            rl_len = 0;
            console_putc('^');
            console_putc('C');
            console_putc('\n');
            break;
        }

        if (key == 8 || key == KEY_BACKSPACE) {

            if (rl_pos > 0) {

                for (int i = rl_pos - 1; i < rl_len - 1; i++)
                    line[i] = line[i + 1];

                rl_len--;
                rl_pos--;

                line[rl_len] = 0;

                if (!read_line_echo) continue;   /* program echoes */

                cursor = rl_start;

                for (int i = 0; i < rl_len; i++) {
                    if (cursor >= VGA_WIDTH * VGA_HEIGHT) {
                        scroll();
                        rl_start -= VGA_WIDTH;
                        cursor = rl_start + i;
                    }
                    VGA[cursor] = con_color | (rl_mask ? '*' : line[i]);
                    last_text_attr = con_color;
                    cursor++;
                }

                if (cursor < VGA_WIDTH * VGA_HEIGHT)
                    VGA[cursor] = con_color | ' ';

                cursor = rl_start + rl_pos;
                sync_cursor();
            }

            continue;
        }


        if (key == KEY_LEFT) {

            if (rl_pos > 0) {
                rl_pos--;
                cursor = rl_start + rl_pos;
                sync_cursor();
            }

            continue;
        }


        if (key == KEY_RIGHT) {

            if (rl_pos < rl_len) {
                rl_pos++;
                cursor = rl_start + rl_pos;
                sync_cursor();
            }

            continue;
        }


        if (key == KEY_UP || key == KEY_DOWN)
            continue;


        if (key >= 32 && key <= 126) {

            if (rl_len < INPUT_BUFFER_SIZE - 1) {

                for (int i = rl_len; i > rl_pos; i--)
                    line[i] = line[i - 1];

                line[rl_pos] = key;

                rl_len++;
                rl_pos++;

                line[rl_len] = 0;

                if (!read_line_echo) continue;   /* program echoes */

                cursor = rl_start;

                for (int i = 0; i < rl_len; i++) {
                    if (cursor >= VGA_WIDTH * VGA_HEIGHT) {
                        scroll();
                        rl_start -= VGA_WIDTH;
                        cursor = rl_start + i;
                    }
                    VGA[cursor] = con_color | (rl_mask ? '*' : line[i]);
                    last_text_attr = con_color;
                    cursor++;
                }

                if (rl_start + rl_pos >= VGA_WIDTH * VGA_HEIGHT) {
                    scroll();
                    rl_start -= VGA_WIDTH;
                }

                cursor = rl_start + rl_pos;
                sync_cursor();
            }
        }
    }


    rl_active = 0;

    int copy_len = rl_len;

    if (copy_len >= max_len)
        copy_len = max_len - 1;


    for (int i = 0; i < copy_len; i++)
        buffer[i] = line[i];

    buffer[copy_len] = 0;

    /* Ctrl-D marks end-of-input with a trailing '\x04' (stripped by
 * callers that care; grep uses it to stop reading stdin). */
    if (eof && copy_len < max_len - 1) {
        buffer[copy_len] = 4;
        buffer[copy_len + 1] = 0;
    }
}

/* like read_line, but every typed character echoes as '*' - used for
 * every password prompt (login, sudo, su, passwd, setup wizard) */
void read_line_secret(char* buffer, int max_len) {
    rl_mask = 1;
    read_line(buffer, max_len);
    rl_mask = 0;
}

int read_int(void) {
    char buffer[32];
    int sign = 1;
    int value = 0;
    int i = 0;

    read_line(buffer, sizeof(buffer));

    while (buffer[i] == ' ' || buffer[i] == '\t')
        i++;

    if (buffer[i] == '-') {
        sign = -1;
        i++;
    } else if (buffer[i] == '+') {
        i++;
    }

    while (buffer[i] >= '0' && buffer[i] <= '9') {
        value = value * 10 + (buffer[i] - '0');
        i++;
    }

    return value * sign;
}


int strlen(const char* s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char* a, const char* b) {
    if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
    while (*a && *b && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char* a, const char* b, unsigned int n) {
    unsigned int i = 0;
    if (n == 0) return 0;
    if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
    while (i < n && a[i] && b[i] && a[i] == b[i]) i++;
    if (i == n) return 0;
    return (unsigned char)a[i] - (unsigned char)b[i];
}

// Non-standard but ubiquitous in freestanding/embedded C (no sprintf
// available to build one out of "%d"). Converts `value` to a string in
// the given base and writes it (with a '-' sign for negative values in
// base 10 only, matching the common convention) into `buf`, which must
// be big enough - 34 bytes covers the worst case (base 2, INT_MIN, sign,
// and the null terminator). Returns buf, matching itoa's usual signature.
char* itoa(int value, char* buf, int base) {
    if (!buf) return buf;
    if (base < 2 || base > 16) { buf[0] = 0; return buf; }
    char tmp[34];
    int i = 0;
    unsigned int uval;
    int neg = (base == 10 && value < 0);
    uval = neg ? (unsigned int)(-(long)value) : (unsigned int)value;
    if (uval == 0) tmp[i++] = '0';
    while (uval) {
        int d = (int)(uval % (unsigned int)base);
        tmp[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        uval /= (unsigned int)base;
    }
    int j = 0;
    if (neg) buf[j++] = '-';
    while (i > 0) buf[j++] = tmp[--i];
    buf[j] = 0;
    return buf;
}

char* strcpy(char* dst, const char* src) {
    char* start = dst;
    if (!dst || !src) return dst;
    while ((*dst++ = *src++)) {}
    return start;
}

char* strncpy(char* dst, const char* src, unsigned int n) {
    unsigned int i = 0;
    if (!dst || !src) return dst;
    while (i < n && src[i]) { dst[i] = src[i]; i++; }
    while (i < n) dst[i++] = 0;
    return dst;
}

char* strcat(char* dst, const char* src) {
    char* start = dst;
    if (!dst || !src) return dst;
    while (*dst) dst++;
    while ((*dst++ = *src++)) {}
    return start;
}

char* strchr(const char* s, int c) {
    if (!s) return 0;
    while (*s) {
        if ((unsigned char)*s == (unsigned char)c) return (char*)s;
        s++;
    }
    return c == 0 ? (char*)s : 0;
}

char* strrchr(const char* s, int c) {
    const char* last = 0;
    if (!s) return 0;
    while (*s) {
        if ((unsigned char)*s == (unsigned char)c) last = s;
        s++;
    }
    if (c == 0) return (char*)s;
    return (char*)last;
}

char* strstr(const char* haystack, const char* needle) {
    int i, j;
    if (!haystack || !needle) return 0;
    if (!needle[0]) return (char*)haystack;
    for (i = 0; haystack[i]; i++) {
        for (j = 0; needle[j] && haystack[i + j] == needle[j]; j++) {}
        if (!needle[j]) return (char*)&haystack[i];
    }
    return 0;
}

void* memset(void* dst, int value, unsigned int count) {
    unsigned char* p = (unsigned char*)dst;
    if (!p) return dst;
    while (count-- > 0) *p++ = (unsigned char)value;
    return dst;
}

void* memcpy(void* dst, const void* src, unsigned int count) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    if (!d || !s) return dst;
    while (count-- > 0) *d++ = *s++;
    return dst;
}

void* memmove(void* dst, const void* src, unsigned int count) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    unsigned int i;
    if (!d || !s || d == s) return dst;
    if (d < s) {
        for (i = 0; i < count; i++) d[i] = s[i];
    } else {
        for (i = count; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

int memcmp(const void* a, const void* b, unsigned int count) {
    const unsigned char* x = (const unsigned char*)a;
    const unsigned char* y = (const unsigned char*)b;
    unsigned int i;
    if (!x || !y) return x == y ? 0 : (x ? 1 : -1);
    for (i = 0; i < count; i++) {
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    }
    return 0;
}

int atoi(const char* s) {
    int sign = 1, value = 0, i = 0;
    if (!s) return 0;
    while (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f' || s[i] == '\v') i++;
    if (s[i] == '-') { sign = -1; i++; }
    else if (s[i] == '+') i++;
    while (s[i] >= '0' && s[i] <= '9') {
        value = value * 10 + (s[i] - '0');
        i++;
    }
    return value * sign;
}

int abs(int n) { return n < 0 ? -n : n; }

static unsigned int c_rand_state = 1;
int rand(void) {
    c_rand_state = c_rand_state * 1103515245u + 12345u;
    return (int)((c_rand_state >> 16) & 0x7FFF);
}
void srand(unsigned int seed) { c_rand_state = seed ? seed : 1; }

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalpha(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int tolower(int c) { return isupper(c) ? c + ('a' - 'A') : c; }
int toupper(int c) { return islower(c) ? c - ('a' - 'A') : c; }

// Non-standard but extremely common (POSIX / most C libraries) - case-
// insensitive string comparison. Same shape as strcmp/strncmp above,
// just folding both sides through tolower() before comparing.
int strcasecmp(const char* a, const char* b) {
    if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char* a, const char* b, unsigned int n) {
    unsigned int i = 0;
    if (n == 0) return 0;
    if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
    while (i < n && a[i] && b[i] && tolower((unsigned char)a[i]) == tolower((unsigned char)b[i])) i++;
    if (i == n) return 0;
    return tolower((unsigned char)a[i]) - tolower((unsigned char)b[i]);
}

// Non-standard (MSVC/POSIX-ish convention, not ISO C) but widely used -
// in-place case conversion, returning the same pointer for chaining.
char* strlwr(char* s) {
    char* p = s;
    while (p && *p) { *p = (char)tolower((unsigned char)*p); p++; }
    return s;
}

char* strupr(char* s) {
    char* p = s;
    while (p && *p) { *p = (char)toupper((unsigned char)*p); p++; }
    return s;
}

// COMMAND SYSTEM

void register_cmd(const char* name, void (*func)(char* args)) {

    if (cmd_pool_index >= CMD_POOL_SIZE)
        return;

    Command* cmd = &cmd_pool[cmd_pool_index++];

    int i = 0;
    while (name[i] && i < 127) {
        cmd->name[i] = name[i];
        i++;
    }

    cmd->name[i] = 0;
    cmd->func = func;
    cmd->next = 0;


    if (cmd_table == 0) {
        cmd_table = cmd;
    } else {

        Command* current = cmd_table;

        while (current->next)
            current = current->next;

        current->next = cmd;
    }

    cmd_count++;
}

int cmd_exists(const char* name) {
    if (!name || !*name) return 0;

    Command* cmd = cmd_table;
    while (cmd) {
        if (streq(cmd->name, name)) return 1;
        cmd = cmd->next;
    }
    return 0;
}

/* Write every registered built-in command name into `out`, one per
   line ('\n'-separated).  Returns bytes written.  Used by the help
   command to merge built-ins into its unified command list. */
int builtin_names(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    int n = 0;
    Command* cmd = cmd_table;
    while (cmd) {
        int i = 0;
        while (cmd->name[i] && n + 1 < cap)
            out[n++] = cmd->name[i++];
        if (n + 1 >= cap) break;      /* out of room - stop cleanly */
        out[n++] = '\n';
        cmd = cmd->next;
    }
    out[n] = 0;
    return n;
}

void list_commands(void) {
    print("\nAvailable commands:\n\n");

    Command* cmd = cmd_table;
    int col = 0;

    while (cmd) {
        int len = 0;
        while (cmd->name[len])
            len++;

        // Wrap to next line if this command won't fit
        if (col + len + 3 >= VGA_WIDTH) {
            print("\n");
            col = 0;
        }

        print(cmd->name);
        print(" ");

        col += len + 3;

        cmd = cmd->next;
    }

    print("\n\n");
}

extern int exec_file(const char* path, const char* args);

// SHELL ENVIRONMENT VARIABLES

#define MAX_ENV_VARS 32
#define ENV_NAME_LEN 32
#define ENV_VALUE_LEN 4096

typedef struct {
    char name[ENV_NAME_LEN];
    char value[ENV_VALUE_LEN];
    int used;
} EnvVar;

static EnvVar env_vars[MAX_ENV_VARS];

// Sets (or creates) a shell variable. Used by `read` to store what the
// user typed, so a later `$NAME` in the script expands to it.
void set_env(const char* name, const char* value) {
    if (!name || !*name) return;

    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (env_vars[i].used && streq(env_vars[i].name, name)) {
            strncpy(env_vars[i].value, value ? value : "", ENV_VALUE_LEN - 1);
            env_vars[i].value[ENV_VALUE_LEN - 1] = 0;
            return;
        }
    }

    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (!env_vars[i].used) {
            env_vars[i].used = 1;
            strncpy(env_vars[i].name, name, ENV_NAME_LEN - 1);
            env_vars[i].name[ENV_NAME_LEN - 1] = 0;
            strncpy(env_vars[i].value, value ? value : "", ENV_VALUE_LEN - 1);
            env_vars[i].value[ENV_VALUE_LEN - 1] = 0;
            return;
        }
    }
    // Out of variable slots - silently drop, same spirit as running out
    // of shell memory on a real system.
}

// Unset variables expand to "" (empty string), same as a POSIX shell.
const char* get_env(const char* name) {
    if (!name || !*name) return "";
    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (env_vars[i].used && streq(env_vars[i].name, name))
            return env_vars[i].value;
    }
    return "";
}

// Expands $VAR and ${VAR} references found in `in`, writing the result
// into `out` (which must be at least outsize bytes). A '$' not followed
// by a valid identifier or '{' is copied through literally.
void expand_vars(const char* in, char* out, int outsize) {
    int oi = 0;
    if (!in) { if (outsize > 0) out[0] = 0; return; }

    while (*in && oi < outsize - 1) {
        if (*in == '$' && (isalpha((unsigned char)in[1]) || in[1] == '_')) {
            in++;
            char varname[ENV_NAME_LEN];
            int vi = 0;
            while ((isalnum((unsigned char)*in) || *in == '_') && vi < ENV_NAME_LEN - 1)
                varname[vi++] = *in++;
            varname[vi] = 0;

            const char* val = get_env(varname);
            while (*val && oi < outsize - 1) out[oi++] = *val++;
        } else if (*in == '$' && in[1] == '{') {
            in += 2;
            char varname[ENV_NAME_LEN];
            int vi = 0;
            while (*in && *in != '}' && vi < ENV_NAME_LEN - 1)
                varname[vi++] = *in++;
            varname[vi] = 0;
            if (*in == '}') in++;

            const char* val = get_env(varname);
            while (*val && oi < outsize - 1) out[oi++] = *val++;
        } else {
            out[oi++] = *in++;
        }
    }
    out[oi] = 0;
}

// SHELL WILDCARD (GLOB) EXPANSION
//
// `rm *.o`, `ls *.c`, `cat /docs/*` ... Every whitespace-separated
// argument containing a `*` is expanded at the shell level into the
// matching entries of the directory it names, alphabetically sorted
// like a POSIX shell. The command never sees the `*`; it receives
// plain file names as separate arguments.

#define GLOB_MAX_MATCHES 128   /* MAX_D + MAX_F in fs.c is 64 + 64 */
#define GLOB_NAME_LEN   256    /* matches MAX_FILENAME in fs.h */
#define GLOB_LIST_CAP   16384  /* fs_list_directory fills at most this */

static char glob_list_buf[GLOB_LIST_CAP];
static char glob_names[GLOB_MAX_MATCHES][GLOB_NAME_LEN];

/* Does `name` match `pat`? A `*` in the pattern stands for any run
 * of zero or more characters. Classic backtracking matcher: try the
 * longest run for each star, shrink it on mismatch. */
static int glob_match(const char* pat, const char* name) {
    const char *p = pat, *n = name;
    const char *star = 0, *resume = 0;
    while (*n) {
        if (*p == '*') { star = p++; resume = n; }
        else if (*p == *n) { p++; n++; }
        else if (star) { p = star + 1; n = ++resume; }
        else return 0;
    }
    while (*p == '*') p++;
    return *p == 0;
}

static int glob_name_cmp(const char* a, const char* b) {
    while (*a && *b) {
        if (*a != *b) return (*a < *b) ? -1 : 1;
        a++; b++;
    }
    if (*a == *b) return 0;
    return *a ? 1 : -1;
}

/* Expands `*` wildcards in `in`, writing the result into `out`.
 *
 * A pattern may carry a directory part ("dir/*.c", "/home/*.o"); the
 * base pattern is matched against that directory's entries. A pattern
 * that matches nothing is passed through unchanged so the command
 * reports "No such file or directory" itself, like bash. Dot-prefixed
 * names only match patterns that start with a dot, and tokens holding
 * quotes or backslashes are never expanded (the user suppressed the
 * wildcard). */
void expand_globs(const char* in, char* out, int outsize) {
    int oi = 0;
    if (!in) { if (outsize > 0) out[0] = 0; return; }
    if (outsize <= 0) return;

    const char* p = in;
    int first = 1;

    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;

        const char* tok = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        int tlen = (int)(p - tok);

        if (!first && oi < outsize - 1) out[oi++] = ' ';
        first = 0;

        int has_star = 0, quoted = 0;
        for (int i = 0; i < tlen; i++) {
            if (tok[i] == '*') has_star = 1;
            if (tok[i] == '\'' || tok[i] == '"' || tok[i] == '\\') quoted = 1;
        }

        int expanded = 0;
        if (has_star && !quoted) {
            /* split at the last '/', so "dir/*.c" lists "dir" and
 * matches "*.c"; a bare "*.c" lists the cwd. */
            int slash = -1;
            for (int i = 0; i < tlen; i++) if (tok[i] == '/') slash = i;
            int dlen = (slash < 0) ? 0 : slash + 1;
            int plen = tlen - dlen;

            if (dlen < 256 && plen < 256 && plen > 0) {
                char dirpart[256], pat[256];
                for (int i = 0; i < dlen; i++) dirpart[i] = tok[i];
                dirpart[dlen] = 0;
                for (int i = 0; i < plen; i++) pat[i] = tok[dlen + i];
                pat[plen] = 0;

                uint32_t lsize = 0;
                if (fs_list_directory(dlen ? dirpart : 0,
                                      glob_list_buf, &lsize) == 0) {
                    int count = 0;
                    char* q = glob_list_buf;
                    while (*q && count < GLOB_MAX_MATCHES) {
                        char* nl = q;
                        while (*nl && *nl != '\n') nl++;
                        int nlen = (int)(nl - q);

                        /* directories come back with a trailing '/' */
                        while (nlen > 0 && q[nlen - 1] == '/') nlen--;

                        if (nlen > 0 && nlen < GLOB_NAME_LEN) {
                            char nm[GLOB_NAME_LEN];
                            for (int i = 0; i < nlen; i++) nm[i] = q[i];
                            nm[nlen] = 0;

                            /* hidden names need a dot-prefixed pattern */
                            if (!(nm[0] == '.' && pat[0] != '.') &&
                                glob_match(pat, nm)) {
                                for (int i = 0; i <= nlen; i++)
                                    glob_names[count][i] = nm[i];
                                count++;
                            }
                        }
                        q = nl + (*nl ? 1 : 0);
                    }

                    if (count > 0) {
                        /* alphabetical, like a POSIX shell */
                        for (int a = 1; a < count; a++) {
                            char tmp[GLOB_NAME_LEN];
                            for (int k = 0; k < GLOB_NAME_LEN; k++)
                                tmp[k] = glob_names[a][k];
                            int b = a - 1;
                            while (b >= 0 &&
                                   glob_name_cmp(glob_names[b], tmp) > 0) {
                                for (int k = 0; k < GLOB_NAME_LEN; k++)
                                    glob_names[b + 1][k] = glob_names[b][k];
                                b--;
                            }
                            for (int k = 0; k < GLOB_NAME_LEN; k++)
                                glob_names[b + 1][k] = tmp[k];
                        }

                        int dlen2 = 0;
                        while (dirpart[dlen2]) dlen2++;

                        expanded = 1;
                        for (int a = 0; a < count; a++) {
                            int nlen2 = 0;
                            while (glob_names[a][nlen2]) nlen2++;
                            if (oi + dlen2 + nlen2 >= outsize - 1) break;
                            for (int k = 0; k < dlen2; k++)
                                out[oi++] = dirpart[k];
                            for (int k = 0; k < nlen2; k++)
                                out[oi++] = glob_names[a][k];
                            if (a + 1 < count && oi < outsize - 1)
                                out[oi++] = ' ';
                        }
                    }
                }
            }
        }

        if (!expanded) {
            /* no star, quoted, or nothing matched: pass it through */
            if (oi + tlen < outsize - 1) {
                for (int i = 0; i < tlen; i++) out[oi++] = tok[i];
            } else {
                break;
            }
        }
    }

    out[oi] = 0;
}

/* Linux-style execute gate: running a file requires an x bit for the
 * current user. Root follows the real Linux rule: root may execute
 * anything that has at least one x bit, but not a file with none.
 * Returns 1 (allowed) or 0 after printing the denial. */
static int exec_perm_ok(const char* path, const char* display) {
    int mode = fs_get_mode(path);
    if (mode < 0) return 1;               /* not a plain file: let exec_file report */
    int ok;
    if ((mode & 0111) == 0) ok = 0;       /* no x bit at all: nobody may run it */
    else if (fs_cur_uid == 0) ok = 1;
    else if (fs_cur_uid == fs_get_owner(path)) ok = (mode & 0100) != 0;
    else ok = (mode & 0001) != 0;         /* other (group bits unenforced) */
    if (!ok) {
        print(display);
        print(": Permission denied\n");
    }
    return ok;
}

void execute_command(const char* cmd_line) {

    while (*cmd_line == ' ')
        cmd_line++;

    if (!*cmd_line)
        return;

    char cmd_name[128];
    int i = 0;

    while (cmd_line[i] && cmd_line[i] != ' ' && i < 31) {
        cmd_name[i] = cmd_line[i];
        i++;
    }

    cmd_name[i] = 0;

    const char* args = cmd_line + i;

    while (*args == ' ')
        args++;

    // `read NAME` (or `read $NAME`) needs the literal variable name to
    // fill in, so it's the one command that opts out of $VAR expansion.
    static char expanded_args[INPUT_BUFFER_SIZE];
    static char globbed_args[INPUT_BUFFER_SIZE];
    const char* final_args = args;
    if (!streq(cmd_name, "read")) {
        expand_vars(args, expanded_args, sizeof(expanded_args));
        expand_globs(expanded_args, globbed_args, sizeof(globbed_args));
        final_args = globbed_args;
    }

    Command* cmd = cmd_table;

    while (cmd) {

        const char* a = cmd->name;
        const char* b = cmd_name;

        int match = 1;

        while (*a && *b) {
            if (*a != *b) {
                match = 0;
                break;
            }

            a++;
            b++;
        }

        if (match && *a == 0 && *b == 0) {
            cmd->func((char*)final_args);
            return;
        }

        cmd = cmd->next;
    }

    /* Not a built-in. Commands are standalone ELF32 binaries in
 * /bin (built by the Makefile from bin/*.c and embedded in the
 * kernel image). Then try /usr/bin (packages installed by pkg)
 * and /Programs - any file there (ELF32 object or shell script)
 * is runnable, which lets the user add or override commands
 * by dropping files into those directories. */
    static const char* dirs[] = { "/bin/", "/usr/bin/", "/Programs/" };
    static const char* exts[] = { "", ".o" };
    char prog_path[320];

    for (int d = 0; d < 3; d++) {
        int pl = 0;
        const char* pd = dirs[d];
        while (pd[pl]) { prog_path[pl] = pd[pl]; pl++; }
        int pi = 0;
        while (cmd_name[pi] && pl < 316) prog_path[pl++] = cmd_name[pi++];
        int base = pl;

        for (int e = 0; e < 2; e++) {
            pl = base;
            const char* pe = exts[e];
            while (*pe && pl < 319) prog_path[pl++] = *pe++;
            prog_path[pl] = 0;

            if (fs_file_exists(prog_path)) {
                if (exec_perm_ok(prog_path, cmd_name)) {
                    exec_file(prog_path, final_args);
                }
                return;
            }
        }
    }

    /* Direct file execution: if the token names an existing file,
 * run it - ELF32 objects through the program driver, text files
 * as line-per-command scripts (exactly what exec_file always
 * did for the old `exec` command). Leading './' is skipped, so
 * './test.o', 'test.o' and 'dir/test.o' all work: you just type
 * the file name. */
    {
        const char* fn = cmd_name;
        while (fn[0] == '.' && fn[1] == '/') fn += 2;
        if (fn[0] && fs_file_exists(fn)) {
            if (exec_perm_ok(fn, cmd_name)) {
                exec_file(fn, final_args);
            }
            return;
        }
    }

    print("error: Command not found: ");
    print(cmd_name);
    print("\n");
}

// SHELL

void setup_wizard() {
    print("Starting setup...\n\n");
    print("===== TanjaOS Setup =====\n");
    print("\n");

    /* root exists from boot; only its password is chosen here. This
 * runs BEFORE the account step, and also on upgraded installs
 * where the legacy config had no root password yet. */
    while (1) {
        char pw1[MAX_PASSWORD], pw2[MAX_PASSWORD];
        print("Set a root password: "); read_line_secret(pw1, MAX_PASSWORD);
        if (!pw1[0]) { print("Password cannot be empty\n"); continue; }
        print("Confirm root password: "); read_line_secret(pw2, MAX_PASSWORD);
        if (!streq(pw1, pw2)) { print("Passwords do not match\n"); continue; }
        strncpy(users[0].password, pw1, MAX_PASSWORD);
        break;
    }

    /* Creating regular users is optional and repeatable: the prompt
 * loops so as many accounts as wanted can be made during setup,
 * and only n/N (or Enter, the default) moves on. Each password
 * is confirmed like the root password above. */
    {
        char ans[8];
        while (1) {
            print("Do you want to create a user account? (y/N): ");
            read_line(ans, sizeof(ans));
            if (ans[0] == 'n' || ans[0] == 'N' || !ans[0]) break;
            if (ans[0] != 'y' && ans[0] != 'Y') {
                print("Please answer y or n.\n");
                continue;
            }
            {
                char name[MAX_USERNAME];
                /* login name */
                while (1) {
                    print("Create a login: "); read_line(name, MAX_USERNAME);
                    if (!name[0]) { print("Login cannot be empty\n"); continue; }
                    if (streq(name, "root")) { print("user 'root' already exists\n"); continue; }
                    if (user_find(name) >= 0) {
                        print("user '"); print(name); print("' already exists\n");
                        continue;
                    }
                    break;
                }
                /* password: a mismatch re-asks only the password pair
 * for this login, not the name */
                while (1) {
                    char pass[MAX_PASSWORD], conf[MAX_PASSWORD];
                    print("Create a password: "); read_line_secret(pass, MAX_PASSWORD);
                    if (!pass[0]) { print("Password cannot be empty\n"); continue; }
                    print("Confirm password: "); read_line_secret(conf, MAX_PASSWORD);
                    if (!streq(pass, conf)) { print("Passwords do not match\n"); continue; }
                    int r = user_add(name, pass);
                    if (r == -2) print("user table full\n");
                    break;
                }
            }
        }
    }

    print("Set a hostname: "); read_line(config.hostname, MAX_HOSTNAME);
    config.is_setup = 1; print("\n");
}

static void prompt_root_password(void) {
    /* upgrade path: an account table migrated from the old single-
 * user config has no root password yet. Ask for it once. */
    if (users[0].password[0]) return;
    print("\nThis system has no root password yet.\n");
    while (1) {
        char pw1[MAX_PASSWORD], pw2[MAX_PASSWORD];
        print("Set a root password: "); read_line_secret(pw1, MAX_PASSWORD);
        if (!pw1[0]) { print("Password cannot be empty\n"); continue; }
        print("Confirm root password: "); read_line_secret(pw2, MAX_PASSWORD);
        if (!streq(pw1, pw2)) { print("Passwords do not match\n"); continue; }
        strncpy(users[0].password, pw1, MAX_PASSWORD);
        break;
    }
    store_save();
}

/* record `idx` as the logged-in session user: prompt name, effective
 * uid, and home directory (~). Shared by login and su. */
static void set_session_user(int idx) {
    strncpy(cur_username, users[idx].username, MAX_USERNAME);
    cur_uid = users[idx].uid;
    fs_cur_uid = cur_uid;
    if (cur_uid == 0) {
        strncpy(cur_home, "/root", sizeof(cur_home));
    } else {
        int len = 0, i;
        const char* pre = "/home/";
        for (i = 0; pre[i] && len < 80; i++) cur_home[len++] = pre[i];
        for (i = 0; users[idx].username[i] && len < 90; i++)
            cur_home[len++] = users[idx].username[i];
        cur_home[len] = 0;
    }
}

void login_prompt() {
    char u[MAX_USERNAME], p[MAX_PASSWORD];
    while (1) {
        print(config.hostname); print(" login: "); read_line(u, MAX_USERNAME);
        int idx = user_find(u);
        /* an account with an empty password (passwd with a blank new
 * password) logs straight in, like the classic Unix behavior */
        if (idx >= 0 && users[idx].password[0] == 0) {
            set_session_user(idx);
            return;
        }
        print("Password: "); read_line_secret(p, MAX_PASSWORD);
        if (idx >= 0 && streq(p, users[idx].password)) {
            set_session_user(idx);
            return;
        }
        print("Login incorrect\n\n");
    }
}


/* tiny atoi for flag values (-u 1500) */
static int atoi_safe(const char* p) {
    int v = 0, neg = 0;
    if (!p) return 0;
    if (*p == '-') { neg = 1; p++; }
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
    return neg ? -v : v;
}

/* split a writable arg string into space/tab-separated tokens */
static int split_args(char* s, char** tv, int max) {
    int n = 0;
    while (s && *s && n < max) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        tv[n++] = s;
        while (*s && *s != ' ' && *s != '\t') s++;
        if (*s) *s++ = 0;
    }
    return n;
}

/* Account / Permission builtins
 * sudo runs one command as root; useradd/userdel/usermod manage
 * accounts (root only); chmod/chown manage file ownership. They
 * are builtins rather than /bin applets because they need the
 * kernel-internal account table and execute_command(). */
/*
 * Account API for the /bin commands.
 *
 * The account table, the group table and the session are kernel state, so
 * the commands that touch them (sudo, su, passwd, useradd/usermod/userdel,
 * groupadd/groupdel/groups, hostname, exit) live in bin/*.c and use the
 * functions below. The kernel keeps the tables and does the validating,
 * the commands keep the CLI, the prompts and the wording.
 */

int acc_cur_uid(void) { return cur_uid; }
const char* acc_cur_name(void) { return cur_username; }
const char* acc_cur_home(void) { return cur_home; }

int acc_user_count(void) { return users_count; }
int acc_user_find(const char* name) { return name ? user_find(name) : -1; }
const char* acc_user_name(int i) {
    return (i >= 0 && i < users_count) ? users[i].username : "";
}
int acc_user_uid(int i) {
    return (i >= 0 && i < users_count) ? users[i].uid : -1;
}
const char* acc_user_pass(int i) {
    return (i >= 0 && i < users_count) ? users[i].password : "";
}
int acc_user_add(const char* name, const char* pass, int uid) {
    if (!name || !pass) return -1;
    return user_add_full(name, pass, uid);
}
int acc_user_del(const char* name) { return name ? user_del(name) : -1; }

int acc_user_set_name(int i, const char* newname) {
    int j;
    if (i < 0 || i >= users_count || !newname || !newname[0]) return -1;
    if (user_find(newname) >= 0) return -2;
    for (j = 0; j < MAX_USERNAME - 1; j++) users[i].username[j] = 0;
    for (j = 0; newname[j] && j < MAX_USERNAME - 1; j++)
        users[i].username[j] = newname[j];
    users[i].username[j] = 0;
    store_save();
    return 0;
}

int acc_user_set_pass(int i, const char* pass) {
    int j;
    if (i < 0 || i >= users_count) return -1;
    for (j = 0; j < MAX_PASSWORD - 1; j++) users[i].password[j] = 0;
    if (pass) for (j = 0; pass[j] && j < MAX_PASSWORD - 1; j++)
        users[i].password[j] = pass[j];
    users[i].password[j] = 0;
    store_save();
    return 0;
}

int acc_user_set_uid(int i, int uid) {
    int old;
    if (i < 0 || i >= users_count || uid <= 0) return -1;
    old = users[i].uid;
    users[i].uid = uid;
    if (uid >= next_uid) next_uid = uid + 1;
    if (old > 0) fs_reassign_uid(old, uid);
    store_save();
    return 0;
}

int acc_group_count(void) { return groups_count; }
int acc_group_find(const char* name) { return name ? group_find(name) : -1; }
const char* acc_group_name(int gi) {
    return (gi >= 0 && gi < groups_count) ? groups[gi].name : "";
}
int acc_group_add(const char* name) {
    int i, dst;
    if (!name || !name[0]) return -1;
    if (group_find(name) >= 0) return -2;
    if (groups_count >= MAX_GROUPS) return -3;
    dst = groups_count++;
    for (i = 0; i < MAX_USERNAME - 1; i++) groups[dst].name[i] = 0;
    for (i = 0; name[i] && i < MAX_USERNAME - 1; i++) groups[dst].name[i] = name[i];
    groups[dst].count = 0;
    store_save();
    return 0;
}
int acc_group_del(int gi) {
    int k;
    if (gi < 0 || gi >= groups_count) return -1;
    for (k = gi; k < groups_count - 1; k++) groups[k] = groups[k + 1];
    groups_count--;
    groups[groups_count].name[0] = 0;
    groups[groups_count].count = 0;
    store_save();
    return 0;
}
int acc_group_member_count(int gi) {
    return (gi >= 0 && gi < groups_count) ? groups[gi].count : 0;
}
int acc_group_is_member(int gi, const char* user) {
    if (gi < 0 || gi >= groups_count || !user) return 0;
    return group_has_member(gi, user);
}
int acc_group_member_add(int gi, const char* user) {
    if (gi < 0 || gi >= groups_count || !user) return -1;
    group_member_add(gi, user);
    store_save();
    return 0;
}
int acc_group_member_del(int gi, const char* user) {
    if (gi < 0 || gi >= groups_count || !user) return -1;
    group_member_remove(gi, user);
    store_save();
    return 0;
}
int acc_group_clear_user(const char* user) {
    int gi;
    if (!user) return -1;
    for (gi = 0; gi < groups_count; gi++) group_member_remove(gi, user);
    store_save();
    return 0;
}

/* switch the session to `name` (su): becomes that account and cd's home */
int acc_session_user(const char* name) {
    int idx = user_find(name);
    if (idx < 0) return -1;
    set_session_user(idx);
    fs_cur_uid = 0;                    /* reachability check as root */
    if (fs_change_directory(cur_home) != 0) fs_change_directory("/");
    fs_cur_uid = cur_uid;
    store_save();
    return 0;
}

void acc_shell_exit(void) { shell_exit_flag = 1; }

const char* acc_hostname(void) { return config.hostname; }
int acc_set_hostname(const char* h) {
    int i = 0;
    if (!h) return -1;
    while (i < MAX_HOSTNAME - 1 && h[i] && h[i] != ' ') { config.hostname[i] = h[i]; i++; }
    config.hostname[i] = 0;
    store_save();
    return 0;
}

int acc_chmod_recursive(const char* path, int mode) { return fs_chmod_recursive(path, mode); }
int acc_chown_recursive(const char* path, int uid)   { return fs_chown_recursive(path, uid); }
void execute_command(const char* cmd_line);












/* symbolic mode clauses like +x, -x, u+x, go-rwx, a=rw, "u+x,go-w".
 * Applies each clause to `mode` (the file's current mode) and
 * returns the new mode, or -1 on a malformed spec. */


/* make sure every account has its home directory with the standard
 * folders (root's /root is seeded by fs_seed_home on every boot;
 * this covers users, e.g. a login migrated from a pre-multiuser
 * install whose /home/<name> was never created). Runs as root at
 * boot, once, after the account table is loaded. */
static void users_ensure_homes(void) {
    int i;
    for (i = 1; i < users_count; i++) {
        if (!users[i].username[0]) continue;
        char home[80];
        int len = 0, k;
        const char* pre = "/home/";
        for (k = 0; pre[k] && len < 70; k++) home[len++] = pre[k];
        for (k = 0; users[i].username[k] && len < 78; k++) home[len++] = users[i].username[k];
        home[len] = 0;
        if (!fs_directory_exists(home))
            fs_create_home_tree(home, users[i].uid);
    }
}


void print_prompt_path() {
    char cwd[256];
    fs_get_current_path(cwd);

    /* The logged-in user's home directory displays as ~ (root's
 * home is /root; everyone else's is /home/<name>). */
    int hl = 0;
    while (cur_home[hl] && hl < 95) hl++;
    int cl = 0;
    while (cwd[cl] && cl < 255) cl++;

    if (streq(cwd, cur_home)) {
        print("~");
        return;
    }
    /* e.g. cwd="/root/x" with home "/root" -> "~/x" */
    if (cl > hl && cwd[hl] == '/') {
        int match = 1, i;
        for (i = 0; i < hl; i++) if (cwd[i] != cur_home[i]) { match = 0; break; }
        if (match) {
            print("~");
            print(cwd + hl);
            return;
        }
    }
    /* Outside the home directory, show the absolute path. */
    print(cwd);
}

void shell() {
    shell_exit_flag = 0; static char buf[INPUT_BUFFER_SIZE];
    while (1) {
        print(cur_username); print("@"); print(config.hostname); print(":");
        print_prompt_path();
        /* root uses #, all other users use $. */
        if (cur_uid == 0) print("# ");
        else print("$ ");
        rl_shell_prompt = 1;
        read_line(buf, 4096);
        rl_shell_prompt = 0;
        clean(buf);
        {
            int bl = strlen(buf);
            if (bl > 0 && buf[bl - 1] == 4) {
                buf[bl - 1] = 0;
                if (buf[0] == 0) { print("exit\n"); shell_exit_flag = 1; }
            }
        }
        if (buf[0]) execute_command(buf);
        if (shell_exit_flag) { clear_screen(); break; }
    }
}

/* The login step of /init: banner, prompt, then start in the user's home
 * directory.  A login always starts there (root's is /root, everyone else's
 * /home/<name>): the filesystem persists cwd for storage, but cwd is
 * shell-session state and must not leak from a previous login or reboot. */
static void init_login(void) {
    print("The TanjaOS Project\n\n");
    login_prompt();
    fs_cur_uid = 0;                    /* home must exist / be reachable */
    if (fs_change_directory(cur_home) != 0)
        fs_change_directory("/");
    fs_cur_uid = cur_uid;
}

/* /init lists what to run after the one-time setup, one command per line:
 *     login      the login prompt
 *     shell      the shell
 *     <other>    run like a typed command, e.g. nanox
 * Blank lines and lines starting with # are ignored.  Without a /init the
 * default is "login" then "shell".  When the last command was `shell` and the
 * user logged out, init starts over from the top (back to the login prompt);
 * any other ending leaves the machine idle, so "login" alone hangs after the
 * login. */
#define INIT_MAX 16384

/* Without /init the kernel has nothing to start.  The screen is left as it is
 * (the boot log stays readable), and the reason is the first and the last line. */
static void panic_no_init(void) {
    con_color = VGA_COLOR;
    print("panic: due to: Couldn't find /init\n");
    print("/init lists what to run after setup, one command per line.\n");
    print("panic: due to: Couldn't find /init\n");
    for (;;) asm volatile("cli; hlt");
}

/* The disk this system was started from has lost its boot catalog
 * (/boot.catalog, the one its El Torito boot record points at): it is no
 * longer a bootable disk, so the kernel does not carry on. */
extern int store_boot_catalog_destroyed(void);

static void panic_no_boot_catalog(void) {
    con_color = VGA_COLOR;
    print("panic: due to: Couldn't find /boot.catalog\n");
    print("The boot catalog of this disk was removed.\nWrite the install image to the disk again to repair it.\n");
    print("panic: due to: Couldn't find /boot.catalog\n");
    for (;;) asm volatile("cli; hlt");
}

/* run /init once: returns 1 when it ended with a logged-out `shell` (start
 * over), 0 when there is nothing left to run (idle) */
static int init_pass(void) {
    static char script[INIT_MAX + 1];
    uint32_t n = 0;
    char* p;
    int last_was_shell = 0;

    fs_cur_uid = 0;                    /* /init is read as root, whoever logged out */
    if (fs_read_file_prefix("/init", script, INIT_MAX + 1, &n) != 0)
        panic_no_init();
    script[n] = 0;

    for (p = script; *p; ) {
        char* line = p;
        char* e;

        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        for (e = line + strlen(line); e > line && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'); e--) e[-1] = 0;
        if (!line[0] || line[0] == '#') continue;

        last_was_shell = 0;
        if (streq(line, "login")) {
            init_login();
        } else if (streq(line, "shell")) {
            shell();
            last_was_shell = 1;
        } else {
            execute_command(line);
        }
    }
    return last_was_shell;
}

/* back at the top level after Ctrl+Alt+F3: nothing of the old session runs */
extern void exec_reset(void);
extern void (*tanja_idle_hook)(void);

static void vt_reset_state(void) {
    exec_reset();
    tanja_idle_hook = 0;
    tanja_vt_request = 0;
    tanja_out_hook = 0;
    tanja_exit_active = 0;
    kb_raw_mode = 0;
    shift = 0; ctrl = 0;
    hk_ctrl = hk_alt = 0;
    kb_head = kb_tail = 0;
    rl_mask = 0;
    read_line_echo = 1;
    read_line_eof = 0;
    shell_exit_flag = 0;
    while (inb(0x64) & 1) { uint8_t b = inb(0x60); (void)b; }
    if (!gfx_console_active()) gfx_console_enable(1);
    clear_screen();
}

static void run_init(void) {
    for (;;) {
        vt_armed = 1;
        if (__builtin_setjmp(vt_jmp)) {
            /* Ctrl+Alt+F3: a fresh login, then the shell; when that shell
             * logs out init starts over from the top */
            vt_reset_state();
            init_login();
            shell();
            continue;
        }
        if (init_pass()) continue;

        /* nothing left to run: stay up (network, timers) but idle; still
         * reading the keyboard so Ctrl+Alt+F3 works */
        for (;;) (void)next_scancode();
    }
}

void kernel_panic_storage(const char *reason) {
    con_color = VGA_COLOR;   /* panic text is kernel log text: white */
    print("panic: due to: Disk size too small for functional TanjaOS environment\n");
    if (reason) {
        print(reason);
        print("\n");
    }
    print("Please use a larger disk next time\n");
    print("panic: due to: Disk size too small for functional TanjaOS environment\n");
    for (;;) asm volatile("cli; hlt");
}

static uint32_t boot_ram_top_bytes;   /* RAM the machine reported */

static void kernel_panic_no_bin(void) {
    /* If the pools came out tiny, RAM - not a broken install - is why /bin
       could not be restored. Say so instead of sending people to reinstall. */
    {
        extern uint32_t kernel_boot_mem_free(void);
        extern uint32_t fs_pool_bytes(void);
        if (fs_pool_bytes() < (4u * 1024u * 1024u)) {
            con_color = VGA_COLOR;
            print("panic: due to: not enough RAM to build the TanjaOS filesystem\n");
            print("This machine reports ");
            print_dec(boot_ram_top_bytes / (1024u * 1024u));
            print(" MiB of RAM, which left only ");
            print_dec(fs_pool_bytes() / (1024u * 1024u));
            print(" MiB for files after the kernel image.\n");
            print("TanjaOS needs a few MiB more than that to restore /bin.\n");
            print("Give the machine more RAM and boot again.\n");
            print("panic: due to: not enough RAM to build the TanjaOS filesystem\n");
            for (;;) asm volatile("cli; hlt");
        }
    }
    /* This is intentionally a hard boot failure, not a recovery path.
 * If /bin has been removed or emptied, TanjaOS refuses to start
 * another shell and leaves the panic message on screen. */
    con_color = VGA_COLOR;
    print("panic: due to: TanjaOS cannot boot because /bin is missing or empty\n");
    print("The command binaries are required for userspace.\n");
    print("Try reinstall TanjaOS to restore /bin.\n");
    print("panic: due to: TanjaOS cannot boot because /bin is missing or empty\n");
    for (;;) asm volatile("cli; hlt");
}

extern void net_init(void);
extern void linux_set_layout(uint32_t kernel_end, uint32_t ram_top);
extern char __kernel_end[];

/* Boot memory allocator
 *
 * The kernel used to keep every big RAM pool as a static .bss array:
 * 48 MiB file pool + 16 MiB malloc arena + a 32 MiB rename buffer.
 * Together with the kernel image and the embedded home archive that made
 * the kernel's memory footprint ~118 MB, so a machine with less RAM could
 * not even restore /bin - the "64 MB support" turned into a kernel panic
 * on 117 MiB and below.
 *
 * They are now carved out of the RAM above the kernel image at boot, sized
 * from mem_upper. Everything here is handed out once, in order, and never
 * freed: the filesystem pool first, then the malloc arena, then whatever
 * linux_set_layout() gets is the space that is left for programs.
 */

static uint32_t boot_mem_next;
static uint32_t boot_mem_top;

/* Tiny string builder so a boot_log line can carry numbers. */
static void sb_append(char* buf, int cap, int* len, const char* text) {
    while (text && *text && *len < cap - 1) buf[(*len)++] = *text++;
    buf[*len] = 0;
}

static void sb_append_dec(char* buf, int cap, int* len, uint32_t v) {
    char tmp[12];
    int i = 11;
    tmp[i] = 0;
    if (!v) tmp[--i] = '0';
    while (v && i > 0) { tmp[--i] = (char)('0' + (v % 10u)); v /= 10u; }
    sb_append(buf, cap, len, &tmp[i]);
}

void kernel_boot_mem_init(uint32_t start, uint32_t top) {
    boot_mem_next = (start + 0xFFFu) & ~0xFFFu;
    boot_mem_top  = top & ~0xFFFu;
}

void* kernel_boot_alloc(uint32_t bytes) {
    uint32_t p = (boot_mem_next + 15u) & ~15u;
    if (bytes == 0) return 0;
    if (p + bytes < p || p + bytes > boot_mem_top) return 0;
    boot_mem_next = p + bytes;
    return (void*)p;
}

uint32_t kernel_boot_mem_used_end(void) { return boot_mem_next; }
uint32_t kernel_boot_mem_free(void) {
    return (boot_mem_next < boot_mem_top) ? (boot_mem_top - boot_mem_next) : 0;
}

/* Decide how much of the free RAM each pool gets. Guarantees linux/program
   space first, then the malloc arena, and gives the rest (up to 48 MiB) to
   the filesystem. */
/* Program space gets a third of the free RAM, but never less than 16 MiB:
   the biggest applets need most of that (vi's image is ~7.7 MiB, doom's
   ~26 MiB) and linux_set_layout() carves the mmap/applet window and the
   exe/brk space out of exactly this. Starving it makes applets fail with
   "program region exhausted" while the file pool sits on RAM it cannot
   use. */
#define KB_BOOT_LX_RESERVE_MIN  (16u * 1024u * 1024u)
#define KB_BOOT_LX_RESERVE_MAX  (48u * 1024u * 1024u)
#define KB_BOOT_ARENA_MIN       (2u * 1024u * 1024u)
#define KB_BOOT_POOL_MIN        (4u * 1024u * 1024u)

static void boot_size_pools(uint32_t ram_top, uint32_t ram_total_mib) {
    extern void fs_set_pool(void* base, uint32_t bytes);
    extern uint32_t fs_pool_max_bytes(void);
    extern void malloc_set_arena(void* base, uint32_t bytes);

    boot_ram_top_bytes = ram_top;

    /* the exec and Linux staging buffers come out of the free RAM first, sized
     * from it (they used to be 12 MiB of BSS whatever the machine had) */
    {
        extern void exec_alloc_buffers(uint32_t free_bytes);
        extern void linux_alloc_scratch(uint32_t free_bytes);
        uint32_t free0 = kernel_boot_mem_free();
        exec_alloc_buffers(free0);
        linux_alloc_scratch(free0);
    }

    uint32_t free_bytes = kernel_boot_mem_free();
    /* keep a little slack below the top of RAM */
    if (free_bytes > (1u << 20)) free_bytes -= (1u << 20);
    else free_bytes = 0;

    uint32_t lx_reserve = free_bytes / 3;
    if (lx_reserve > KB_BOOT_LX_RESERVE_MAX) lx_reserve = KB_BOOT_LX_RESERVE_MAX;
    if (lx_reserve < KB_BOOT_LX_RESERVE_MIN) {
        /* Very small machine: give programs half of what is there rather
           than nothing, so a 32 MiB box still has somewhere to load /bin
           from. */
        lx_reserve = free_bytes / 2;
        if (lx_reserve > KB_BOOT_LX_RESERVE_MIN) lx_reserve = KB_BOOT_LX_RESERVE_MIN;
    }

    uint32_t rest = (free_bytes > lx_reserve) ? (free_bytes - lx_reserve) : 0;
    uint32_t arena = rest / 4;
    if (arena > (16u * 1024u * 1024u)) arena = 16u * 1024u * 1024u;
    if (arena < KB_BOOT_ARENA_MIN) arena = (rest > KB_BOOT_ARENA_MIN) ? KB_BOOT_ARENA_MIN : rest;

    uint32_t pool = (rest > arena) ? (rest - arena) : 0;
    if (pool > fs_pool_max_bytes()) pool = fs_pool_max_bytes();

    void* pool_base = kernel_boot_alloc(pool);
    fs_set_pool(pool_base, pool_base ? pool : 0);

    void* arena_base = kernel_boot_alloc(arena);
    malloc_set_arena(arena_base, arena_base ? arena : 0);

    /* Report what the machine actually got, so a 64 MiB box can see why its
       file space is smaller than a 512 MiB box's. */
    {
        extern uint32_t fs_pool_bytes(void);
        extern uint32_t malloc_arena_size(void);
        char msg[128];
        int n = 0;
        uint32_t addr_mib = ram_top / (1024u * 1024u);
        sb_append(msg, (int)sizeof(msg), &n, "Memory: RAM ");
        sb_append_dec(msg, (int)sizeof(msg), &n, ram_total_mib ? ram_total_mib : addr_mib);
        sb_append(msg, (int)sizeof(msg), &n, " MiB");
        if (ram_total_mib > addr_mib) {          /* RAM the 32-bit kernel cannot address */
            sb_append(msg, (int)sizeof(msg), &n, " (");
            sb_append_dec(msg, (int)sizeof(msg), &n, addr_mib);
            sb_append(msg, (int)sizeof(msg), &n, " MiB usable in 32-bit mode)");
        }
        sb_append(msg, (int)sizeof(msg), &n, ", file pool ");
        sb_append_dec(msg, (int)sizeof(msg), &n, fs_pool_bytes() / (1024u * 1024u));
        sb_append(msg, (int)sizeof(msg), &n, " MiB, malloc arena ");
        sb_append_dec(msg, (int)sizeof(msg), &n, malloc_arena_size() / (1024u * 1024u));
        sb_append(msg, (int)sizeof(msg), &n, " MiB");
        boot_log(msg);
    }
}

void kernel_main(uint32_t mb_magic, uint32_t mb_addr)
{
    if (mb_magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        mb_addr = multiboot2_normalize(mb_magic, mb_addr);
        mb_magic = MULTIBOOT_BOOTLOADER_MAGIC;
    }

    fpu_init(); // must run before any FPU instruction executes - JIT'd
                // TanjaOS-C programs can use float/double from their
                // very first instruction, so this has to come first.

    /* A framebuffer set up by the boot loader: run the console on it, in a RAM
     * buffer of text cells that gfx.c paints. Otherwise it is plain VGA text. */
    if (gfx_init(mb_magic, mb_addr)) {
        VGA = gfx_console_shadow();
        gfx_console_enable(1);
    } else {
        underline_cursor();
    }
    clear_screen();

    timer_init();
    idt_init(); // enables real IRQ0-driven millisecond ticks (see idt.c)

    boot_log("Kernel starting");
    if (gfx_available()) {
        char gl[80];
        snprintf(gl, sizeof gl, "Graphics: %ux%u, %u bpp framebuffer at 0x%x",
                 gfx_width(), gfx_height(), gfx_bpp(), (unsigned)(uintptr_t)gfx_framebuffer());
        boot_log(gl);
    }

    /* Size the Linux compat regions (ld.so, mmap, PIE exe, stack) to the
 * actual RAM of this machine. mem_lower + mem_upper only describes the
 * contiguous block above 1 MiB, so it stops at the chipset's PCI/MMIO
 * hole (~3 GiB on a 4 GiB machine) and cannot see anything above 4 GiB.
 * The memory map tells the whole truth: it gives the installed size, and
 * the highest usable address below 4 GiB - all a 32-bit kernel can use. */
    {
        uint32_t ram_top = 128u << 20;      /* fallback: no multiboot info */
        uint32_t ram_total_mib = 0;
        if (mb_magic == MULTIBOOT_BOOTLOADER_MAGIC && mb_addr) {
            multiboot_info_t* mbi = (multiboot_info_t*)mb_addr;
            uint32_t map_top = 0;
            uint64_t map_total = 0;
            int have_map = 0;
            if ((mbi->flags & MULTIBOOT_FLAG_MMAP) && mbi->mmap_addr && mbi->mmap_length) {
                uint32_t p = mbi->mmap_addr;
                uint32_t end = p + mbi->mmap_length;
                while (p + sizeof(multiboot_mmap_entry_t) <= end) {
                    multiboot_mmap_entry_t* e = (multiboot_mmap_entry_t*)(uintptr_t)p;
                    uint32_t step = e->size + 4;
                    if (e->type == 1) {                     /* available RAM */
                        map_total += ((uint64_t)e->len_hi << 32) | e->len_lo;
                        if (e->base_hi == 0) {              /* below 4 GiB */
                            uint32_t lo = e->base_lo;
                            uint32_t hi = (e->len_lo > 0xFFFFFFFFu - lo)
                                          ? 0xFFFFFFFFu : lo + e->len_lo;
                            if (e->len_hi) hi = 0xFFFFFFFFu;
                            if (hi > 0xFFF00000u) hi = 0xFFF00000u;   /* keep off the BIOS area */
                            if (hi > map_top) map_top = hi;
                            have_map = 1;
                        }
                    }
                    if (step < sizeof(multiboot_mmap_entry_t)) break;
                    p += step;
                }
            }
            if (have_map) {
                ram_top = map_top;
                ram_total_mib = (uint32_t)(map_total >> 20);
            } else if ((mbi->flags & MULTIBOOT_FLAG_MEM) && mbi->mem_upper > 0) {
                ram_top = (mbi->mem_lower + mbi->mem_upper) * 1024u;
                ram_total_mib = ram_top >> 20;
            }
        }
        /* RAM pools first (filesystem, malloc), then hand linux the rest. */
        kernel_boot_mem_init((uint32_t)__kernel_end, ram_top);
        boot_size_pools(ram_top, ram_total_mib);
        linux_set_layout(kernel_boot_mem_used_end(), ram_top);
    }

    boot_log("Initializing filesystem");
    store_init(mb_magic, mb_addr);
    if (store_boot_catalog_destroyed())
        panic_no_boot_catalog();
    {
        extern void fs_ensure_dev(void);
        fs_ensure_dev();
    }

    boot_log("Starting network");
    net_init();

    boot_log("Loading command binaries");

    /* /bin is mandatory. A previous boot (or a bad persistent image)
 * may have saved an empty /bin; the embedded home.tar is the
 * factory source of the command binaries, so re-seed from it
 * before giving up. */
    extern void fs_seed_home(void);
    extern void fs_init(void);
    if (!fs_directory_exists("/bin") || fs_directory_is_empty("/bin")) {
        boot_log("Restoring /bin from embedded home archive");
        /* Re-init so a bad Storefile cannot leave the tables unusable. */
        fs_init();
        fs_seed_home();
        {
            extern void fs_ensure_dev(void);
            fs_ensure_dev();
        }
    }
    if (!fs_directory_exists("/bin") || fs_directory_is_empty("/bin"))
        kernel_panic_no_bin();

    /* A pool smaller than the factory archive silently drops files, which
       looks like a broken install later. Say it now, with a number. */
    if (fs_seed_skipped) {
        extern uint32_t fs_pool_bytes(void);
        char msg[128];
        int n = 0;
        sb_append(msg, (int)sizeof(msg), &n, "Memory: too low for the factory archive, ");
        sb_append_dec(msg, (int)sizeof(msg), &n, fs_seed_skipped);
        sb_append(msg, (int)sizeof(msg), &n, " files not restored (file pool ");
        sb_append_dec(msg, (int)sizeof(msg), &n, fs_pool_bytes() / (1024u * 1024u));
        sb_append(msg, (int)sizeof(msg), &n, " MiB)");
        boot_log(msg);
    }


    if (!config.is_setup) {
        print("\n");
        setup_wizard();
        store_save();
    } else {
        prompt_root_password();
    }
    users_ensure_homes();

    boot_log("Starting init");
    print("\n");

    run_init();                        /* never returns */
}
