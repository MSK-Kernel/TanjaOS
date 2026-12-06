#ifndef MULTIBOOT_H
#define MULTIBOOT_H

#include <stdint.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002
#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289

/* Convert Multiboot 2 information tags into the Multiboot 1-compatible
 * structure consumed by the existing kernel subsystems. */
uint32_t multiboot2_normalize(uint32_t magic, uint32_t info_addr);
#define MULTIBOOT_FLAG_MEM         0x00000001   /* mem_lower/mem_upper valid */
#define MULTIBOOT_FLAG_MODS        0x00000008
#define MULTIBOOT_FLAG_MMAP        0x00000040   /* mmap_addr/mmap_length valid */
#define MULTIBOOT_FLAG_FRAMEBUFFER 0x00001000   /* framebuffer_* fields valid */

// Only the fields we actually use are named; the rest are kept as
// padding so the layout still matches the real multiboot1 info struct.
typedef struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
    /* video mode the boot loader set up (MULTIBOOT_FLAG_FRAMEBUFFER) */
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t  framebuffer_bpp;
    uint8_t  framebuffer_type;        /* 0 indexed, 1 direct RGB, 2 EGA text */
    uint8_t  fb_pad[2];               /* the colour info is a 4-byte aligned union: offset 112 */
    uint8_t  color_info[6];           /* type 1: red pos/size, green pos/size, blue pos/size */
} __attribute__((packed)) multiboot_info_t;

// One memory-map entry (MULTIBOOT_FLAG_MMAP). size counts the bytes after
// itself, so the next entry starts at this one + size + 4. type 1 = RAM.
typedef struct multiboot_mmap_entry {
    uint32_t size;
    uint32_t base_lo, base_hi;
    uint32_t len_lo, len_hi;
    uint32_t type;
} __attribute__((packed)) multiboot_mmap_entry_t;

// One entry per "module /boot/Storefile" line in the bootloader configuration file.
typedef struct multiboot_module {
    uint32_t mod_start; // physical address the bootloader placed the module at
    uint32_t mod_end;   // one past the last byte
    uint32_t string;    // pointer to the module's command line (its path)
    uint32_t reserved;
} __attribute__((packed)) multiboot_module_t;

#endif
