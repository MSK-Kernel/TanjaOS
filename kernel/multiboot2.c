#include "../include/multiboot.h"
#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint32_t total_size, reserved;
} mb2_info_t;
typedef struct __attribute__((packed)) {
    uint32_t type, size;
} mb2_tag_t;
typedef struct __attribute__((packed)) {
    uint32_t type, size;
    uint32_t mod_start, mod_end;
    char cmdline[1];
} mb2_module_tag_t;
typedef struct __attribute__((packed)) {
    uint32_t type, size, entry_size, entry_version;
} mb2_mmap_tag_t;
typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint64_t len;
    uint32_t type, zero;
} mb2_mmap_entry_t;
typedef struct __attribute__((packed)) {
    uint32_t type, size;
    uint64_t addr;
    uint32_t pitch, width, height;
    uint8_t bpp, fb_type;
    uint16_t reserved;
    uint8_t color_info[6];
} mb2_fb_tag_t;

static multiboot_info_t normalized;
static multiboot_mmap_entry_t mmap_entries[128];
static multiboot_module_t modules[32];

uint32_t multiboot2_normalize(uint32_t magic, uint32_t info_addr)
{
    const mb2_info_t *info;
    const mb2_tag_t *tag;
    uint32_t off, end, mmap_count = 0, mod_count = 0;

    if (magic != MULTIBOOT2_BOOTLOADER_MAGIC || !info_addr)
        return info_addr;

    info = (const mb2_info_t *)(uintptr_t)info_addr;
    if (info->total_size < sizeof(*info))
        return 0;

    normalized = (multiboot_info_t){0};
    end = info->total_size;
    off = sizeof(*info);

    while (off + sizeof(mb2_tag_t) <= end) {
        tag = (const mb2_tag_t *)((const uint8_t *)info + off);
        if (tag->size < sizeof(*tag) || off + tag->size > end)
            break;

        if (tag->type == 1 && tag->size > 8) {
            normalized.cmdline = (uint32_t)(uintptr_t)
                ((const uint8_t *)tag + 8);
        } else if (tag->type == 3 && tag->size >= 16 && mod_count < 32) {
            const mb2_module_tag_t *m = (const mb2_module_tag_t *)tag;
            modules[mod_count].mod_start = m->mod_start;
            modules[mod_count].mod_end = m->mod_end;
            modules[mod_count].string = (uint32_t)(uintptr_t)m->cmdline;
            modules[mod_count].reserved = 0;
            mod_count++;
        } else if (tag->type == 4 && tag->size >= 16) {
            const uint32_t *v = (const uint32_t *)((const uint8_t *)tag + 8);
            normalized.mem_lower = v[0];
            normalized.mem_upper = v[1];
            normalized.flags |= MULTIBOOT_FLAG_MEM;
        } else if (tag->type == 6 && tag->size >= 16) {
            const mb2_mmap_tag_t *mt = (const mb2_mmap_tag_t *)tag;
            uint32_t pos = 16;
            while (mt->entry_size >= sizeof(mb2_mmap_entry_t) &&
                   pos + mt->entry_size <= mt->size &&
                   mmap_count < 128) {
                const mb2_mmap_entry_t *e =
                    (const mb2_mmap_entry_t *)((const uint8_t *)tag + pos);
                multiboot_mmap_entry_t *d = &mmap_entries[mmap_count++];
                d->size = 20;
                d->base_lo = (uint32_t)e->addr;
                d->base_hi = (uint32_t)(e->addr >> 32);
                d->len_lo = (uint32_t)e->len;
                d->len_hi = (uint32_t)(e->len >> 32);
                d->type = e->type;
                pos += mt->entry_size;
            }
        } else if (tag->type == 8 && tag->size >= 32) {
            const mb2_fb_tag_t *fb = (const mb2_fb_tag_t *)tag;
            normalized.framebuffer_addr = fb->addr;
            normalized.framebuffer_pitch = fb->pitch;
            normalized.framebuffer_width = fb->width;
            normalized.framebuffer_height = fb->height;
            normalized.framebuffer_bpp = fb->bpp;
            normalized.framebuffer_type = fb->fb_type;
            for (unsigned i = 0; i < 6; i++)
                normalized.color_info[i] = fb->color_info[i];
            normalized.flags |= MULTIBOOT_FLAG_FRAMEBUFFER;
        }

        if (tag->type == 0)
            break;
        off = (off + tag->size + 7u) & ~7u;
    }

    if (mmap_count) {
        normalized.mmap_addr = (uint32_t)(uintptr_t)mmap_entries;
        normalized.mmap_length = mmap_count * sizeof(mmap_entries[0]);
        normalized.flags |= MULTIBOOT_FLAG_MMAP;
    }
    if (mod_count) {
        normalized.mods_addr = (uint32_t)(uintptr_t)modules;
        normalized.mods_count = mod_count;
        normalized.flags |= MULTIBOOT_FLAG_MODS;
    }
    return (uint32_t)(uintptr_t)&normalized;
}
