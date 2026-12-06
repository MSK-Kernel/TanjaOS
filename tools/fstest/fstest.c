/* usage: t <image> <reference-dir> [offset-bytes] ; GETOPS defined at compile time */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "include/vfs.h"

extern const struct vfs_ops* GETOPS(void);
void print(const char* s) { fputs(s, stdout); }
static FILE* img; static uint64_t base;
static int rd(struct vfs_bdev* d, uint64_t lba, uint32_t n, void* b) {
    (void)d; if (fseeko(img, base + lba * 512, SEEK_SET)) return -1; return fread(b, 512, n, img) == n ? 0 : -1; }
static const struct vfs_ops* ops; static void* sb;
static int errors, files, dirs, bytes_cmp;
#define FAIL(...) do { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); if (++errors > 30) exit(1); } while (0)

static int cmpstr(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static void walk(const char* vpath, const char* hpath) {
    static char buf[20000]; uint32_t sz = 0;
    char* names[6000]; int n = 0, hn = 0; char* hnames[6000];
    if (ops->list_dir(sb, vpath, buf, &sz) != 0) { FAIL("list_dir %s", vpath); return; }
    buf[sz] = 0;
    for (char* p = buf; *p; ) { char* e = strchr(p, '\n'); if (e) *e = 0; names[n++] = strdup(p); if (!e) break; p = e + 1; }
    DIR* d = opendir(hpath); struct dirent* de;
    while ((de = readdir(d))) { if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue; hnames[hn++] = strdup(de->d_name); }
    closedir(d);
    /* names from fs: strip trailing slash */
    for (int i = 0; i < n; i++) { size_t l = strlen(names[i]); if (l && names[i][l-1] == '/') names[i][l-1] = 0; }
    int sk = 0;
    for (int i = 0; i < n; i++) if (!strcmp(names[i], "lost+found") && !strcmp(vpath, "/")) { names[i][0] = 0; sk = 1; }
    qsort(names, n, sizeof *names, cmpstr); qsort(hnames, hn, sizeof *hnames, cmpstr);
    int off = sk ? 1 : 0;   /* the emptied name sorts first */
    int trunc = sz >= 15800;   /* VFS list buffer cap (~16 KB): a longer directory is listed only in part */
    if (!trunc && n - off != hn) FAIL("%s: %d entries on fs, %d on host", vpath, n - off, hn);
    for (int i = 0; !trunc && i < hn && i + off < n; i++) {
        if (strcmp(names[i + off], hnames[i])) { FAIL("%s: name mismatch '%s' vs '%s'", vpath, names[i+off], hnames[i]); break; }
    }
    for (int i = 0; i < hn; i++) {
        char vp[1024], hp[1024]; struct stat st, lst;
        snprintf(vp, sizeof vp, "%s%s%s", vpath, strcmp(vpath, "/") ? "/" : "", hnames[i]);
        snprintf(hp, sizeof hp, "%s/%s", hpath, hnames[i]);
        lstat(hp, &lst); if (stat(hp, &st) != 0) { files++; continue; }   /* dangling link */
        if (S_ISLNK(lst.st_mode)) {                 /* link: must resolve to the same kind of thing */
            if (S_ISDIR(st.st_mode)) { if (!ops->dir_exists(sb, vp)) FAIL("symlink dir %s", vp); }
            else if (!ops->file_exists(sb, vp)) FAIL("symlink file %s", vp);
            else {
                static char a[70000], b[70000]; uint32_t sa = sizeof a - 1; FILE* f = fopen(hp, "rb"); size_t m = fread(b, 1, sizeof b, f); fclose(f);
                if (ops->read_file(sb, vp, a, &sa) != 0 || sa != m || memcmp(a, b, m)) FAIL("symlink content %s", vp);
            }
            files++; continue;
        }
        if (S_ISDIR(st.st_mode)) { dirs++; if (!ops->dir_exists(sb, vp)) FAIL("dir_exists %s", vp); walk(vp, hp); continue; }
        files++;
        if (!ops->file_exists(sb, vp)) { FAIL("file_exists %s", vp); continue; }
        if (ops->get_file_size(sb, vp) != (uint32_t)st.st_size) FAIL("size %s: %u vs %lld", vp, ops->get_file_size(sb, vp), (long long)st.st_size);
        /* full content, in odd-sized chunks, plus a few random ranges */
        FILE* f = fopen(hp, "rb"); static unsigned char a[300000], b[300000];
        for (long off = 0; off < st.st_size; off += 262144 + 17) {
            uint32_t got = 0; size_t want = st.st_size - off < 262144 ? st.st_size - off : 262144;
            if (want > sizeof a) want = sizeof a;
            fseek(f, off, SEEK_SET); fread(b, 1, want, f);
            if (ops->read_file_range(sb, vp, off, (char*)a, want, &got) != 0 || got != want || memcmp(a, b, want)) { FAIL("content %s @%ld", vp, off); break; }
            bytes_cmp += want;
        }
        for (int k = 0; k < 20 && st.st_size > 10; k++) {
            long off = rand() % st.st_size; size_t want = 1 + rand() % 9000; if (off + want > (size_t)st.st_size) want = st.st_size - off;
            uint32_t got = 0; fseek(f, off, SEEK_SET); fread(b, 1, want, f);
            if (ops->read_file_range(sb, vp, off, (char*)a, want, &got) != 0 || got != want || memcmp(a, b, want)) { FAIL("range %s @%ld+%zu", vp, off, want); break; }
        }
        fclose(f);
    }
}

int main(int c, char** v) {
    img = fopen(v[1], "rb"); base = c > 3 ? strtoull(v[3], 0, 0) : 0;
    struct vfs_bdev dev; memset(&dev, 0, sizeof dev); strcpy(dev.name, "test0");
    fseeko(img, 0, SEEK_END); dev.sectors = (ftello(img) - base) / 512; dev.present = 1; dev.read = rd;
    ops = GETOPS();
    if (ops->mount(&sb, &dev, 0) != 0) { printf("MOUNT FAILED\n"); return 2; }
    walk("/", v[2]);
    /* negative cases */
    if (ops->file_exists(sb, "/nope")) FAIL("phantom file");
    if (ops->dir_exists(sb, "/hello.txt")) FAIL("file is a dir?");
    if (ops->create_file && ops->create_file(sb, "/x") == 0) FAIL("write succeeded on read-only fs");
    printf("%s: %d files, %d dirs, %d bytes compared, %d errors\n", v[1], files, dirs, bytes_cmp, errors);
    return errors != 0;
}
