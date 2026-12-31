#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUDIT_VERSION "1.0.0"
#define MAX_SCAN_DEPTH 16

typedef struct {
    int total;
    int pass;
    int warn;
    int risk;
    int fail;
} AuditStats;

static uint64_t page_down(uint64_t x, uint64_t ps) { return x & ~(ps - 1ULL); }
static uint64_t page_up(uint64_t x, uint64_t ps)   { return (x + ps - 1ULL) & ~(ps - 1ULL); }

static void fmt_flags(uint32_t flags, char out[4]) {
    out[0] = (flags & PF_R) ? 'R' : '-';
    out[1] = (flags & PF_W) ? 'W' : '-';
    out[2] = (flags & PF_X) ? 'X' : '-';
    out[3] = '\0';
}

static const char *elf_type_name(uint16_t t) {
    switch (t) {
        case ET_EXEC: return "ET_EXEC";
        case ET_DYN:  return "ET_DYN";
        case ET_REL:  return "ET_REL";
        default:      return "OTHER";
    }
}

static void json_str(const char *s) {
    putchar('"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { putchar('\\'); putchar((int)c); }
        else if (c == '\n') fputs("\\n", stdout);
        else if (c == '\r') fputs("\\r", stdout);
        else if (c == '\t') fputs("\\t", stdout);
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar((int)c);
    }
    putchar('"');
}

static int is_elf_magic(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    unsigned char magic[4];
    ssize_t r = pread(fd, magic, 4, 0);
    close(fd);
    return (r == 4 && memcmp(magic, ELFMAG, SELFMAG) == 0);
}

static int audit_file(const char *path, int do_dynamic, int json_mode, AuditStats *stats) {
    long psize_l = sysconf(_SC_PAGESIZE);
    uint64_t ps = (psize_l > 0) ? (uint64_t)psize_l : 4096ULL;
    stats->total++;

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            printf(",\"status\":\"FAIL\",\"error\":");
            json_str(strerror(errno));
            puts("}");
        } else {
            fprintf(stderr, "[FAIL] %s: open failed: %s\n", path, strerror(errno));
        }
        return 1;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        int e = errno;
        close(fd);
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            printf(",\"status\":\"FAIL\",\"error\":");
            json_str(st.st_size < 0 ? "invalid negative file size" : strerror(e));
            puts("}");
        } else {
            fprintf(stderr, "[FAIL] %s: fstat failed: %s\n", path,
                    st.st_size < 0 ? "invalid negative file size" : strerror(e));
        }
        return 1;
    }

    uint64_t fsize = (uint64_t)st.st_size;
    Elf64_Ehdr eh;
    if (pread(fd, &eh, sizeof(eh), 0) != (ssize_t)sizeof(eh) ||
        memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
        close(fd);
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            puts(",\"status\":\"FAIL\",\"error\":\"not an ELF file\"}");
        } else {
            fprintf(stderr, "[FAIL] %s: not an ELF file\n", path);
        }
        return 1;
    }

    if (eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB ||
        eh.e_machine != EM_AARCH64) {
        close(fd);
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            printf(",\"status\":\"FAIL\",\"error\":\"expected ELF64 LE AArch64 (got class=%u machine=%u)\"}\n",
                   (unsigned)eh.e_ident[EI_CLASS], (unsigned)eh.e_machine);
        } else {
            fprintf(stderr, "[FAIL] %s: expected ELF64 LE AArch64 (got class=%u machine=%u)\n",
                    path, (unsigned)eh.e_ident[EI_CLASS], (unsigned)eh.e_machine);
        }
        return 1;
    }

    if (eh.e_phnum == 0 || eh.e_phentsize < sizeof(Elf64_Phdr) || eh.e_phnum > 128) {
        close(fd);
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            puts(",\"status\":\"FAIL\",\"error\":\"invalid program header table\"}");
        } else {
            fprintf(stderr, "[FAIL] %s: invalid program header table\n", path);
        }
        return 1;
    }

    Elf64_Phdr *phdrs = (Elf64_Phdr *)calloc(eh.e_phnum, sizeof(Elf64_Phdr));
    if (!phdrs) {
        close(fd);
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(path);
            puts(",\"status\":\"FAIL\",\"error\":\"out of memory reading program headers\"}");
        } else {
            fprintf(stderr, "[FAIL] %s: out of memory reading program headers\n", path);
        }
        return 1;
    }

    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        off_t off = (off_t)(eh.e_phoff + (uint64_t)i * eh.e_phentsize);
        if (pread(fd, &phdrs[i], sizeof(Elf64_Phdr), off) != (ssize_t)sizeof(Elf64_Phdr)) {
            free(phdrs);
            close(fd);
            stats->fail++;
            if (json_mode) {
                fputs("{\"file\":", stdout);
                json_str(path);
                puts(",\"status\":\"FAIL\",\"error\":\"truncated program header entry\"}");
            } else {
                fprintf(stderr, "[FAIL] %s: truncated program header entry\n", path);
            }
            return 1;
        }
    }

    char interp[256];
    interp[0] = '\0';
    int risk_rwx = 0;
    int risk_over_eof_rx = 0;
    int risk_large_align = 0;
    int risk_exec_stack = 0;
    int has_codesign = 0;
    uint64_t min_va = UINT64_MAX;
    uint64_t max_va = 0;
    uint64_t max_align = ps;
    int load_count = 0;

    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        const Elf64_Phdr *p = &phdrs[i];
        if (p->p_type == PT_INTERP && p->p_filesz > 0 && p->p_filesz < sizeof(interp)) {
            ssize_t r = pread(fd, interp, (size_t)p->p_filesz, (off_t)p->p_offset);
            if (r > 0) interp[(size_t)r < sizeof(interp) ? (size_t)r : sizeof(interp) - 1] = '\0';
            interp[sizeof(interp) - 1] = '\0';
        } else if (p->p_type == PT_GNU_STACK && (p->p_flags & PF_X)) {
            risk_exec_stack = 1;
        } else if (p->p_type == PT_LOAD) {
            load_count++;
            if ((p->p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) risk_rwx = 1;
            if (p->p_vaddr <= UINT64_MAX - p->p_memsz) {
                uint64_t end_va = p->p_vaddr + p->p_memsz;
                uint64_t lo = page_down(p->p_vaddr, ps);
                uint64_t hi = (end_va <= UINT64_MAX - (ps - 1ULL)) ? page_up(end_va, ps) : end_va;
                if (lo < min_va) min_va = lo;
                if (hi > max_va) max_va = hi;
            }
            if (p->p_align >= 0x10000ULL) {
                risk_large_align = 1;
                if ((p->p_align & (p->p_align - 1ULL)) == 0 && p->p_align > max_align) {
                    max_align = (p->p_align > 0x200000ULL) ? 0x200000ULL : p->p_align;
                }
            }
            if (p->p_flags & PF_X) {
                uint64_t map_off = page_down(p->p_offset, ps);
                uint64_t off_pad = p->p_offset - map_off;
                if (off_pad <= UINT64_MAX - p->p_filesz &&
                    (off_pad + p->p_filesz) <= UINT64_MAX - (ps - 1ULL)) {
                    uint64_t map_len = page_up(off_pad + p->p_filesz, ps);
                    if (map_off > fsize || map_len > fsize - map_off) risk_over_eof_rx = 1;
                } else {
                    risk_over_eof_rx = 1;
                }
            }
        }
    }

    if (eh.e_shoff > 0 && eh.e_shnum > 0 && eh.e_shstrndx < eh.e_shnum &&
        eh.e_shentsize >= sizeof(Elf64_Shdr) && eh.e_shnum < 512) {
        Elf64_Shdr shstr;
        if (pread(fd, &shstr, sizeof(shstr),
                  (off_t)(eh.e_shoff + (uint64_t)eh.e_shstrndx * eh.e_shentsize)) == (ssize_t)sizeof(shstr) &&
            shstr.sh_size > 0 && shstr.sh_size < 65536) {
            char *strtab = (char *)calloc(1, (size_t)shstr.sh_size + 1);
            if (strtab && pread(fd, strtab, (size_t)shstr.sh_size, (off_t)shstr.sh_offset) == (ssize_t)shstr.sh_size) {
                for (uint16_t i = 0; i < eh.e_shnum; i++) {
                    Elf64_Shdr sh;
                    if (pread(fd, &sh, sizeof(sh),
                              (off_t)(eh.e_shoff + (uint64_t)i * eh.e_shentsize)) == (ssize_t)sizeof(sh) &&
                        sh.sh_name < shstr.sh_size &&
                        strcmp(strtab + sh.sh_name, ".codesign") == 0) {
                        has_codesign = 1;
                        break;
                    }
                }
            }
            free(strtab);
        }
    }

    const char *runtime = "static";
    if (interp[0]) {
        if (strstr(interp, "musl")) runtime = "musl";
        else if (strstr(interp, "ld-linux")) runtime = "glibc";
        else runtime = "dynamic";
    }

    int dyn_reserve_ok = -1;
    int dyn_rx_ok = -1;
    int dyn_rx_errno = 0;
    int dyn_rwx_mprot_ok = -1;
    int dyn_rwx_mprot_errno = 0;

    if (do_dynamic && load_count > 0 && max_va > min_va) {
        void *anon = mmap(NULL, (size_t)ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (anon != MAP_FAILED) {
            errno = 0;
            if (mprotect(anon, (size_t)ps, PROT_READ | PROT_EXEC) == 0) {
                dyn_rwx_mprot_ok = 1;
            } else {
                dyn_rwx_mprot_ok = 0;
                dyn_rwx_mprot_errno = errno;
            }
            munmap(anon, (size_t)ps);
        }

        uint64_t span = max_va - min_va;
        if (span <= 512ULL * 1024ULL * 1024ULL) {
            size_t reserve = (size_t)(span + max_align);
            void *base = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (base == MAP_FAILED) {
                dyn_reserve_ok = 0;
            } else {
                dyn_reserve_ok = 1;
                uintptr_t aligned = ((uintptr_t)base + (uintptr_t)max_align - 1) & ~((uintptr_t)max_align - 1);
                int rx_probed = 0;
                for (uint16_t i = 0; i < eh.e_phnum; i++) {
                    const Elf64_Phdr *p = &phdrs[i];
                    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X) || p->p_filesz == 0) continue;
                    uint64_t map_off = page_down(p->p_offset, ps);
                    uint64_t off_pad = p->p_offset - map_off;
                    if (off_pad > UINT64_MAX - p->p_filesz ||
                        (off_pad + p->p_filesz) > UINT64_MAX - (ps - 1ULL)) continue;
                    uint64_t map_len = page_up(off_pad + p->p_filesz, ps);
                    uint64_t seg_off = page_down(p->p_vaddr, ps) - min_va;
                    if (seg_off > UINT64_MAX - map_len) continue;
                    if (seg_off + map_len > reserve - (size_t)(aligned - (uintptr_t)base)) continue;
                    rx_probed++;
                    errno = 0;
                    void *mp = mmap((void *)(aligned + seg_off), (size_t)map_len,
                                    PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, (off_t)map_off);
                    if (mp == MAP_FAILED) {
                        dyn_rx_ok = 0;
                        dyn_rx_errno = errno;
                        break;
                    }
                }
                if (rx_probed > 0 && dyn_rx_ok != 0) dyn_rx_ok = 1;
                munmap(base, reserve);
            }
        }
    }

    int any_risk = risk_rwx || risk_over_eof_rx || risk_exec_stack ||
                   (dyn_rx_ok == 0) || (dyn_reserve_ok == 0);
    const char *status = any_risk ? "RISK" : (risk_large_align ? "WARN" : "PASS");
    if (any_risk) stats->risk++;
    else if (risk_large_align) stats->warn++;
    else stats->pass++;

    if (json_mode) {
        fputs("{\"file\":", stdout);
        json_str(path);
        printf(",\"size\":%llu,\"type\":", (unsigned long long)fsize);
        json_str(elf_type_name(eh.e_type));
        fputs(",\"runtime\":", stdout);
        json_str(runtime);
        fputs(",\"interp\":", stdout);
        json_str(interp);
        printf(",\"codesign\":%s,\"status\":", has_codesign ? "true" : "false");
        json_str(status);
        printf(",\"risks\":{\"rwx_segment\":%s,\"over_eof_rx\":%s,\"large_align_gap\":%s,\"exec_stack\":%s}",
               risk_rwx ? "true" : "false",
               risk_over_eof_rx ? "true" : "false",
               risk_large_align ? "true" : "false",
               risk_exec_stack ? "true" : "false");
        if (do_dynamic) {
            printf(",\"dynamic\":{\"reserve_ok\":%s,\"rx_map_fixed_ok\":%s,\"rx_errno\":%d,"
                   "\"anon_rw_to_rx_ok\":%s,\"anon_rw_to_rx_errno\":%d}",
                   dyn_reserve_ok == 1 ? "true" : (dyn_reserve_ok == 0 ? "false" : "null"),
                   dyn_rx_ok == 1 ? "true" : (dyn_rx_ok == 0 ? "false" : "null"),
                   dyn_rx_errno,
                   dyn_rwx_mprot_ok == 1 ? "true" : (dyn_rwx_mprot_ok == 0 ? "false" : "null"),
                   dyn_rwx_mprot_errno);
        }
        fputs(",\"pt_load\":[", stdout);
        int first = 1;
        for (uint16_t i = 0; i < eh.e_phnum; i++) {
            const Elf64_Phdr *p = &phdrs[i];
            if (p->p_type != PT_LOAD) continue;
            char fl[4];
            fmt_flags(p->p_flags, fl);
            if (!first) putchar(',');
            first = 0;
            printf("{\"flags\":\"%s\",\"offset\":\"0x%llx\",\"vaddr\":\"0x%llx\","
                   "\"filesz\":\"0x%llx\",\"memsz\":\"0x%llx\",\"align\":\"0x%llx\"}",
                   fl, (unsigned long long)p->p_offset, (unsigned long long)p->p_vaddr,
                   (unsigned long long)p->p_filesz, (unsigned long long)p->p_memsz,
                   (unsigned long long)p->p_align);
        }
        puts("]}");
    } else {
        printf("[%s] %s (%llu bytes, %s, runtime=%s, codesign=%s)\n",
               status, path, (unsigned long long)fsize, elf_type_name(eh.e_type),
               runtime, has_codesign ? "yes" : "no");
        if (interp[0]) printf("  interp: %s\n", interp);
        printf("  PT_LOAD segments (%d):\n", load_count);
        for (uint16_t i = 0; i < eh.e_phnum; i++) {
            const Elf64_Phdr *p = &phdrs[i];
            if (p->p_type != PT_LOAD) continue;
            char fl[4];
            fmt_flags(p->p_flags, fl);
            printf("    %s off=0x%08llx va=0x%08llx fsz=0x%08llx msz=0x%08llx align=0x%llx\n",
                   fl, (unsigned long long)p->p_offset, (unsigned long long)p->p_vaddr,
                   (unsigned long long)p->p_filesz, (unsigned long long)p->p_memsz,
                   (unsigned long long)p->p_align);
        }
        printf("  Static checks: RWX=%s OVER_EOF_RX=%s LARGE_ALIGN=%s EXEC_STACK=%s\n",
               risk_rwx ? "RISK" : "OK",
               risk_over_eof_rx ? "RISK" : "OK",
               risk_large_align ? "WARN" : "OK",
               risk_exec_stack ? "RISK" : "OK");
        if (do_dynamic) {
            printf("  Dynamic probes: reserve=%s rx_map_fixed=%s",
                   dyn_reserve_ok == 1 ? "OK" : (dyn_reserve_ok == 0 ? "FAIL" : "SKIP"),
                   dyn_rx_ok == 1 ? "OK" : (dyn_rx_ok == 0 ? "FAIL" : "SKIP"));
            if (dyn_rx_ok == 0) printf(" (errno=%d %s)", dyn_rx_errno, strerror(dyn_rx_errno));
            printf(" anon_rw_to_rx=%s",
                   dyn_rwx_mprot_ok == 1 ? "OK" : (dyn_rwx_mprot_ok == 0 ? "DENIED" : "SKIP"));
            if (dyn_rwx_mprot_ok == 0) printf(" (errno=%d %s)", dyn_rwx_mprot_errno, strerror(dyn_rwx_mprot_errno));
            putchar('\n');
        }
    }

    free(phdrs);
    close(fd);
    return any_risk ? 2 : 0;
}

static int audit_dir(const char *dir_path, int do_dynamic, int json_mode, int depth, AuditStats *stats) {
    if (depth > MAX_SCAN_DEPTH) return 0;
    DIR *dp = opendir(dir_path);
    if (!dp) {
        stats->fail++;
        if (json_mode) {
            fputs("{\"file\":", stdout);
            json_str(dir_path);
            printf(",\"status\":\"FAIL\",\"error\":");
            json_str(strerror(errno));
            puts("}");
        } else {
            fprintf(stderr, "[FAIL] %s: opendir failed: %s\n", dir_path, strerror(errno));
        }
        return 1;
    }

    int rc = 0;
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        size_t plen = strlen(dir_path) + strlen(ent->d_name) + 2;
        char *child = (char *)malloc(plen);
        if (!child) continue;
        size_t dlen = strlen(dir_path);
        if (dlen > 0 && dir_path[dlen - 1] == '/') {
            snprintf(child, plen, "%s%s", dir_path, ent->d_name);
        } else {
            snprintf(child, plen, "%s/%s", dir_path, ent->d_name);
        }

        struct stat lst;
        if (lstat(child, &lst) != 0) {
            free(child);
            continue;
        }
        /* Skip symlinks to prevent directory traversal loops */
        if (S_ISLNK(lst.st_mode)) {
            free(child);
            continue;
        }
        if (S_ISDIR(lst.st_mode)) {
            int r = audit_dir(child, do_dynamic, json_mode, depth + 1, stats);
            if (r > rc) rc = r;
        } else if (S_ISREG(lst.st_mode) && is_elf_magic(child)) {
            int r = audit_file(child, do_dynamic, json_mode, stats);
            if (r > rc) rc = r;
        }
        free(child);
    }

    closedir(dp);
    return rc;
}

static void print_usage(const char *prog) {
    fprintf(stdout,
            "ohos-elf-audit v%s — ARM64 ELF64 & HarmonyOS 7 mmap compatibility auditor\n"
            "Usage:\n"
            "  %s [--static] [--json] <elf-or-dir> [more...]\n"
            "  %s [--static] [--json] --dir <directory>\n"
            "Options:\n"
            "  --dir <path>   Recursively scan directory for ELF files (skips symlinks)\n"
            "  --static       Parse headers only (skip live mmap/mprotect probes)\n"
            "  --json         Emit one JSON object per line (JSONL)\n"
            "  -v, --version  Print version and exit\n"
            "  -h, --help     Show this help\n",
            AUDIT_VERSION, prog, prog);
}

int main(int argc, char **argv) {
    int do_dynamic = 1;
    int json_mode = 0;
    const char *dir_arg = NULL;
    int first_file = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) { first_file = i + 1; break; }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("ohos-elf-audit %s\n", AUDIT_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--static") == 0) { do_dynamic = 0; continue; }
        if (strcmp(argv[i], "--json") == 0) { json_mode = 1; continue; }
        if (strcmp(argv[i], "--dir") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --dir requires a value\n");
                return 2;
            }
            dir_arg = argv[++i];
            continue;
        }
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "ohos-elf-audit: unknown option: %s (try --help)\n", argv[i]);
            return 2;
        }
        first_file = i;
        break;
    }

    if (!dir_arg && (first_file < 0 || first_file >= argc)) {
        print_usage(argv[0]);
        return 2;
    }

    AuditStats stats;
    memset(&stats, 0, sizeof(stats));
    int rc = 0;

    if (dir_arg) {
        int r = audit_dir(dir_arg, do_dynamic, json_mode, 0, &stats);
        if (r > rc) rc = r;
    }
    if (first_file >= 0) {
        for (int i = first_file; i < argc; i++) {
            struct stat st;
            if (stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode)) {
                int r = audit_dir(argv[i], do_dynamic, json_mode, 0, &stats);
                if (r > rc) rc = r;
            } else {
                int r = audit_file(argv[i], do_dynamic, json_mode, &stats);
                if (r > rc) rc = r;
            }
        }
    }

    if (!json_mode && stats.total > 1) {
        printf("=== Audit summary: total=%d PASS=%d WARN=%d RISK=%d FAIL=%d ===\n",
               stats.total, stats.pass, stats.warn, stats.risk, stats.fail);
    }
    return rc;
}
