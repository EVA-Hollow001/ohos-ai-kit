#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BRIDGE_VERSION    "1.0.0"
#define MAX_CONCURRENT_CLIENTS 32
#define DEFAULT_PORT      19380
#define DEFAULT_ALLOWLIST "agy,traecli"
#define MAX_HEADER        65536
#define MAX_ARGS          128
#define MAX_ARG_LEN       8192
#define MAX_FRAME_LEN     (16U * 1024U * 1024U)
#define MAX_TOKEN_LEN     512

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_active_clients = 0;

static void on_term(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_chld(int sig) {
    (void)sig;
    int saved = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        if (g_active_clients > 0) g_active_clients--;
    }
    errno = saved;
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static int is_allowed_fwd_signal(int sig) {
    return sig == SIGHUP || sig == SIGINT || sig == SIGQUIT ||
           sig == SIGKILL || sig == SIGTERM || sig == SIGUSR1 || sig == SIGUSR2;
}

static ssize_t write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return (ssize_t)off;
}

static int read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_line(int fd, char *out, size_t cap) {
    size_t pos = 0;
    while (pos + 1 < cap) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        if (c == '\n') {
            out[pos] = '\0';
            return (int)pos;
        }
        if (c != '\r') {
            out[pos++] = c;
        }
    }
    out[cap - 1] = '\0';
    return -1;
}

static int consttime_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t n = la > lb ? la : lb;
    unsigned char diff = (unsigned char)(la ^ lb);
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (i < la) ? (unsigned char)a[i] : 0;
        unsigned char cb = (i < lb) ? (unsigned char)b[i] : 0;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0;
}

static int send_frame(int fd, uint8_t type, const void *data, uint32_t len) {
    uint8_t hdr[5];
    hdr[0] = type;
    uint32_t be = htonl(len);
    memcpy(hdr + 1, &be, 4);
    if (write_all(fd, hdr, 5) < 0) return -1;
    if (len > 0 && write_all(fd, data, len) < 0) return -1;
    return 0;
}

static int send_exit(int fd, int32_t code, int32_t sig) {
    uint32_t payload[2];
    payload[0] = htonl((uint32_t)code);
    payload[1] = htonl((uint32_t)sig);
    return send_frame(fd, 0x03, payload, 8);
}

static void graceful_close(int fd) {
    (void)shutdown(fd, SHUT_WR);
    uint8_t drain[512];
    size_t drained = 0;
    while (drained < 4096) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) break;
        ssize_t r = read(fd, drain, sizeof(drain));
        if (r <= 0) break;
        drained += (size_t)r;
    }
    close(fd);
}

static int send_err_and_close(int fd, const char *msg, int32_t code) {
    (void)send_frame(fd, 0x02, msg, (uint32_t)strlen(msg));
    (void)send_exit(fd, code, 0);
    graceful_close(fd);
    return 0;
}

static int json_escape(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    if (!src) src = "";
    for (size_t i = 0; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        const char *esc = NULL;
        char ubuf[8];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20) {
            snprintf(ubuf, sizeof(ubuf), "\\u%04x", c);
            esc = ubuf;
        }
        if (esc) {
            size_t el = strlen(esc);
            if (j + el + 1 >= cap) return -1;
            memcpy(dst + j, esc, el);
            j += el;
        } else {
            if (j + 2 >= cap) return -1;
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
    return 0;
}

static int is_safe_cmd_name(const char *s) {
    if (!s || !*s) return 0;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return 0;
    size_t len = strlen(s);
    if (len > 64) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

static int cmd_in_allowlist(const char *cmd, const char *allowlist) {
    if (!is_safe_cmd_name(cmd) || !allowlist || !*allowlist) return 0;
    const char *p = allowlist;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        size_t item_len = (size_t)(end - start);
        if (item_len == strlen(cmd) && strncmp(start, cmd, item_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int resolve_cmd(const char *cmd, const char *allowlist, char *out, size_t cap) {
    if (!cmd_in_allowlist(cmd, allowlist)) return -1;
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/storage/Users/currentUser";
    int n = snprintf(out, cap, "%s/.local/bin/%s", home, cmd);
    return (n > 0 && n < (int)cap) ? 0 : -1;
}

static int read_token_file(const char *path, char *out, size_t cap) {
    if (!path || !*path || cap < 2) return -1;
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    if (!fgets(out, (int)cap, fp)) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    size_t len = strlen(out);
    while (len > 0 && isspace((unsigned char)out[len - 1])) out[--len] = '\0';
    size_t start = 0;
    while (out[start] && isspace((unsigned char)out[start])) start++;
    if (start > 0) memmove(out, out + start, strlen(out + start) + 1);
    return out[0] ? 0 : -1;
}

static void drain_args(int cfd, int argc) {
    char tmp[MAX_ARG_LEN];
    for (int i = 0; i < argc; i++) {
        if (read_line(cfd, tmp, sizeof(tmp)) < 0) break;
    }
}

static void setup_child_env(int enable_sigsys) {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/storage/Users/currentUser";

    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) {
        char cache_dir[1024];
        char buf[1024];
        if (snprintf(cache_dir, sizeof(cache_dir), "%s/.cache", home) < (int)sizeof(cache_dir)) {
            (void)mkdir(cache_dir, 0700);
        }
        if (snprintf(buf, sizeof(buf), "%s/.cache/cli-tmp", home) < (int)sizeof(buf)) {
            (void)mkdir(buf, 0700);
            (void)setenv("TMPDIR", buf, 1);
        }
    }

    if (enable_sigsys) {
        char so_path[1024];
        if (snprintf(so_path, sizeof(so_path), "%s/.local/lib/libohos_sigsys.so", home) < (int)sizeof(so_path) &&
            access(so_path, R_OK) == 0) {
            const char *cur = getenv("LD_PRELOAD");
            if (!cur || !*cur) {
                (void)setenv("LD_PRELOAD", so_path, 1);
            } else if (!strstr(cur, so_path)) {
                char merged[2048];
                if (snprintf(merged, sizeof(merged), "%s:%s", so_path, cur) < (int)sizeof(merged)) {
                    (void)setenv("LD_PRELOAD", merged, 1);
                }
            }
        }
    }
}

static void handle_client(int cfd, int port, const char *expected_token,
                          const char *allowlist, int enable_sigsys) {
    signal(SIGCHLD, SIG_DFL);
    signal(SIGPIPE, SIG_IGN);

    struct timeval tv;
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char header[MAX_HEADER];
    if (read_line(cfd, header, sizeof(header)) < 0) {
        graceful_close(cfd);
        return;
    }

    /* Request header: TOKEN\tCMD\tCWD\tARGC */
    char *tok = header;
    char *p1 = strchr(tok, '\t');
    if (!p1) { graceful_close(cfd); return; }
    *p1++ = '\0';

    char *cmd = p1;
    char *p2 = strchr(cmd, '\t');
    if (!p2) { graceful_close(cfd); return; }
    *p2++ = '\0';

    char *cwd = p2;
    char *p3 = strchr(cwd, '\t');
    if (!p3) { graceful_close(cfd); return; }
    *p3++ = '\0';

    char *endp = NULL;
    errno = 0;
    long argc_l = strtol(p3, &endp, 10);
    if (p3[0] == '\0' || errno != 0 || !endp || *endp != '\0' || argc_l < 0 || argc_l > MAX_ARGS) {
        (void)send_err_and_close(cfd, "invalid argc\n", 2);
        return;
    }
    int argc = (int)argc_l;

    if (!consttime_eq(tok, expected_token)) {
        (void)send_err_and_close(cfd, "unauthorized token\n", 13);
        return;
    }

    /* Built-in health/introspection commands (never call execv) */
    if (strcmp(cmd, "__ping") == 0) {
        drain_args(cfd, argc);
        char msg[1024];
        int n = snprintf(msg, sizeof(msg),
                         "PONG ohos-cli-bridge/%s allowlist=%s sigsys=%d\n",
                         BRIDGE_VERSION, allowlist, enable_sigsys ? 1 : 0);
        if (n > 0) (void)send_frame(cfd, 0x01, msg, (uint32_t)n);
        (void)send_exit(cfd, 0, 0);
        graceful_close(cfd);
        return;
    }

    if (strcmp(cmd, "__info") == 0) {
        drain_args(cfd, argc);
        const char *home = getenv("HOME");
        if (!home || !*home) home = "/storage/Users/currentUser";
        char esc_allow[1024], esc_home[1024], json[2560];
        if (json_escape(allowlist, esc_allow, sizeof(esc_allow)) != 0 ||
            json_escape(home, esc_home, sizeof(esc_home)) != 0) {
            (void)send_err_and_close(cfd, "info serialization error\n", 1);
            return;
        }
        int n = snprintf(json, sizeof(json),
                         "{\"name\":\"ohos-cli-bridge\",\"version\":\"%s\",\"protocol\":1,"
                         "\"host\":\"127.0.0.1\",\"port\":%d,\"allowlist\":\"%s\","
                         "\"sigsys_enabled\":%s,\"home\":\"%s\"}\n",
                         BRIDGE_VERSION, port, esc_allow,
                         enable_sigsys ? "true" : "false", esc_home);
        if (n > 0) (void)send_frame(cfd, 0x01, json, (uint32_t)n);
        (void)send_exit(cfd, 0, 0);
        graceful_close(cfd);
        return;
    }

    char bin_path[1024];
    if (resolve_cmd(cmd, allowlist, bin_path, sizeof(bin_path)) != 0) {
        (void)send_err_and_close(cfd, "command not allowed\n", 126);
        return;
    }

    if (access(bin_path, X_OK) != 0) {
        char msg[1280];
        snprintf(msg, sizeof(msg), "command not found or not executable: %s\n", bin_path);
        (void)send_err_and_close(cfd, msg, 127);
        return;
    }

    char *argv[MAX_ARGS + 2];
    argv[0] = bin_path;
    for (int i = 0; i < argc; i++) {
        char *arg = (char *)malloc(MAX_ARG_LEN);
        if (!arg || read_line(cfd, arg, MAX_ARG_LEN) < 0) {
            if (arg) free(arg);
            for (int j = 0; j < i; j++) free(argv[j + 1]);
            graceful_close(cfd);
            return;
        }
        argv[i + 1] = arg;
    }
    argv[argc + 1] = NULL;

    /* Clear receive timeout for long-running sessions, but bound send timeout against stalled readers */
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct timeval stv;
    stv.tv_sec = 15;
    stv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

    int in_p[2], out_p[2], err_p[2];
    if (pipe(in_p) != 0 || pipe(out_p) != 0 || pipe(err_p) != 0) {
        for (int i = 0; i < argc; i++) free(argv[i + 1]);
        (void)send_err_and_close(cfd, "pipe failed\n", 1);
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        close(err_p[0]); close(err_p[1]);
        for (int i = 0; i < argc; i++) free(argv[i + 1]);
        (void)send_err_and_close(cfd, "fork failed\n", 1);
        return;
    }

    if (pid == 0) {
        (void)setpgid(0, 0);
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        dup2(err_p[1], STDERR_FILENO);
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        close(err_p[0]); close(err_p[1]);
        close(cfd);

        if (cwd[0] != '\0') {
            if (chdir(cwd) != 0) {
                dprintf(STDERR_FILENO, "chdir(%s) failed: %s\n", cwd, strerror(errno));
                _exit(125);
            }
        }
        setup_child_env(enable_sigsys);
        execv(bin_path, argv);
        dprintf(STDERR_FILENO, "execv(%s) failed: %s\n", bin_path, strerror(errno));
        _exit(127);
    }

    close(in_p[0]);
    close(out_p[1]);
    close(err_p[1]);

    int in_fd = in_p[1];
    int out_fd = out_p[0];
    int err_fd = err_p[0];
    int in_fl = fcntl(in_fd, F_GETFL, 0);
    if (in_fl >= 0) (void)fcntl(in_fd, F_SETFL, in_fl | O_NONBLOCK);
    uint8_t *in_buf = NULL;
    size_t in_off = 0, in_len = 0, in_cap = 0;
    int in_eof_pending = 0;
    int sock_open = 1;
    int64_t kill_deadline = 0;
    int sigkill_sent = 0;
    uint8_t buf[32768];

    while (out_fd >= 0 || err_fd >= 0) {
        struct pollfd fds[4];
        int n = 0;
        int idx_sock = -1, idx_in = -1, idx_out = -1, idx_err = -1;

        if (sock_open && in_len == 0) {
            idx_sock = n;
            fds[n].fd = cfd;
            fds[n].events = POLLIN;
            n++;
        }
        if (in_fd >= 0 && in_len > 0) {
            idx_in = n;
            fds[n].fd = in_fd;
            fds[n].events = POLLOUT;
            n++;
        }
        if (out_fd >= 0) {
            idx_out = n;
            fds[n].fd = out_fd;
            fds[n].events = POLLIN;
            n++;
        }
        if (err_fd >= 0) {
            idx_err = n;
            fds[n].fd = err_fd;
            fds[n].events = POLLIN;
            n++;
        }

        int timeout_ms = -1;
        if (!sock_open) {
            int64_t rem = kill_deadline - mono_ms();
            if (rem <= 0) {
                if (!sigkill_sent) {
                    kill(-pid, SIGKILL);
                    sigkill_sent = 1;
                    kill_deadline = mono_ms() + 500;
                    timeout_ms = 500;
                } else {
                    if (out_fd >= 0) { close(out_fd); out_fd = -1; }
                    if (err_fd >= 0) { close(err_fd); err_fd = -1; }
                    break;
                }
            } else {
                timeout_ms = (int)rem;
            }
        }

        int rc = poll(fds, (nfds_t)n, timeout_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) {
            continue;
        }

        if (idx_in >= 0 && (fds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            while (in_len > 0) {
                ssize_t wn = write(in_fd, in_buf + in_off, in_len);
                if (wn > 0) {
                    in_off += (size_t)wn;
                    in_len -= (size_t)wn;
                    if (in_len == 0) in_off = 0;
                } else if (wn < 0 && errno == EINTR) {
                    continue;
                } else if (wn < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    break;
                } else {
                    close(in_fd);
                    in_fd = -1;
                    in_off = 0;
                    in_len = 0;
                    in_eof_pending = 0;
                    break;
                }
            }
            if (in_fd >= 0 && in_len == 0 && in_eof_pending) {
                close(in_fd);
                in_fd = -1;
                in_eof_pending = 0;
            }
        }

        if (idx_sock >= 0 && (fds[idx_sock].revents & (POLLIN | POLLHUP | POLLERR))) {
            uint8_t fh[5];
            if (read_all(cfd, fh, 5) != 0) {
                if (sock_open) {
                    sock_open = 0;
                    if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                    in_off = 0; in_len = 0; in_eof_pending = 0;
                    kill(-pid, SIGTERM);
                    kill_deadline = mono_ms() + 3000;
                }
            } else {
                uint8_t ftype = fh[0];
                uint32_t flen_be = 0;
                memcpy(&flen_be, fh + 1, 4);
                uint32_t flen = ntohl(flen_be);

                if (flen > MAX_FRAME_LEN) {
                    const char *msg = "frame too large\n";
                    (void)send_frame(cfd, 0x02, msg, (uint32_t)strlen(msg));
                    if (sock_open) {
                        sock_open = 0;
                        if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                        in_off = 0; in_len = 0; in_eof_pending = 0;
                        kill(-pid, SIGTERM);
                        kill_deadline = mono_ms() + 3000;
                    }
                } else if (ftype == 0x00) {
                    if (in_fd >= 0 && flen > 0) {
                        if (flen > in_cap) {
                            uint8_t *nb = (uint8_t *)realloc(in_buf, flen);
                            if (!nb) {
                                const char *msg = "out of memory\n";
                                (void)send_frame(cfd, 0x02, msg, (uint32_t)strlen(msg));
                                sock_open = 0;
                                close(in_fd); in_fd = -1;
                                in_off = 0; in_len = 0; in_eof_pending = 0;
                                kill(-pid, SIGTERM);
                                kill_deadline = mono_ms() + 3000;
                            } else {
                                in_buf = nb;
                                in_cap = flen;
                            }
                        }
                        if (sock_open && in_fd >= 0) {
                            if (read_all(cfd, in_buf, flen) != 0) {
                                sock_open = 0;
                                close(in_fd); in_fd = -1;
                                in_off = 0; in_len = 0; in_eof_pending = 0;
                                kill(-pid, SIGTERM);
                                kill_deadline = mono_ms() + 3000;
                            } else {
                                in_off = 0;
                                in_len = flen;
                                while (in_len > 0) {
                                    ssize_t wn = write(in_fd, in_buf + in_off, in_len);
                                    if (wn > 0) {
                                        in_off += (size_t)wn;
                                        in_len -= (size_t)wn;
                                        if (in_len == 0) in_off = 0;
                                    } else if (wn < 0 && errno == EINTR) {
                                        continue;
                                    } else if (wn < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                                        break;
                                    } else {
                                        close(in_fd);
                                        in_fd = -1;
                                        in_off = 0;
                                        in_len = 0;
                                        in_eof_pending = 0;
                                        break;
                                    }
                                }
                            }
                        }
                    } else {
                        uint32_t rem = flen;
                        while (rem > 0) {
                            size_t chunk = rem > sizeof(buf) ? sizeof(buf) : rem;
                            if (read_all(cfd, buf, chunk) != 0) {
                                if (sock_open) {
                                    sock_open = 0;
                                    kill(-pid, SIGTERM);
                                    kill_deadline = mono_ms() + 3000;
                                }
                                break;
                            }
                            rem -= (uint32_t)chunk;
                        }
                    }
                } else if (ftype == 0x04) {
                    if (in_fd >= 0) {
                        if (in_len > 0) in_eof_pending = 1;
                        else { close(in_fd); in_fd = -1; }
                    }
                } else if (ftype == 0x05 && flen == 4) {
                    uint32_t sig_be = 0;
                    if (read_all(cfd, &sig_be, 4) == 0) {
                        int sig = (int)ntohl(sig_be);
                        if (is_allowed_fwd_signal(sig)) kill(-pid, sig);
                    } else if (sock_open) {
                        sock_open = 0;
                        if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                        in_off = 0; in_len = 0; in_eof_pending = 0;
                        kill(-pid, SIGTERM);
                        kill_deadline = mono_ms() + 3000;
                    }
                } else {
                    uint32_t rem = flen;
                    while (rem > 0) {
                        size_t chunk = rem > sizeof(buf) ? sizeof(buf) : rem;
                        if (read_all(cfd, buf, chunk) != 0) {
                            if (sock_open) {
                                sock_open = 0;
                                if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                                in_off = 0; in_len = 0; in_eof_pending = 0;
                                kill(-pid, SIGTERM);
                                kill_deadline = mono_ms() + 3000;
                            }
                            break;
                        }
                        rem -= (uint32_t)chunk;
                    }
                }
            }
        }

        if (idx_out >= 0 && (fds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(out_fd, buf, sizeof(buf));
            if (r <= 0) {
                close(out_fd);
                out_fd = -1;
            } else if (sock_open && send_frame(cfd, 0x01, buf, (uint32_t)r) != 0) {
                sock_open = 0;
                if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                in_off = 0; in_len = 0; in_eof_pending = 0;
                kill(-pid, SIGTERM);
                kill_deadline = mono_ms() + 3000;
            }
        }

        if (idx_err >= 0 && (fds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(err_fd, buf, sizeof(buf));
            if (r <= 0) {
                close(err_fd);
                err_fd = -1;
            } else if (sock_open && send_frame(cfd, 0x02, buf, (uint32_t)r) != 0) {
                sock_open = 0;
                if (in_fd >= 0) { close(in_fd); in_fd = -1; }
                in_off = 0; in_len = 0; in_eof_pending = 0;
                kill(-pid, SIGTERM);
                kill_deadline = mono_ms() + 3000;
            }
        }
    }

    free(in_buf);
    if (in_fd >= 0) { close(in_fd); in_fd = -1; }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    if (sock_open) {
        int32_t code = 0, sig = 0;
        if (WIFEXITED(status)) code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) { code = -1; sig = WTERMSIG(status); }
        (void)send_exit(cfd, code, sig);
    }

    for (int i = 0; i < argc; i++) free(argv[i + 1]);
    graceful_close(cfd);
}

static int parse_port(const char *s) {
    if (!s || !*s) return -1;
    char *endp = NULL;
    errno = 0;
    long v = strtol(s, &endp, 10);
    if (errno != 0 || !endp || *endp != '\0' || v < 1 || v > 65535) return -1;
    return (int)v;
}

static void print_usage(const char *prog) {
    fprintf(stdout,
            "ohos-cli-bridge v%s — Loopback CLI bridge daemon for HarmonyOS 7\n"
            "Usage: %s [options] [port]\n"
            "Options:\n"
            "  --port <port>        Listen port on 127.0.0.1 (default: %d)\n"
            "  --token-file <path>  Read bridge token from file (preferred over env)\n"
            "  --sigsys             Inject ~/.local/lib/libohos_sigsys.so into children\n"
            "  -v, --version        Print version and exit\n"
            "  -h, --help           Show this help\n"
            "Environment:\n"
            "  OHOS_CLI_BRIDGE_TOKEN       Auth token (fallback if no token file)\n"
            "  OHOS_CLI_BRIDGE_TOKEN_FILE  Path to auth token file\n"
            "  OHOS_CLI_BRIDGE_ALLOWLIST   Comma-separated commands (default: %s)\n"
            "  OHOS_CLI_BRIDGE_SIGSYS      Set to 1 to enable SIGSYS preload guard\n",
            BRIDGE_VERSION, prog, DEFAULT_PORT, DEFAULT_ALLOWLIST);
}

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    const char *token_file = getenv("OHOS_CLI_BRIDGE_TOKEN_FILE");
    int enable_sigsys = 0;

    const char *env_sigsys = getenv("OHOS_CLI_BRIDGE_SIGSYS");
    if (env_sigsys && strcmp(env_sigsys, "1") == 0) enable_sigsys = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("ohos-cli-bridge %s\n", BRIDGE_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--sigsys") == 0) {
            enable_sigsys = 1;
            continue;
        }
        if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --port requires a value\n");
                return 2;
            }
            port = parse_port(argv[++i]);
            if (port < 0) {
                fprintf(stderr, "invalid port: %s (must be 1..65535)\n", argv[i]);
                return 2;
            }
            continue;
        }
        if (strcmp(argv[i], "--token-file") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --token-file requires a value\n");
                return 2;
            }
            token_file = argv[++i];
            continue;
        }
        if (isdigit((unsigned char)argv[i][0])) {
            port = parse_port(argv[i]);
            if (port < 0) {
                fprintf(stderr, "invalid port: %s (must be 1..65535)\n", argv[i]);
                return 2;
            }
            continue;
        }
        fprintf(stderr, "unknown option: %s (try --help)\n", argv[i]);
        return 2;
    }

    char token_buf[MAX_TOKEN_LEN];
    const char *token = NULL;
    if (token_file && *token_file) {
        if (read_token_file(token_file, token_buf, sizeof(token_buf)) == 0) {
            token = token_buf;
        } else {
            fprintf(stderr, "[ohos-cli-bridge] WARNING: failed to read token file: %s\n", token_file);
        }
    }
    if (!token || !*token) {
        const char *env_tok = getenv("OHOS_CLI_BRIDGE_TOKEN");
        if (env_tok && *env_tok) token = env_tok;
    }
    if (!token || !*token) {
        fprintf(stderr, "[ohos-cli-bridge] error: no auth token configured. Set --token-file or OHOS_CLI_BRIDGE_TOKEN.\n");
        fflush(stderr);
        return 2;
    }

    const char *allowlist = getenv("OHOS_CLI_BRIDGE_ALLOWLIST");
    if (!allowlist || !*allowlist) allowlist = DEFAULT_ALLOWLIST;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGCHLD, on_chld);

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return 1; }

    int one = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(sfd);
        return 1;
    }
    if (listen(sfd, 16) != 0) {
        perror("listen");
        close(sfd);
        return 1;
    }

    fprintf(stdout, "[ohos-cli-bridge] v%s listening on 127.0.0.1:%d (allowlist: %s, sigsys: %d)\n",
            BRIDGE_VERSION, port, allowlist, enable_sigsys);
    fflush(stdout);

    sigset_t chld_set, old_set;
    sigemptyset(&chld_set);
    sigaddset(&chld_set, SIGCHLD);

    while (!g_stop) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int cfd = accept(sfd, (struct sockaddr *)&cli, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        sigprocmask(SIG_BLOCK, &chld_set, &old_set);
        if (g_active_clients >= MAX_CONCURRENT_CLIENTS) {
            sigprocmask(SIG_SETMASK, &old_set, NULL);
            signal(SIGPIPE, SIG_IGN);
            (void)send_err_and_close(cfd, "server busy\n", 11);
            continue;
        }
        pid_t child = fork();
        if (child == 0) {
            close(sfd);
            sigprocmask(SIG_SETMASK, &old_set, NULL);
            handle_client(cfd, port, token, allowlist, enable_sigsys);
            _exit(0);
        } else if (child > 0) {
            g_active_clients++;
        }
        sigprocmask(SIG_SETMASK, &old_set, NULL);
        close(cfd);
    }

    close(sfd);
    return 0;
}
