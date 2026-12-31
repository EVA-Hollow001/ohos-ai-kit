#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROBE_VERSION "1.0.0"

static void show(const char *name, void *p, int err) {
    if (p == MAP_FAILED) {
        printf("%-48s FAIL errno=%d (%s)\n", name, err, strerror(err));
    } else {
        printf("%-48s OK   ptr=%p\n", name, p);
    }
}

static size_t align_up(size_t x, size_t a) {
    return (x + a - 1U) & ~(a - 1U);
}

int main(int argc, char **argv) {
    if (argc >= 2 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "--version") == 0)) {
        printf("probe_mmap %s\n", PROBE_VERSION);
        return 0;
    }
    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        printf("probe_mmap v%s — Generic HarmonyOS mmap/mprotect kernel probe\n", PROBE_VERSION);
        printf("Usage: %s <file>\n", argv[0]);
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s <file>\n", argv[0]);
        return 2;
    }

    long ps_l = sysconf(_SC_PAGESIZE);
    size_t ps = (ps_l > 0) ? (size_t)ps_l : 4096U;

    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        printf("open(%s) FAIL errno=%d (%s)\n", argv[1], errno, strerror(errno));
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        printf("fstat FAIL %s\n", st.st_size < 0 ? "negative file size" : strerror(errno));
        close(fd);
        return 1;
    }

    size_t fsize = (size_t)st.st_size;
    size_t exact_len = (fsize > 0) ? align_up(fsize, ps) : ps;
    size_t max_probe = 16U * 1024U * 1024U;
    if (exact_len > max_probe) exact_len = max_probe;
    size_t over_len = exact_len + 0x10000U;
    size_t align = 0x10000U;
    size_t reserve = over_len + align + ps;

    printf("probe_mmap v%s | file=%s size=0x%llx pagesize=%zu\n",
           PROBE_VERSION, argv[1], (unsigned long long)st.st_size, ps);

    /* 1. Reserve PROT_NONE anonymous region */
    errno = 0;
    void *base = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    show("T1 reserve PROT_NONE ANON", base, errno);
    if (base == MAP_FAILED) {
        close(fd);
        return 1;
    }
    uintptr_t aligned = ((uintptr_t)base + align - 1U) & ~(align - 1U);

    /* 2. Exact-EOF RX MAP_FIXED over PROT_NONE */
    errno = 0;
    void *p2 = mmap((void *)aligned, exact_len, PROT_READ | PROT_EXEC,
                    MAP_PRIVATE | MAP_FIXED, fd, 0);
    show("T2 exact-EOF RX MAP_FIXED over NONE", p2, errno);

    /* 3. Over-EOF RX MAP_FIXED over PROT_NONE */
    errno = 0;
    void *p3 = mmap((void *)aligned, over_len, PROT_READ | PROT_EXEC,
                    MAP_PRIVATE | MAP_FIXED, fd, 0);
    show("T3 over-EOF RX MAP_FIXED (+64KB) over NONE", p3, errno);

    /* 4. Hole punch via mprotect(PROT_NONE) */
    errno = 0;
    int rc4 = mprotect((void *)(aligned + exact_len), ps, PROT_NONE);
    if (rc4 != 0) printf("%-48s FAIL errno=%d (%s)\n", "T4 mprotect(guard page, PROT_NONE)", errno, strerror(errno));
    else printf("%-48s OK\n", "T4 mprotect(guard page, PROT_NONE)");

    munmap(base, reserve);

    /* 5. Anonymous RW -> RX mprotect policy */
    errno = 0;
    void *anon = mmap(NULL, ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (anon == MAP_FAILED) {
        show("T5 anon RW alloc", anon, errno);
    } else {
        errno = 0;
        int rc5 = mprotect(anon, ps, PROT_READ | PROT_EXEC);
        if (rc5 != 0) printf("%-48s FAIL errno=%d (%s)\n", "T5 anon mprotect(RW -> RX)", errno, strerror(errno));
        else printf("%-48s OK\n", "T5 anon mprotect(RW -> RX)");
        munmap(anon, ps);
    }

    close(fd);
    return 0;
}
