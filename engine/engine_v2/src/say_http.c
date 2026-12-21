#include "say_stdlib.h"
#include "say_vm.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET say_sock_t;
#define SAY_INVALID_SOCK INVALID_SOCKET
#define say_close_sock(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int say_sock_t;
#define SAY_INVALID_SOCK (-1)
#define say_close_sock(s) close(s)
#endif

static void say_http_send(say_sock_t cfd, int status, const char *status_text,
                          const char *ctype, const char *body, size_t blen) {
    char hdr[1024];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Content-Security-Policy: default-src 'self'\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "Connection: close\r\n\r\n",
        status, status_text, ctype, blen);
    if (hlen > 0) (void)send(cfd, hdr, (int)hlen, 0);
    if (body && blen > 0) (void)send(cfd, body, (int)blen, 0);
}

static size_t parse_content_length(const char *headers) {
    const char *p = headers;
    while (*p) {
        if (tolower((unsigned char)p[0]) == 'c') {
            static const char key[] = "content-length:";
            size_t klen = sizeof(key) - 1;
            bool match = true;
            for (size_t i = 0; i < klen; i++) {
                if (tolower((unsigned char)p[i]) != key[i]) { match = false; break; }
            }
            if (match) {
                p += klen;
                while (*p == ' ' || *p == '\t') p++;
                long v = strtol(p, NULL, 10);
                if (v < 0) return 0;
                if (v > 65536) return 65536;
                return (size_t)v;
            }
        }
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

static const char *detect_ctype(Value ret, const char *body, size_t blen) {
    if (is_obj_type(ret, OBJ_LIST) || is_obj_type(ret, OBJ_MAP)) {
        return "application/json; charset=utf-8";
    }
    if (blen > 0) {
        size_t i = 0;
        while (i < blen && isspace((unsigned char)body[i])) i++;
        if (i < blen && (body[i] == '{' || body[i] == '['))
            return "application/json; charset=utf-8";
        if (i < blen && body[i] == '<')
            return "text/html; charset=utf-8";
    }
    return "text/plain; charset=utf-8";
}

bool say_http_serve(SayVM *vm, int port, int max_reqs, SourceSpan span) {
    if (!say_sandbox_can_net(vm, span, "serve on port")) return false;
    if (port <= 0 || port > 65535) {
        say_vm_runtime_error(vm, span, "Port must be between 1 and 65535.", NULL);
        return false;
    }

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        say_vm_runtime_error(vm, span, "Winsock initialization failed.", NULL);
        return false;
    }
#endif

    say_sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == SAY_INVALID_SOCK) {
        say_vm_runtime_error(vm, span, "Could not create HTTP socket.", NULL);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 16) != 0) {
        say_close_sock(srv);
#ifdef _WIN32
        WSACleanup();
#endif
        say_vm_runtime_error(vm, span, "Could not bind/listen on HTTP port.",
                             "Try a different port number (e.g. 8080 or 9090).");
        return false;
    }

    if (vm->out) {
        fprintf(vm->out, "Say server listening on http://127.0.0.1:%d\n", port);
        fflush(vm->out);
    }

    int served = 0;
    while (max_reqs <= 0 || served < max_reqs) {
        struct sockaddr_in cli;
#ifdef _WIN32
        int clen = sizeof(cli);
#else
        socklen_t clen = sizeof(cli);
#endif
        say_sock_t cs = accept(srv, (struct sockaddr *)&cli, &clen);
        if (cs == SAY_INVALID_SOCK) break;

        char req[65536];
        size_t total = 0;
#ifdef _WIN32
        int r = recv(cs, req, (int)sizeof(req) - 1, 0);
#else
        ssize_t r = recv(cs, req, sizeof(req) - 1, 0);
#endif
        if (r > 0) {
            total = (size_t)r;
            req[total] = '\0';
            char *hdr_end = strstr(req, "\r\n\r\n");
            if (hdr_end) {
                size_t hdr_len = (size_t)(hdr_end + 4 - req);
                size_t cl = parse_content_length(req);
                while (total < hdr_len + cl && total < sizeof(req) - 1) {
#ifdef _WIN32
                    int m = recv(cs, req + total, (int)(sizeof(req) - 1 - total), 0);
#else
                    ssize_t m = recv(cs, req + total, sizeof(req) - 1 - total, 0);
#endif
                    if (m <= 0) break;
                    total += (size_t)m;
                    req[total] = '\0';
                }
            }

            char method[16] = "", path[512] = "";
            if (sscanf(req, "%15s %511s", method, path) == 2) {
                char *q = strchr(path, '?');
                if (q) *q = '\0';

                const char *body_ptr = strstr(req, "\r\n\r\n");
                const char *req_body = body_ptr ? (body_ptr + 4) : "";
                size_t req_body_len = body_ptr ? (total - (size_t)(req_body - req)) : 0;

                ObjFunc *handler = NULL;
                for (size_t i = 0; i < vm->route_count; i++) {
                    if (strcmp(vm->routes[i].method->chars, method) == 0 &&
                        strcmp(vm->routes[i].path->chars, path) == 0) {
                        handler = vm->routes[i].handler;
                        break;
                    }
                }

                if (!handler) {
                    static const char nf[] = "{\"error\":\"Not Found\"}";
                    say_http_send(cs, 404, "Not Found", "application/json; charset=utf-8", nf, sizeof(nf) - 1);
                } else {
                    /* Bind request_body, request_method, request_path inside handler scope */
                    ObjString *k_body = say_string_copy(vm, "request_body", 12);
                    ObjString *k_meth = say_string_copy(vm, "request_method", 14);
                    ObjString *k_path = say_string_copy(vm, "request_path", 12);
                    ObjString *v_body = say_string_copy(vm, req_body, req_body_len);
                    ObjString *v_meth = say_string_copy(vm, method, strlen(method));
                    ObjString *v_path = say_string_copy(vm, path, strlen(path));
                    say_map_set(vm, vm->globals, k_body, val_obj((Obj *)v_body));
                    say_map_set(vm, vm->globals, k_meth, val_obj((Obj *)v_meth));
                    say_map_set(vm, vm->globals, k_path, val_obj((Obj *)v_path));

                    FILE *orig_out = vm->out;
                    FILE *tmp = tmpfile();
                    if (tmp) vm->out = tmp;

                    Value ret = val_nothing();
                    bool ok = say_vm_call_handler(vm, handler, &ret);

                    StrBuf show_out;
                    sb_init(&show_out);
                    if (tmp) {
                        fflush(tmp);
                        fseek(tmp, 0, SEEK_SET);
                        char buf[1024];
                        size_t n;
                        while ((n = fread(buf, 1, sizeof(buf), tmp)) > 0) {
                            sb_append_n(&show_out, buf, n);
                        }
                        fclose(tmp);
                    }
                    vm->out = orig_out;

                    if (!ok) {
                        StrBuf ebody;
                        sb_init(&ebody);
                        sb_append_s(&ebody, "{\"error\":\"");
                        const char *emsg = (vm->last_runtime_err)
                            ? vm->last_runtime_err->chars : "Internal Server Error";
                        for (size_t i = 0; emsg[i]; i++) {
                            if (emsg[i] == '"' || emsg[i] == '\\') sb_append_c(&ebody, '\\');
                            sb_append_c(&ebody, emsg[i]);
                        }
                        sb_append_s(&ebody, "\"}");
                        say_http_send(cs, 500, "Internal Server Error",
                                      "application/json; charset=utf-8", ebody.data, ebody.len);
                        sb_free(&ebody);
                    } else {
                        StrBuf body;
                        sb_init(&body);
                        if (ret.type != VAL_NOTHING) {
                            say_val_to_str(ret, &body, 0);
                        } else if (show_out.len > 0) {
                            sb_append_n(&body, show_out.data, show_out.len);
                        }
                        const char *ctype = detect_ctype(ret, body.data ? body.data : "", body.len);
                        say_http_send(cs, 200, "OK", ctype, body.data ? body.data : "", body.len);
                        sb_free(&body);
                    }
                    sb_free(&show_out);
                }
            }
        }
        say_close_sock(cs);
        served++;
    }

    say_close_sock(srv);
#ifdef _WIN32
    WSACleanup();
#endif
    return true;
}
