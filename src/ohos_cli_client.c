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
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CLIENT_VERSION "1.0.0"
#define DEFAULT_HOST   "127.0.0.1"
#define DEFAULT_PORT   19380
#define MAX_TOKEN_LEN  512
#define MAX_FRAME_LEN  (16U * 1024U * 1024U)

static volatile sig_atomic_t g_pending_sig = 0;

static void on_fwd_sig(int sig) {
    g_pending_sig = sig;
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

static int send_frame(int fd, uint8_t type, const void *data, uint32_t len) {
    uint8_t hdr[5];
    hdr[0] = type;
    uint32_t be = htonl(len);
    memcpy(hdr + 1, &be, 4);
    if (write_all(fd, hdr, 5) < 0) return -1;
    if (len > 0 && write_all(fd, data, len) < 0) return -1;
    return 0;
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

static int has_ctrl_chars(const char *s, int forbid_tab) {
    if (!s) return 0;
    for (; *s; s++) {
        if (*s == '\r' || *s == '\n') return 1;
        if (forbid_tab && *s == '\t') return 1;
    }
    return 0;
}

static int parse_port(const char *s) {
    if (!s || !*s) return -1;
    char *endp = NULL;
    errno = 0;
    long v = strtol(s, &endp, 10);
    if (errno != 0 || !endp || *endp != '\0' || v < 1 || v > 65535) return -1;
    return (int)v;
}

static int read_port_file(const char *path) {
    char buf[64];
    if (read_token_file(path, buf, sizeof(buf)) != 0) return -1;
    return parse_port(buf);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void print_usage(const char *prog) {
    fprintf(stdout,
            "ohos-cli-client v%s — Native client for ohos-cli-bridge\n"
            "Usage:\n"
            "  %s [options] --ping\n"
            "  %s [options] --info\n"
            "  %s [options] [--] <cmd> [args...]\n"
            "Options:\n"
            "  --host <ip>          Bridge host (default: %s)\n"
            "  --port <port>        Bridge port (default: %d)\n"
            "  --token <token>      Auth token string\n"
            "  --token-file <path>  Auth token file (default: ~/.local/share/ohos-cli-bridge.token)\n"
            "  --cwd <dir>          Remote working directory\n"
            "  --stdin              Force forwarding interactive TTY stdin\n"
            "  --ping               Send built-in __ping and print RTT\n"
            "  --info               Send built-in __info and print JSON\n"
            "  -v, --version        Print version and exit\n"
            "  -h, --help           Show this help\n",
            CLIENT_VERSION, prog, prog, prog, DEFAULT_HOST, DEFAULT_PORT);
}

int main(int argc, char **argv) {
    const char *host = DEFAULT_HOST;
    int port = DEFAULT_PORT;
    int port_explicit = 0;
    const char *token_arg = NULL;
    const char *explicit_token_file = NULL;
    const char *env_token_file = getenv("OHOS_CLI_BRIDGE_TOKEN_FILE");
    const char *cwd = "";
    int mode_ping = 0;
    int mode_info = 0;
    int force_stdin = 0;
    int cmd_idx = argc;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) { cmd_idx = i + 1; break; }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("ohos-cli-client %s\n", CLIENT_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--ping") == 0) { mode_ping = 1; continue; }
        if (strcmp(argv[i], "--info") == 0) { mode_info = 1; continue; }
        if (strcmp(argv[i], "--stdin") == 0) { force_stdin = 1; continue; }
        if (strcmp(argv[i], "--host") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --host requires a value\n"); return 2; }
            host = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --port requires a value\n"); return 2; }
            int p = parse_port(argv[++i]);
            if (p < 0) {
                fprintf(stderr, "error: invalid port (must be 1..65535)\n");
                return 2;
            }
            port = p;
            port_explicit = 1;
            continue;
        }
        if (strcmp(argv[i], "--token") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --token requires a value\n"); return 2; }
            token_arg = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--token-file") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --token-file requires a value\n"); return 2; }
            explicit_token_file = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--cwd") == 0) {
            if (i + 1 >= argc) { fprintf(stderr, "error: --cwd requires a value\n"); return 2; }
            cwd = argv[++i];
            continue;
        }
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "error: unknown option: %s (use -- before commands starting with -)\n", argv[i]);
            return 2;
        }
        cmd_idx = i;
        break;
    }

    if (!port_explicit) {
        const char *home = getenv("HOME");
        if (home && *home) {
            char ppath[1024];
            if (snprintf(ppath, sizeof(ppath), "%s/.local/share/ohos-cli-bridge.port", home) < (int)sizeof(ppath)) {
                int p = read_port_file(ppath);
                if (p > 0) port = p;
            }
        }
    }

    const char *cmd = NULL;
    int cmd_argc = 0;
    char **cmd_argv = NULL;

    if (mode_ping) {
        cmd = "__ping";
    } else if (mode_info) {
        cmd = "__info";
    } else if (cmd_idx < argc) {
        cmd = argv[cmd_idx];
        cmd_argc = argc - cmd_idx - 1;
        cmd_argv = &argv[cmd_idx + 1];
    } else {
        print_usage(argv[0]);
        return 2;
    }

    /* Token resolution: --token -> --token-file -> env -> env file -> default path */
    char token_buf[MAX_TOKEN_LEN];
    const char *token = token_arg;
    if ((!token || !*token) && explicit_token_file && *explicit_token_file) {
        if (read_token_file(explicit_token_file, token_buf, sizeof(token_buf)) != 0) {
            fprintf(stderr, "error: failed to read token file: %s\n", explicit_token_file);
            return 1;
        }
        token = token_buf;
    }
    if (!token || !*token) {
        const char *env_tok = getenv("OHOS_CLI_BRIDGE_TOKEN");
        if (env_tok && *env_tok) token = env_tok;
    }
    if (!token || !*token) {
        if (env_token_file && *env_token_file && read_token_file(env_token_file, token_buf, sizeof(token_buf)) == 0) {
            token = token_buf;
        }
    }
    if (!token || !*token) {
        const char *home = getenv("HOME");
        if (home && *home) {
            char def_path[1024];
            if (snprintf(def_path, sizeof(def_path), "%s/.local/share/ohos-cli-bridge.token", home) < (int)sizeof(def_path) &&
                read_token_file(def_path, token_buf, sizeof(token_buf)) == 0) {
                token = token_buf;
            }
        }
    }
    if (!token || !*token) {
        fprintf(stderr, "error: no auth token found (use --token, --token-file, or start bridge first)\n");
        return 1;
    }

    if (has_ctrl_chars(token, 1) || has_ctrl_chars(cmd, 1) || has_ctrl_chars(cwd, 1)) {
        fprintf(stderr, "error: token/cmd/cwd must not contain tab or newline characters\n");
        return 2;
    }
    for (int i = 0; i < cmd_argc; i++) {
        if (has_ctrl_chars(cmd_argv[i], 0)) {
            fprintf(stderr, "error: argument %d must not contain newline characters\n", i);
            return 2;
        }
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    const char *connect_ip = (strcasecmp(host, "localhost") == 0) ? "127.0.0.1" : host;
    if (inet_pton(AF_INET, connect_ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "error: invalid host IP: %s\n", host);
        close(fd);
        return 1;
    }

    double t0 = now_ms();
    int orig_flags = fcntl(fd, F_GETFL, 0);
    if (orig_flags >= 0) (void)fcntl(fd, F_SETFL, orig_flags | O_NONBLOCK);
    int c_rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (c_rc != 0) {
        if (errno != EINPROGRESS) {
            fprintf(stderr, "error: connect %s:%d failed: %s\n", host, port, strerror(errno));
            close(fd);
            return 1;
        }
        struct pollfd cpfd;
        cpfd.fd = fd;
        cpfd.events = POLLOUT;
        cpfd.revents = 0;
        int pr = poll(&cpfd, 1, 5000);
        if (pr <= 0) {
            fprintf(stderr, "error: connect %s:%d %s\n", host, port, pr == 0 ? "timed out (5s)" : strerror(errno));
            close(fd);
            return 1;
        }
        int so_err = 0;
        socklen_t so_len = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
            fprintf(stderr, "error: connect %s:%d failed: %s\n", host, port, strerror(so_err ? so_err : errno));
            close(fd);
            return 1;
        }
    }
    if (orig_flags >= 0) (void)fcntl(fd, F_SETFL, orig_flags);

    char header[65536];
    int hlen = snprintf(header, sizeof(header), "%s\t%s\t%s\t%d\n", token, cmd, cwd, cmd_argc);
    if (hlen <= 0 || hlen >= (int)sizeof(header) || write_all(fd, header, (size_t)hlen) < 0) {
        fprintf(stderr, "error: failed to send request header\n");
        close(fd);
        return 1;
    }

    for (int i = 0; i < cmd_argc; i++) {
        size_t alen = strlen(cmd_argv[i]);
        if (write_all(fd, cmd_argv[i], alen) < 0 || write_all(fd, "\n", 1) < 0) {
            fprintf(stderr, "error: failed to send argument %d\n", i);
            close(fd);
            return 1;
        }
    }

    signal(SIGINT, on_fwd_sig);
    signal(SIGTERM, on_fwd_sig);
    signal(SIGPIPE, SIG_IGN);

    int stdin_open = (!mode_ping && !mode_info && (force_stdin || !isatty(STDIN_FILENO))) ? 1 : 0;
    if (!stdin_open) {
        (void)send_frame(fd, 0x04, NULL, 0);
    }

    int exit_code = 0;
    int exit_sig = 0;
    int got_exit = 0;
    uint8_t buf[32768];

    while (!got_exit) {
        if (g_pending_sig != 0) {
            int s = (int)g_pending_sig;
            g_pending_sig = 0;
            uint32_t sig_be = htonl((uint32_t)s);
            (void)send_frame(fd, 0x05, &sig_be, 4);
        }

        struct pollfd fds[2];
        int n = 0;
        int idx_sock = n;
        fds[n].fd = fd;
        fds[n].events = POLLIN;
        n++;
        int idx_in = -1;
        if (stdin_open) {
            idx_in = n;
            fds[n].fd = STDIN_FILENO;
            fds[n].events = POLLIN;
            n++;
        }

        int rc = poll(fds, (nfds_t)n, 100);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;

        if (idx_in >= 0 && (fds[idx_in].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(STDIN_FILENO, buf, sizeof(buf));
            if (r <= 0) {
                stdin_open = 0;
                (void)send_frame(fd, 0x04, NULL, 0);
            } else {
                if (send_frame(fd, 0x00, buf, (uint32_t)r) != 0) break;
            }
        }

        if (fds[idx_sock].revents & (POLLIN | POLLHUP | POLLERR)) {
            uint8_t fh[5];
            if (read_all(fd, fh, 5) != 0) break;
            uint8_t ftype = fh[0];
            uint32_t flen_be = 0;
            memcpy(&flen_be, fh + 1, 4);
            uint32_t flen = ntohl(flen_be);
            if (flen > MAX_FRAME_LEN) {
                fprintf(stderr, "error: server frame exceeds max length (%u)\n", flen);
                got_exit = 0;
                goto done;
            }

            if (ftype == 0x03 && flen == 8) {
                uint32_t p[2];
                if (read_all(fd, p, 8) == 0) {
                    exit_code = (int)(int32_t)ntohl(p[0]);
                    exit_sig = (int)(int32_t)ntohl(p[1]);
                    got_exit = 1;
                }
                break;
            }

            uint32_t rem = flen;
            while (rem > 0) {
                size_t chunk = rem > sizeof(buf) ? sizeof(buf) : rem;
                if (read_all(fd, buf, chunk) != 0) { got_exit = 0; rem = 0; goto done; }
                if (ftype == 0x01) {
                    (void)write_all(STDOUT_FILENO, buf, chunk);
                } else if (ftype == 0x02) {
                    (void)write_all(STDERR_FILENO, buf, chunk);
                }
                rem -= (uint32_t)chunk;
            }
        }
    }

done:
    close(fd);
    if (mode_ping && got_exit && exit_code == 0) {
        fprintf(stderr, "[rtt=%.2f ms]\n", now_ms() - t0);
    }
    if (!got_exit) {
        fprintf(stderr, "error: connection closed before exit frame\n");
        return 1;
    }
    if (exit_sig > 0) return 128 + exit_sig;
    return exit_code;
}
