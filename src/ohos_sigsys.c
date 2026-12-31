#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <ucontext.h>

_Static_assert(offsetof(ucontext_t, uc_mcontext.regs) == 0xb8, "uc_mcontext.regs offset mismatch");
_Static_assert(offsetof(ucontext_t, uc_mcontext.pc) == 0x1b8, "uc_mcontext.pc offset mismatch");

#define SYS_openat        56
#define SYS_close         57
#define SYS_read          63
#define SYS_write         64
#define SYS_rt_sigaction  134
#define SYS_rt_sigprocmask 135

#define AT_FDCWD_VAL      (-100L)
#define O_RDONLY_VAL      0L
#define ENOSYS_VAL        38L
#define SIGSYS_NUM        31
#define SIGSYS_MASK_BIT   (1UL << (SIGSYS_NUM - 1))

#define SA_SIGINFO_VAL    0x00000004UL
#define SA_ONSTACK_VAL    0x08000000UL
#define SA_NODEFER_VAL    0x40000000UL
#define SA_RESTORER_VAL   0x04000000UL

#define SIG_BLOCK_VAL     0
#define SIG_SETMASK_VAL   2

static int g_debug = 0;

static inline long raw_syscall4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile(
        "svc #0\n"
        : "+r"(x0)
        : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
        : "memory", "cc"
    );
    return x0;
}

struct k_sigaction {
    void *handler;
    unsigned long flags;
    void *restorer;
    unsigned long mask;
};

/* glibc AArch64 struct sigaction layout:
 *   +0   sa_handler (8)
 *   +8   sa_mask (128)
 *   +136 sa_flags (4) + pad (4)
 *   +144 sa_restorer (8)
 */
struct glibc_sigaction {
    void *handler;
    unsigned long mask[16];
    int flags;
    int _pad;
    void *restorer;
};

_Static_assert(offsetof(struct glibc_sigaction, mask) == 8, "glibc sa_mask offset");
_Static_assert(offsetof(struct glibc_sigaction, flags) == 136, "glibc sa_flags offset");
_Static_assert(offsetof(struct glibc_sigaction, restorer) == 144, "glibc sa_restorer offset");

static void raw_write_str(const char *s, long len) {
    (void)raw_syscall4(SYS_write, 2L, (long)s, len, 0L);
}

static void raw_write_dec(long v) {
    char buf[32];
    int i = 0;
    unsigned long uv;
    if (v < 0) {
        buf[i++] = '-';
        uv = (unsigned long)(-(v + 1L)) + 1UL;
    } else {
        uv = (unsigned long)v;
    }
    char rev[24];
    int j = 0;
    if (uv == 0UL) {
        rev[j++] = '0';
    } else {
        while (uv > 0UL && j < 24) {
            rev[j++] = (char)('0' + (uv % 10UL));
            uv /= 10UL;
        }
    }
    while (j > 0) buf[i++] = rev[--j];
    buf[i++] = '\n';
    raw_write_str(buf, i);
}

static int kv_eq(const char *s, long slen, const char *key, long klen) {
    if (slen != klen) return 0;
    for (long k = 0; k < klen; k++) {
        if (s[k] != key[k]) return 0;
    }
    return 1;
}

static void sigsys_handler(int sig, void *info, void *uctx) {
    (void)sig;
    (void)info;
    ucontext_t *uc = (ucontext_t *)uctx;
    long nr = (long)uc->uc_mcontext.regs[8];
    unsigned long pc = uc->uc_mcontext.pc;
    if (g_debug) {
        raw_write_str("[ohos-sigsys] nr=", 17);
        raw_write_dec(nr);
    }
    if (pc != 0 && *(const uint32_t *)pc == 0xd4000001U) {
        uc->uc_mcontext.pc = pc + 4UL;
    }
    uc->uc_mcontext.regs[0] = (unsigned long)(-ENOSYS_VAL);
}

static void ksa_to_glibc(const struct k_sigaction *k, struct glibc_sigaction *g) {
    g->handler = k->handler;
    g->mask[0] = k->mask;
    for (int i = 1; i < 16; i++) g->mask[i] = 0UL;
    g->flags = (int)k->flags;
    g->_pad = 0;
    g->restorer = k->restorer;
}

__attribute__((visibility("default")))
int my_sigaction(int signum, const struct glibc_sigaction *act, struct glibc_sigaction *oldact) __asm__("sigaction");
int my_sigaction(int signum, const struct glibc_sigaction *act, struct glibc_sigaction *oldact) {
    struct k_sigaction kact;
    struct k_sigaction kold;
    if (signum == SIGSYS_NUM && act != NULL) {
        if (oldact != NULL) {
            long rc = raw_syscall4(SYS_rt_sigaction, (long)signum, 0L, (long)&kold, 8L);
            if (rc == 0) ksa_to_glibc(&kold, oldact);
        }
        if (g_debug) raw_write_str("[ohos-sigsys] blocked sigaction(SIGSYS)\n", 40);
        return 0;
    }
    const struct k_sigaction *kact_ptr = NULL;
    if (act != NULL) {
        kact.handler = act->handler;
        kact.flags = (unsigned long)(unsigned int)act->flags;
        kact.restorer = (kact.flags & SA_RESTORER_VAL) ? act->restorer : NULL;
        kact.mask = act->mask[0];
        kact_ptr = &kact;
    }
    struct k_sigaction *kold_ptr = (oldact != NULL) ? &kold : NULL;
    long rc = raw_syscall4(SYS_rt_sigaction, (long)signum, (long)kact_ptr, (long)kold_ptr, 8L);
    if (rc < 0) return -1;
    if (oldact != NULL) ksa_to_glibc(&kold, oldact);
    return 0;
}

__attribute__((visibility("default")))
int __sigaction(int signum, const struct glibc_sigaction *act, struct glibc_sigaction *oldact) {
    return my_sigaction(signum, act, oldact);
}

__attribute__((visibility("default")))
int my_pthread_sigmask(int how, const unsigned long *set, unsigned long *oldset) __asm__("pthread_sigmask");
int my_pthread_sigmask(int how, const unsigned long *set, unsigned long *oldset) {
    unsigned long safe_set = 0UL;
    const unsigned long *use_set = set;
    if (set != NULL && (how == SIG_BLOCK_VAL || how == SIG_SETMASK_VAL)) {
        safe_set = (*set) & ~SIGSYS_MASK_BIT;
        use_set = &safe_set;
    }
    unsigned long kold = 0UL;
    long rc = raw_syscall4(SYS_rt_sigprocmask, (long)how, (long)use_set,
                           oldset != NULL ? (long)&kold : 0L, 8L);
    if (rc < 0) return (int)(-rc);
    if (oldset != NULL) {
        volatile unsigned long *vo = (volatile unsigned long *)oldset;
        vo[0] = kold;
        for (int i = 1; i < 16; i++) vo[i] = 0UL;
    }
    return 0;
}

__attribute__((visibility("default")))
int my_sigprocmask(int how, const unsigned long *set, unsigned long *oldset) __asm__("sigprocmask");
int my_sigprocmask(int how, const unsigned long *set, unsigned long *oldset) {
    int err = my_pthread_sigmask(how, set, oldset);
    return err == 0 ? 0 : -1;
}

__attribute__((constructor))
static void ohos_sigsys_init(void) {
    static const char path[] = "/proc/self/environ";
    static const char k_dbg[] = "OHOS_SIGSYS_DEBUG=1";
    static const char k_test[] = "OHOS_SIGSYS_SELFTEST=1";
    int do_selftest = 0;

    long fd = raw_syscall4(SYS_openat, AT_FDCWD_VAL, (long)path, O_RDONLY_VAL, 0L);
    if (fd >= 0) {
        char buf[4096];
        long carry = 0;
        int skip_long = 0;
        for (;;) {
            long space = (long)(sizeof(buf) - 1) - carry;
            if (space <= 0) {
                carry = 0;
                skip_long = 1;
                space = (long)(sizeof(buf) - 1);
            }
            long n = raw_syscall4(SYS_read, fd, (long)(buf + carry), space, 0L);
            if (n <= 0) break;
            long total = carry + n;
            long pos = 0;
            while (pos < total) {
                long nul = pos;
                while (nul < total && buf[nul] != '\0') nul++;
                if (nul < total) {
                    if (!skip_long) {
                        long elen = nul - pos;
                        if (kv_eq(buf + pos, elen, k_dbg, (long)(sizeof(k_dbg) - 1))) g_debug = 1;
                        if (kv_eq(buf + pos, elen, k_test, (long)(sizeof(k_test) - 1))) do_selftest = 1;
                    }
                    skip_long = 0;
                    pos = nul + 1;
                } else {
                    break;
                }
            }
            if (pos < total) {
                long rem = total - pos;
                if (skip_long || rem >= (long)(sizeof(buf) - 1)) {
                    carry = 0;
                    skip_long = 1;
                } else {
                    volatile unsigned char *dst = (volatile unsigned char *)buf;
                    const volatile unsigned char *src = (const volatile unsigned char *)(buf + pos);
                    for (long k = 0; k < rem; k++) dst[k] = src[k];
                    carry = rem;
                }
            } else {
                carry = 0;
            }
        }
        if (carry > 0 && !skip_long) {
            if (kv_eq(buf, carry, k_dbg, (long)(sizeof(k_dbg) - 1))) g_debug = 1;
            if (kv_eq(buf, carry, k_test, (long)(sizeof(k_test) - 1))) do_selftest = 1;
        }
        raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
    }

    struct k_sigaction sa;
    sa.handler = (void *)sigsys_handler;
    sa.flags = SA_SIGINFO_VAL | SA_ONSTACK_VAL | SA_NODEFER_VAL;
    sa.restorer = NULL;
    sa.mask = 0UL;
    long rc = raw_syscall4(SYS_rt_sigaction, (long)SIGSYS_NUM, (long)&sa, 0L, 8L);
    if (g_debug) {
        static const char msg_inst[] = "[ohos-sigsys] v1.0 installed rc=";
        raw_write_str(msg_inst, (long)(sizeof(msg_inst) - 1));
        raw_write_dec(rc);
    }

    /* Ensure SIGSYS is unblocked */
    unsigned long unblock = SIGSYS_MASK_BIT;
    (void)raw_syscall4(SYS_rt_sigprocmask, 1L /* SIG_UNBLOCK */, (long)&unblock, 0L, 8L);

    if (do_selftest) {
        long r425 = raw_syscall4(425L, 0L, 0L, 0L, 0L);
        raw_write_str("[ohos-sigsys] selftest 425 rc=", 30);
        raw_write_dec(r425);
        long r293 = raw_syscall4(293L, 0L, 0L, 0L, 0L);
        raw_write_str("[ohos-sigsys] selftest 293 rc=", 30);
        raw_write_dec(r293);
    }
}
