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
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ui_assets.h"

#define UI_VERSION      "1.0.0"
#define MAX_CONCURRENT_CLIENTS 16
#define DEFAULT_PORT    19381
#define MAX_REQ_BYTES   65536
#define MAX_OUT_BYTES   (512 * 1024)
#define MAX_EXEC_ARGS   64
#define MAX_LOG_BYTES   32768
#define CMD_TIMEOUT_MS  30000
#define READ_DEADLINE_MS 6000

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

static int consttime_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    size_t la = strlen(a), lb = strlen(b);
    size_t n = la > lb ? la : lb;
    unsigned char diff = (unsigned char)(la ^ lb);
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (i < la) ? (unsigned char)a[i] : 0;
        unsigned char cb = (i < lb) ? (unsigned char)b[i] : 0;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0;
}

static int read_token_file(const char *path, char *out, size_t cap) {
    if (!path || !*path || cap < 2) return -1;
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    if (!fgets(out, (int)cap, fp)) { fclose(fp); return -1; }
    fclose(fp);
    size_t len = strlen(out);
    while (len > 0 && isspace((unsigned char)out[len - 1])) out[--len] = '\0';
    size_t start = 0;
    while (out[start] && isspace((unsigned char)out[start])) start++;
    if (start > 0) memmove(out, out + start, strlen(out + start) + 1);
    return out[0] ? 0 : -1;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_init(StrBuf *sb) {
    sb->cap = 1024;
    sb->len = 0;
    sb->data = (char *)malloc(sb->cap);
    if (sb->data) sb->data[0] = '\0';
}

static void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static int sb_reserve(StrBuf *sb, size_t extra) {
    if (!sb->data) return -1;
    if (sb->len + extra + 1 <= sb->cap) return 0;
    size_t nc = sb->cap * 2;
    while (nc < sb->len + extra + 1) nc *= 2;
    char *nd = (char *)realloc(sb->data, nc);
    if (!nd) return -1;
    sb->data = nd;
    sb->cap = nc;
    return 0;
}

static void sb_append(StrBuf *sb, const char *s, size_t n) {
    if (sb_reserve(sb, n) != 0) return;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_puts(StrBuf *sb, const char *s) {
    sb_append(sb, s, strlen(s));
}

static void sb_json_str(StrBuf *sb, const char *s) {
    sb_append(sb, "\"", 1);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') sb_puts(sb, "\\\"");
        else if (c == '\\') sb_puts(sb, "\\\\");
        else if (c == '\b') sb_puts(sb, "\\b");
        else if (c == '\f') sb_puts(sb, "\\f");
        else if (c == '\n') sb_puts(sb, "\\n");
        else if (c == '\r') sb_puts(sb, "\\r");
        else if (c == '\t') sb_puts(sb, "\\t");
        else if (c < 0x20) {
            char u[8];
            snprintf(u, sizeof(u), "\\u%04x", c);
            sb_puts(sb, u);
        } else {
            char ch = (char)c;
            sb_append(sb, &ch, 1);
        }
    }
    sb_append(sb, "\"", 1);
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static int has_ctrl_chars(const char *s, int forbid_tab) {
    if (!s) return 0;
    for (; *s; s++) {
        if (*s == '\r' || *s == '\n') return 1;
        if (forbid_tab && *s == '\t') return 1;
    }
    return 0;
}

static int is_loopback_host(const char *host) {
    if (!host || !*host) return 0;
    if (strncasecmp(host, "127.0.0.1", 9) == 0 && (host[9] == '\0' || host[9] == ':')) return 1;
    if (strncasecmp(host, "localhost", 9) == 0 && (host[9] == '\0' || host[9] == ':')) return 1;
    return 0;
}

static int is_loopback_origin(const char *origin) {
    if (!origin || !*origin) return 1;
    const char *p = NULL;
    if (strncasecmp(origin, "http://", 7) == 0) p = origin + 7;
    else if (strncasecmp(origin, "https://", 8) == 0) p = origin + 8;
    else return 0;
    if (strncasecmp(p, "127.0.0.1", 9) == 0 && (p[9] == '\0' || p[9] == ':' || p[9] == '/')) return 1;
    if (strncasecmp(p, "localhost", 9) == 0 && (p[9] == '\0' || p[9] == ':' || p[9] == '/')) return 1;
    return 0;
}

static long long get_file_size(const char *path) {
    struct stat st;
    if (!path || stat(path, &st) != 0 || st.st_size < 0) return 0;
    return (long long)st.st_size;
}

static int parse_port(const char *s) {
    if (!s || !*s) return -1;
    char *endp = NULL;
    errno = 0;
    long v = strtol(s, &endp, 10);
    if (errno != 0 || !endp || *endp != '\0' || v < 1 || v > 65535) return -1;
    return (int)v;
}

static int read_port_file(const char *path, int fallback) {
    char buf[64];
    if (read_token_file(path, buf, sizeof(buf)) != 0) return fallback;
    int p = parse_port(buf);
    return p > 0 ? p : fallback;
}

static int run_argv(char *const argv[], StrBuf *out, StrBuf *err, int own_pgroup) {
    int out_p[2], err_p[2];
    if (pipe(out_p) != 0 || pipe(err_p) != 0) {
        sb_puts(err, "pipe failed\n");
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(out_p[0]); close(out_p[1]);
        close(err_p[0]); close(err_p[1]);
        sb_puts(err, "fork failed\n");
        return 1;
    }

    if (pid == 0) {
        if (own_pgroup) (void)setpgid(0, 0);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); close(devnull); }
        dup2(out_p[1], STDOUT_FILENO);
        dup2(err_p[1], STDERR_FILENO);
        close(out_p[0]); close(out_p[1]);
        close(err_p[0]); close(err_p[1]);
        execv(argv[0], argv);
        dprintf(STDERR_FILENO, "execv(%s) failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }

    close(out_p[1]);
    close(err_p[1]);
    int out_fd = out_p[0];
    int err_fd = err_p[0];
    char buf[8192];
    int timed_out = 0;
    int64_t deadline = mono_ms() + CMD_TIMEOUT_MS;

    while (out_fd >= 0 || err_fd >= 0) {
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) {
            timed_out = 1;
            break;
        }
        struct pollfd fds[2];
        int n = 0, io = -1, ie = -1;
        if (out_fd >= 0) { io = n; fds[n].fd = out_fd; fds[n].events = POLLIN; n++; }
        if (err_fd >= 0) { ie = n; fds[n].fd = err_fd; fds[n].events = POLLIN; n++; }
        int rc = poll(fds, (nfds_t)n, (int)rem);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) {
            timed_out = 1;
            break;
        }
        if (io >= 0 && (fds[io].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(out_fd, buf, sizeof(buf));
            if (r <= 0) { close(out_fd); out_fd = -1; }
            else if (out->len < MAX_OUT_BYTES) sb_append(out, buf, (size_t)r);
        }
        if (ie >= 0 && (fds[ie].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(err_fd, buf, sizeof(buf));
            if (r <= 0) { close(err_fd); err_fd = -1; }
            else if (err->len < MAX_OUT_BYTES) sb_append(err, buf, (size_t)r);
        }
    }
    if (out_fd >= 0) close(out_fd);
    if (err_fd >= 0) close(err_fd);

    int status = 0;
    if (timed_out) {
        pid_t kill_target = own_pgroup ? -pid : pid;
        kill(kill_target, SIGTERM);
        int reaped = 0;
        for (int i = 0; i < 10; i++) {
            pid_t wr = waitpid(pid, &status, WNOHANG);
            if (wr == pid) { reaped = 1; break; }
            struct timespec ts = { 0, 100 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
        if (!reaped) {
            kill(kill_target, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
        sb_puts(err, "[timeout] command exceeded 30s limit\n");
        return 124;
    }

    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

static void send_http(int fd, int status, const char *reason, const char *ctype,
                      const void *body, size_t body_len) {
    char hdr[640];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\n"
                     "X-Frame-Options: SAMEORIGIN\r\n"
                     "Referrer-Policy: no-referrer\r\n"
                     "Connection: close\r\n\r\n",
                     status, reason, ctype, body_len);
    if (n > 0) (void)write_all(fd, hdr, (size_t)n);
    if (body_len > 0) (void)write_all(fd, body, body_len);
}

static void send_json_cmd_result(int fd, int status, int exit_code, const StrBuf *out, const StrBuf *err) {
    StrBuf jb;
    sb_init(&jb);
    char num[32];
    snprintf(num, sizeof(num), "{\"exit_code\":%d,\"stdout\":", exit_code);
    sb_puts(&jb, num);
    sb_json_str(&jb, out->data ? out->data : "");
    sb_puts(&jb, ",\"stderr\":");
    sb_json_str(&jb, err->data ? err->data : "");
    sb_puts(&jb, "}");
    send_http(fd, status, status == 200 ? "OK" : "Error", "application/json; charset=utf-8", jb.data, jb.len);
    sb_free(&jb);
}

static void send_json_err(int fd, int status, const char *reason, const char *msg) {
    StrBuf jb;
    sb_init(&jb);
    sb_puts(&jb, "{\"error\":");
    sb_json_str(&jb, msg);
    sb_puts(&jb, "}");
    send_http(fd, status, reason, "application/json; charset=utf-8", jb.data, jb.len);
    sb_free(&jb);
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        if (src[i] == '+') {
            dst[j++] = ' ';
        } else if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            int h1 = hexval(src[i + 1]), h2 = hexval(src[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                dst[j++] = (char)((h1 << 4) | h2);
                i += 2;
            } else {
                dst[j++] = src[i];
            }
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static int get_query_param(const char *query, const char *key, char *out, size_t cap) {
    if (!query || !*query) return -1;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t part_len = amp ? (size_t)(amp - p) : strlen(p);
        if (part_len > klen + 1 && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char raw[2048];
            size_t vlen = part_len - klen - 1;
            if (vlen >= sizeof(raw)) vlen = sizeof(raw) - 1;
            memcpy(raw, p + klen + 1, vlen);
            raw[vlen] = '\0';
            url_decode(raw, out, cap);
            return 0;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return -1;
}

static const char *get_header(const char *req, const char *name, char *out, size_t cap) {
    size_t nlen = strlen(name);
    const char *line = strstr(req, "\r\n");
    if (!line) return NULL;
    line += 2;
    while (*line && !(line[0] == '\r' && line[1] == '\n')) {
        const char *eol = strstr(line, "\r\n");
        if (!eol) break;
        if ((size_t)(eol - line) > nlen + 1 &&
            strncasecmp(line, name, nlen) == 0 && line[nlen] == ':') {
            const char *v = line + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t vl = (size_t)(eol - v);
            if (vl >= cap) vl = cap - 1;
            memcpy(out, v, vl);
            out[vl] = '\0';
            return out;
        }
        line = eol + 2;
    }
    return NULL;
}

/* Strict top-level JSON object parser (avoids substring matches inside values/nested objects) */
static int json_parse_string(const char *p, char *out, size_t cap, const char **endp) {
    if (*p != '"') return -1;
    p++;
    size_t j = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\' && *p) {
            char e = *p++;
            if (e == '"' || e == '\\' || e == '/') c = (unsigned char)e;
            else if (e == 'b') c = '\b';
            else if (e == 'f') c = '\f';
            else if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else if (e == 'u' && p[0] && p[1] && p[2] && p[3]) {
                int h0 = hexval(p[0]), h1 = hexval(p[1]), h2 = hexval(p[2]), h3 = hexval(p[3]);
                if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                    unsigned int code = (unsigned int)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    p += 4;
                    if (code >= 0xD800U && code <= 0xDBFFU &&
                        p[0] == '\\' && p[1] == 'u' && p[2] && p[3] && p[4] && p[5]) {
                        int l0 = hexval(p[2]), l1 = hexval(p[3]), l2 = hexval(p[4]), l3 = hexval(p[5]);
                        if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                            unsigned int low = (unsigned int)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                            if (low >= 0xDC00U && low <= 0xDFFFU) {
                                unsigned int cp = 0x10000U + ((code - 0xD800U) << 10) + (low - 0xDC00U);
                                p += 6;
                                if (j + 4 < cap) {
                                    out[j++] = (char)(0xF0U | (cp >> 18));
                                    out[j++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
                                    out[j++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
                                    out[j++] = (char)(0x80U | (cp & 0x3FU));
                                }
                                continue;
                            }
                        }
                    }
                    if (code < 0x80U) {
                        if (j + 1 < cap) out[j++] = (char)code;
                    } else if (code < 0x800U) {
                        if (j + 2 < cap) {
                            out[j++] = (char)(0xC0U | (code >> 6));
                            out[j++] = (char)(0x80U | (code & 0x3FU));
                        }
                    } else {
                        if (j + 3 < cap) {
                            out[j++] = (char)(0xE0U | (code >> 12));
                            out[j++] = (char)(0x80U | ((code >> 6) & 0x3FU));
                            out[j++] = (char)(0x80U | (code & 0x3FU));
                        }
                    }
                    continue;
                }
                c = (unsigned char)e;
            } else {
                c = (unsigned char)e;
            }
        }
        if (j + 1 < cap) out[j++] = (char)c;
    }
    if (*p != '"') return -1;
    out[j] = '\0';
    *endp = p + 1;
    return 0;
}

static const char *json_skip_value(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        if (*p == '"') p++;
        return p;
    }
    if (*p == '{' || *p == '[') {
        int depth = 0;
        int in_str = 0;
        while (*p) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == '"') in_str = 0;
            } else {
                if (*p == '"') in_str = 1;
                else if (*p == '{' || *p == '[') depth++;
                else if (*p == '}' || *p == ']') { depth--; if (depth == 0) return p + 1; }
            }
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

static const char *json_locate_top_key(const char *json, const char *key) {
    const char *p = json;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '{') return NULL;
    p++;
    for (;;) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p == '\0' || *p == '}') return NULL;
        if (*p != '"') return NULL;
        char kbuf[128];
        const char *ep = NULL;
        if (json_parse_string(p, kbuf, sizeof(kbuf), &ep) != 0) return NULL;
        p = ep;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p != ':') return NULL;
        p++;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strcmp(kbuf, key) == 0) return p;
        p = json_skip_value(p);
    }
}

static int json_find_str_field(const char *json, const char *key, char *out, size_t cap) {
    const char *p = json_locate_top_key(json, key);
    if (!p) return -1;
    const char *ep = NULL;
    return json_parse_string(p, out, cap, &ep);
}

static int json_find_str_array(const char *json, const char *key, char *out[], int max_items) {
    const char *p = json_locate_top_key(json, key);
    if (!p || *p != '[') return 0;
    p++;
    int count = 0;
    while (*p && count < max_items) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p == ']') break;
        if (*p != '"') break;
        char *buf = (char *)malloc(4096);
        if (!buf) break;
        const char *ep = NULL;
        if (json_parse_string(p, buf, 4096, &ep) != 0) { free(buf); break; }
        out[count++] = buf;
        p = ep;
    }
    return count;
}

static void expand_tilde(const char *in, const char *home, char *out, size_t cap) {
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        snprintf(out, cap, "%s%s", home, in + 1);
    } else {
        snprintf(out, cap, "%s", in);
    }
}

static void handle_logs(int cfd, const char *home, const char *query) {
    char kind[32], lines_s[16];
    if (get_query_param(query, "kind", kind, sizeof(kind)) != 0 || !kind[0]) {
        snprintf(kind, sizeof(kind), "bridge");
    }
    const char *fname = NULL;
    if (strcmp(kind, "bridge") == 0) fname = "ohos-cli-bridge.log";
    else if (strcmp(kind, "ui") == 0) fname = "ohos-ui-server.log";
    else {
        send_json_err(cfd, 400, "Bad Request", "kind must be bridge or ui");
        return;
    }

    int max_lines = 80;
    if (get_query_param(query, "lines", lines_s, sizeof(lines_s)) == 0) {
        char *endp = NULL;
        errno = 0;
        long lv = strtol(lines_s, &endp, 10);
        if (errno == 0 && endp && *endp == '\0' && lv >= 1 && lv <= 200) max_lines = (int)lv;
    }

    char path[1024];
    snprintf(path, sizeof(path), "%s/.local/share/%s", home, fname);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        StrBuf jb; sb_init(&jb);
        sb_puts(&jb, "{\"kind\":"); sb_json_str(&jb, kind);
        sb_puts(&jb, ",\"exists\":false,\"text\":\"\"}");
        send_http(cfd, 200, "OK", "application/json; charset=utf-8", jb.data, jb.len);
        sb_free(&jb);
        return;
    }

    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0) sz = 0;
    long to_read = sz > MAX_LOG_BYTES ? MAX_LOG_BYTES : sz;
    if (sz > to_read) fseek(fp, sz - to_read, SEEK_SET);
    else fseek(fp, 0, SEEK_SET);

    char *raw = (char *)calloc(1, (size_t)to_read + 1);
    size_t nr = raw ? fread(raw, 1, (size_t)to_read, fp) : 0;
    fclose(fp);
    if (!raw) {
        send_json_err(cfd, 500, "Internal Server Error", "out of memory");
        return;
    }
    raw[nr] = '\0';

    /* Keep only trailing max_lines */
    const char *start = raw;
    int seen = 0;
    for (size_t i = nr; i > 0; i--) {
        if (raw[i - 1] == '\n') {
            seen++;
            if (seen > max_lines) { start = raw + i; break; }
        }
    }
    /* Avoid exposing a broken leading line or orphaned UTF-8 continuation bytes after tail seek */
    if (sz > to_read && start == raw) {
        const char *nl = strchr(start, '\n');
        if (nl && nl[1] != '\0') start = nl + 1;
    }
    while (*start && (((unsigned char)*start & 0xC0U) == 0x80U)) start++;

    /* Redact ?token=... and &token=... segments */
    StrBuf clean; sb_init(&clean);
    const char *p = start;
    while (*p) {
        const char *hq = strstr(p, "?token=");
        const char *ha = strstr(p, "&token=");
        const char *hit = NULL;
        if (hq && ha) hit = (hq < ha) ? hq : ha;
        else hit = hq ? hq : ha;
        if (!hit) { sb_puts(&clean, p); break; }
        sb_append(&clean, p, (size_t)(hit - p));
        sb_append(&clean, hit, 1); /* preserve '?' or '&' */
        sb_puts(&clean, "token=<redacted>");
        p = hit + 7;
        while (*p && *p != '&' && *p != ' ' && *p != '\r' && *p != '\n' && *p != '"' && *p != '\'') p++;
    }

    StrBuf jb; sb_init(&jb);
    sb_puts(&jb, "{\"kind\":"); sb_json_str(&jb, kind);
    sb_puts(&jb, ",\"exists\":true,\"text\":"); sb_json_str(&jb, clean.data ? clean.data : "");
    sb_puts(&jb, "}");
    send_http(cfd, 200, "OK", "application/json; charset=utf-8", jb.data, jb.len);
    sb_free(&jb);
    sb_free(&clean);
    free(raw);
}

static int is_bridge_pid_alive(long pid) {
    if (pid <= 0 || kill((pid_t)pid, 0) != 0) return 0;
    char cmd_path[128];
    snprintf(cmd_path, sizeof(cmd_path), "/proc/%ld/cmdline", pid);
    FILE *cf = fopen(cmd_path, "rb");
    if (!cf) return 1; /* fallback when /proc is restricted by sandbox */
    char cbuf[257];
    size_t n = fread(cbuf, 1, 256, cf);
    fclose(cf);
    if (n == 0) return 1;
    for (size_t i = 0; i < n; i++) {
        if (cbuf[i] == '\0') cbuf[i] = ' ';
    }
    cbuf[n] = '\0';
    return strstr(cbuf, "ohos-cli-bridge") != NULL;
}

static void handle_status(int cfd, const char *home) {
    char pidfile[1024], portfile[1024], tokfile[1024], libso[1024], client[1024];
    char b_bridge[1024], b_audit[1024], b_probe[1024], b_ui[1024];
    snprintf(pidfile, sizeof(pidfile), "%s/.local/share/ohos-cli-bridge.pid", home);
    snprintf(portfile, sizeof(portfile), "%s/.local/share/ohos-cli-bridge.port", home);
    snprintf(tokfile, sizeof(tokfile), "%s/.local/share/ohos-cli-bridge.token", home);
    snprintf(libso, sizeof(libso), "%s/.local/lib/libohos_sigsys.so", home);
    snprintf(client, sizeof(client), "%s/.local/bin/ohos-cli-client", home);
    snprintf(b_bridge, sizeof(b_bridge), "%s/.local/bin/ohos-cli-bridge", home);
    snprintf(b_audit, sizeof(b_audit), "%s/.local/bin/ohos-elf-audit", home);
    snprintf(b_probe, sizeof(b_probe), "%s/.local/bin/probe_mmap", home);
    snprintf(b_ui, sizeof(b_ui), "%s/.local/bin/ohos-ui-server", home);

    int bridge_port = read_port_file(portfile, 19380);
    int running = 0;
    long pid = 0;
    FILE *pf = fopen(pidfile, "r");
    if (pf) {
        if (fscanf(pf, "%ld", &pid) == 1 && is_bridge_pid_alive(pid)) {
            running = 1;
        }
        fclose(pf);
    }

    int sigsys_so = (access(libso, R_OK) == 0);
    int has_bridge = (access(b_bridge, X_OK) == 0);
    int has_client = (access(client, X_OK) == 0);
    int has_audit = (access(b_audit, X_OK) == 0);
    int has_probe = (access(b_probe, X_OK) == 0);
    int has_ui = (access(b_ui, X_OK) == 0);
    int ping_ok = 0;
    int bridge_sigsys_active = 0;
    double ping_rtt_ms = -1.0;
    StrBuf pout, perr;
    sb_init(&pout);
    sb_init(&perr);
    if (running && has_client && access(tokfile, R_OK) == 0) {
        char port_s[16];
        snprintf(port_s, sizeof(port_s), "%d", bridge_port);
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        char *argv[] = { client, "--port", port_s, "--token-file", tokfile, "--ping", NULL };
        if (run_argv(argv, &pout, &perr, 1) == 0 && strstr(pout.data, "PONG") != NULL) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            ping_rtt_ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1000000.0;
            ping_ok = 1;
            if (strstr(pout.data, "sigsys=1") != NULL) bridge_sigsys_active = 1;
        }
    }
    while (pout.len > 0 && (pout.data[pout.len - 1] == '\n' || pout.data[pout.len - 1] == '\r')) {
        pout.data[--pout.len] = '\0';
    }

    struct utsname un;
    const char *arch = (uname(&un) == 0) ? un.machine : "unknown";
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir) tmpdir = "";

    int ui_workers = (int)g_active_clients + 1;
    if (ui_workers < 1) ui_workers = 1;
    if (ui_workers > MAX_CONCURRENT_CLIENTS) ui_workers = MAX_CONCURRENT_CLIENTS;

    StrBuf jb;
    sb_init(&jb);
    char num[1024];
    snprintf(num, sizeof(num),
             "{\"version\":\"%s\",\"bridge_running\":%s,\"bridge_pid\":%ld,\"bridge_port\":%d,"
             "\"bridge_sigsys_active\":%s,\"ping_ok\":%s,\"ping_rtt_ms\":%.2f,\"sigsys_so\":%s,"
             "\"tools\":{\"bridge\":%s,\"client\":%s,\"elf_audit\":%s,"
             "\"probe_mmap\":%s,\"ui_server\":%s,\"sigsys_so\":%s},"
             "\"tool_sizes\":{\"bridge\":%lld,\"client\":%lld,\"elf_audit\":%lld,"
             "\"probe_mmap\":%lld,\"ui_server\":%lld,\"sigsys_so\":%lld},"
             "\"ui_workers\":%d,\"ui_max_workers\":%d,\"arch\":",
             UI_VERSION,
             running ? "true" : "false",
             running ? pid : 0L,
             bridge_port,
             bridge_sigsys_active ? "true" : "false",
             ping_ok ? "true" : "false",
             ping_rtt_ms,
             sigsys_so ? "true" : "false",
             has_bridge ? "true" : "false",
             has_client ? "true" : "false",
             has_audit ? "true" : "false",
             has_probe ? "true" : "false",
             has_ui ? "true" : "false",
             sigsys_so ? "true" : "false",
             has_bridge ? get_file_size(b_bridge) : 0LL,
             has_client ? get_file_size(client) : 0LL,
             has_audit ? get_file_size(b_audit) : 0LL,
             has_probe ? get_file_size(b_probe) : 0LL,
             has_ui ? get_file_size(b_ui) : 0LL,
             sigsys_so ? get_file_size(libso) : 0LL,
             ui_workers,
             MAX_CONCURRENT_CLIENTS);
    sb_puts(&jb, num);
    sb_json_str(&jb, arch);
    sb_puts(&jb, ",\"tmpdir\":");
    sb_json_str(&jb, tmpdir);
    sb_puts(&jb, ",\"ping_output\":");
    sb_json_str(&jb, pout.data ? pout.data : "");
    sb_puts(&jb, "}");

    send_http(cfd, 200, "OK", "application/json; charset=utf-8", jb.data, jb.len);
    sb_free(&jb);
    sb_free(&pout);
    sb_free(&perr);
}

static void handle_client(int cfd, const char *expected_token) {
    struct timeval rtv = { 5, 0 };
    struct timeval wtv = { 10, 0 };
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &wtv, sizeof(wtv));

    char *req = (char *)calloc(1, MAX_REQ_BYTES + 1);
    if (!req) { close(cfd); return; }

    size_t got = 0;
    size_t hdr_end = 0;
    size_t content_len = 0;
    int64_t deadline = mono_ms() + READ_DEADLINE_MS;
    while (got < MAX_REQ_BYTES) {
        if (mono_ms() > deadline) {
            free(req);
            close(cfd);
            return;
        }
        ssize_t r = read(cfd, req + got, MAX_REQ_BYTES - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
        req[got] = '\0';
        if (hdr_end == 0) {
            char *sep = strstr(req, "\r\n\r\n");
            if (sep) {
                hdr_end = (size_t)(sep - req) + 4;
                char cl[64];
                if (get_header(req, "Content-Length", cl, sizeof(cl))) {
                    char *endp = NULL;
                    errno = 0;
                    long v = strtol(cl, &endp, 10);
                    if (errno != 0 || !endp || (*endp != '\0' && !isspace((unsigned char)*endp)) || v < 0) {
                        send_json_err(cfd, 400, "Bad Request", "invalid Content-Length");
                        free(req);
                        close(cfd);
                        return;
                    }
                    if ((size_t)v > MAX_REQ_BYTES - hdr_end) {
                        send_json_err(cfd, 413, "Payload Too Large", "request body too large");
                        free(req);
                        close(cfd);
                        return;
                    }
                    content_len = (size_t)v;
                }
            }
        }
        if (hdr_end > 0 && got >= hdr_end + content_len) break;
    }

    if (hdr_end == 0) {
        free(req);
        close(cfd);
        return;
    }
    if (got < hdr_end + content_len) {
        send_json_err(cfd, 400, "Bad Request", "incomplete request body");
        free(req);
        close(cfd);
        return;
    }

    /* Reject non-loopback Host headers to mitigate DNS rebinding */
    char host_hdr[256];
    const char *hv = get_header(req, "Host", host_hdr, sizeof(host_hdr));
    if (hv && !is_loopback_host(hv)) {
        send_json_err(cfd, 403, "Forbidden", "non-loopback Host header rejected");
        free(req);
        close(cfd);
        return;
    }

    char method[16], full_path[2048];
    method[0] = '\0'; full_path[0] = '\0';
    if (sscanf(req, "%15s %2047s", method, full_path) != 2) {
        send_json_err(cfd, 400, "Bad Request", "malformed request line");
        free(req);
        close(cfd);
        return;
    }

    char path[1024], query[1024];
    query[0] = '\0';
    char *qm = strchr(full_path, '?');
    if (qm) {
        size_t plen = (size_t)(qm - full_path);
        if (plen >= sizeof(path)) plen = sizeof(path) - 1;
        memcpy(path, full_path, plen);
        path[plen] = '\0';
        snprintf(query, sizeof(query), "%s", qm + 1);
    } else {
        snprintf(path, sizeof(path), "%s", full_path);
    }

    const char *body = req + hdr_end;

    /* Public static UI page */
    if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
        send_http(cfd, 200, "OK", "text/html; charset=utf-8", OHOS_UI_HTML, OHOS_UI_HTML_LEN);
        free(req);
        close(cfd);
        return;
    }

    /* Reject non-loopback Origin and require auth token for all API routes */
    if (strncmp(path, "/api/", 5) == 0) {
        char origin_hdr[512];
        const char *ov = get_header(req, "Origin", origin_hdr, sizeof(origin_hdr));
        if (ov && !is_loopback_origin(ov)) {
            send_json_err(cfd, 403, "Forbidden", "non-loopback Origin header rejected");
            free(req);
            close(cfd);
            return;
        }
        char tok_hdr[512];
        const char *tok = get_header(req, "X-OHOS-UI-Token", tok_hdr, sizeof(tok_hdr));
        if (!tok || !consttime_eq(tok, expected_token)) {
            send_json_err(cfd, 401, "Unauthorized", "invalid or missing X-OHOS-UI-Token");
            free(req);
            close(cfd);
            return;
        }
    }

    const char *home = getenv("HOME");
    if (!home || !*home) home = "/storage/Users/currentUser";

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        handle_status(cfd, home);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/logs") == 0) {
        handle_logs(cfd, home, query);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/bridge/start") == 0) {
        char script[1024], sig[16];
        snprintf(script, sizeof(script), "%s/.local/bin/start-cli-bridge.sh", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        int use_sig = (get_query_param(query, "sigsys", sig, sizeof(sig)) == 0 && strcmp(sig, "1") == 0);
        int rc;
        if (use_sig) {
            char *argv[] = { script, "--sigsys", NULL };
            rc = run_argv(argv, &out, &err, 0);
        } else {
            char *argv[] = { script, NULL };
            rc = run_argv(argv, &out, &err, 0);
        }
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/bridge/stop") == 0) {
        char script[1024];
        snprintf(script, sizeof(script), "%s/.local/bin/stop-cli-bridge.sh", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        char *argv[] = { script, NULL };
        int rc = run_argv(argv, &out, &err, 1);
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/bridge/restart") == 0) {
        char stop_script[1024], start_script[1024], sig[16];
        snprintf(stop_script, sizeof(stop_script), "%s/.local/bin/stop-cli-bridge.sh", home);
        snprintf(start_script, sizeof(start_script), "%s/.local/bin/start-cli-bridge.sh", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        char *stop_argv[] = { stop_script, NULL };
        (void)run_argv(stop_argv, &out, &err, 1);
        if (out.len > 0 && out.data[out.len - 1] != '\n') sb_puts(&out, "\n");
        if (err.len > 0 && err.data[err.len - 1] != '\n') sb_puts(&err, "\n");
        int use_sig = (get_query_param(query, "sigsys", sig, sizeof(sig)) == 0 && strcmp(sig, "1") == 0);
        int rc;
        if (use_sig) {
            char *start_argv[] = { start_script, "--sigsys", NULL };
            rc = run_argv(start_argv, &out, &err, 0);
        } else {
            char *start_argv[] = { start_script, NULL };
            rc = run_argv(start_argv, &out, &err, 0);
        }
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/audit") == 0) {
        char raw_target[1024], target[1024], st_flag[16], bin[1024];
        if (get_query_param(query, "path", raw_target, sizeof(raw_target)) != 0 || !raw_target[0]) {
            snprintf(raw_target, sizeof(raw_target), "~/.local/bin");
        }
        expand_tilde(raw_target, home, target, sizeof(target));
        int is_static = (get_query_param(query, "static", st_flag, sizeof(st_flag)) == 0 && strcmp(st_flag, "1") == 0);
        snprintf(bin, sizeof(bin), "%s/.local/bin/ohos-elf-audit", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        int rc;
        if (is_static) {
            char *argv[] = { bin, "--static", "--json", "--", target, NULL };
            rc = run_argv(argv, &out, &err, 1);
        } else {
            char *argv[] = { bin, "--json", "--", target, NULL };
            rc = run_argv(argv, &out, &err, 1);
        }
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/selftest") == 0) {
        char script[1024];
        snprintf(script, sizeof(script), "%s/.local/bin/ohos-run.sh", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        char *argv[] = { script, "--selftest", NULL };
        int rc = run_argv(argv, &out, &err, 1);
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/report") == 0) {
        char script[1024];
        snprintf(script, sizeof(script), "%s/.local/bin/check-env.sh", home);
        StrBuf out, err; sb_init(&out); sb_init(&err);
        char *argv[] = { script, "--report", NULL };
        int rc = run_argv(argv, &out, &err, 1);
        send_json_cmd_result(cfd, 200, rc, &out, &err);
        sb_free(&out); sb_free(&err);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/exec") == 0) {
        char cmd[128], cwd[1024], client[1024], tokfile[1024];
        cmd[0] = '\0'; cwd[0] = '\0';
        if (json_find_str_field(body, "cmd", cmd, sizeof(cmd)) != 0 || !cmd[0]) {
            send_json_err(cfd, 400, "Bad Request", "missing cmd");
        } else {
            (void)json_find_str_field(body, "cwd", cwd, sizeof(cwd));
            char *eargs[MAX_EXEC_ARGS];
            int n_args = json_find_str_array(body, "args", eargs, MAX_EXEC_ARGS);
            int bad_ctrl = has_ctrl_chars(cmd, 1) || has_ctrl_chars(cwd, 1);
            for (int i = 0; i < n_args && !bad_ctrl; i++) {
                if (has_ctrl_chars(eargs[i], 0)) bad_ctrl = 1;
            }
            if (bad_ctrl) {
                for (int i = 0; i < n_args; i++) free(eargs[i]);
                send_json_err(cfd, 400, "Bad Request", "control characters not allowed in cmd/cwd/args");
            } else {
                char portfile[1024], port_s[16];
                snprintf(portfile, sizeof(portfile), "%s/.local/share/ohos-cli-bridge.port", home);
                snprintf(port_s, sizeof(port_s), "%d", read_port_file(portfile, 19380));
                snprintf(client, sizeof(client), "%s/.local/bin/ohos-cli-client", home);
                snprintf(tokfile, sizeof(tokfile), "%s/.local/share/ohos-cli-bridge.token", home);

                char *argv[MAX_EXEC_ARGS + 14];
                int ai = 0;
                argv[ai++] = client;
                argv[ai++] = "--port";
                argv[ai++] = port_s;
                argv[ai++] = "--token-file";
                argv[ai++] = tokfile;
                if (cwd[0]) {
                    argv[ai++] = "--cwd";
                    argv[ai++] = cwd;
                }
                if (strcmp(cmd, "__ping") == 0) {
                    argv[ai++] = "--ping";
                } else if (strcmp(cmd, "__info") == 0) {
                    argv[ai++] = "--info";
                } else {
                    argv[ai++] = "--";
                    argv[ai++] = cmd;
                    for (int i = 0; i < n_args; i++) argv[ai++] = eargs[i];
                }
                argv[ai] = NULL;

                StrBuf out, err; sb_init(&out); sb_init(&err);
                int rc = run_argv(argv, &out, &err, 1);
                send_json_cmd_result(cfd, 200, rc, &out, &err);
                sb_free(&out); sb_free(&err);
                for (int i = 0; i < n_args; i++) free(eargs[i]);
            }
        }
    } else {
        send_json_err(cfd, 404, "Not Found", "route not found");
    }

    free(req);
    close(cfd);
}

static void print_usage(const char *prog) {
    printf("ohos-ui-server v%s — Local Web GUI server for ohos-ai-kit\n"
           "Usage: %s [--port <port>] [--token-file <path>]\n"
           "Binds strictly to 127.0.0.1 (default port: %d).\n",
           UI_VERSION, prog, DEFAULT_PORT);
}

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    const char *token_file = getenv("OHOS_UI_TOKEN_FILE");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { print_usage(argv[0]); return 0; }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) { printf("ohos-ui-server %s\n", UI_VERSION); return 0; }
        if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --port requires a value\n"); return 2; }
            port = parse_port(argv[++i]);
            if (port < 0) { fprintf(stderr, "invalid port: %s (must be 1..65535)\n", argv[i]); return 2; }
            continue;
        }
        if (strcmp(argv[i], "--token-file") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --token-file requires a value\n"); return 2; }
            token_file = argv[++i];
            continue;
        }
        if (isdigit((unsigned char)argv[i][0])) {
            port = parse_port(argv[i]);
            if (port < 0) { fprintf(stderr, "invalid port: %s (must be 1..65535)\n", argv[i]); return 2; }
            continue;
        }
        fprintf(stderr, "unknown option: %s\n", argv[i]);
        return 2;
    }

    char token_buf[512];
    const char *token = NULL;
    if (token_file && *token_file && read_token_file(token_file, token_buf, sizeof(token_buf)) == 0) {
        token = token_buf;
    }
    if (!token) {
        const char *env_tok = getenv("OHOS_UI_TOKEN");
        if (env_tok && *env_tok) token = env_tok;
    }
    if (!token) {
        fprintf(stderr, "[ohos-ui-server] error: no auth token configured. Set --token-file or OHOS_UI_TOKEN.\n");
        return 2;
    }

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

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) { perror("bind"); close(sfd); return 1; }
    if (listen(sfd, 16) != 0) { perror("listen"); close(sfd); return 1; }

    printf("[ohos-ui-server] v%s listening on http://127.0.0.1:%d/\n", UI_VERSION, port);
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
            send_json_err(cfd, 503, "Service Unavailable", "server busy");
            close(cfd);
            continue;
        }
        pid_t child = fork();
        if (child == 0) {
            close(sfd);
            signal(SIGCHLD, SIG_DFL);
            sigprocmask(SIG_SETMASK, &old_set, NULL);
            handle_client(cfd, token);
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
