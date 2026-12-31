// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// A port forward asked from the home router (UPnP IGD), so a player on a
// mobile network can reach the console. Included by play.c.
#pragma once

static struct {
    pthread_mutex_t lock;
    int ok;
    struct sockaddr_in router;
    char path[256], type[96];
    char self[20], external[20];
} g_upnp = { .lock = PTHREAD_MUTEX_INITIALIZER };

// one request to the router; the reply (headers and all) lands in out
static int upnp_http(const struct sockaddr_in *to, const char *request, char *out, int size, char *self) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct timeval tv = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (__real_connect(s, (const struct sockaddr *)to, sizeof(*to)) < 0) { close(s); return -1; }
    if (self) {
        struct sockaddr_in me;
        socklen_t len = sizeof(me);
        if (!getsockname(s, (struct sockaddr *)&me, &len)) inet_ntop(AF_INET, &me.sin_addr, self, 20);
    }
    int n = strlen(request), got = 0;
    if (send(s, request, n, 0) == n)
        while (got < size - 1) {
            int r = recv(s, out + got, size - 1 - got, 0);
            if (r <= 0) break;
            got += r;
        }
    close(s);
    out[got] = 0;
    return got;
}

static int upnp_discover_locked(void) {
    g_upnp.ok = 0;
    static const char search[] =
        "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\n"
        "MX: 1\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
    static char reply[2048], page[24 * 1024];
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in all;
    memset(&all, 0, sizeof(all));
    all.sin_len = sizeof(all);
    all.sin_family = AF_INET;
    all.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &all.sin_addr);
    int n = -1;
    for (int attempt = 0; attempt < 2 && n <= 0; attempt++) {
        sendto(s, search, sizeof(search) - 1, 0, (struct sockaddr *)&all, sizeof(all));
        struct pollfd fd = { s, POLLIN, 0 };
        if (poll(&fd, 1, 1500) > 0) n = recv(s, reply, sizeof(reply) - 1, 0);
    }
    close(s);
    if (n <= 0) { say("router: no UPnP answer"); return -1; }
    reply[n] = 0;

    const char *at = strcasestr(reply, "LOCATION:");
    if (!at) return -1;
    at += 9;
    while (*at == ' ') at++;
    char host[64], path[256] = "/";
    int port = 80;
    if (sscanf(at, "http://%63[^:/\r\n]:%d%255[^ \r\n]", host, &port, path) < 2 &&
        sscanf(at, "http://%63[^/\r\n]%255[^ \r\n]", host, path) < 1) return -1;
    memset(&g_upnp.router, 0, sizeof(g_upnp.router));
    g_upnp.router.sin_len = sizeof(g_upnp.router);
    g_upnp.router.sin_family = AF_INET;
    g_upnp.router.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &g_upnp.router.sin_addr) != 1) return -1;

    char request[512];
    snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
             path, host, port);
    if (upnp_http(&g_upnp.router, request, page, sizeof(page), g_upnp.self) <= 0) return -1;

    const char *svc = strstr(page, "service:WANIPConnection:");
    if (!svc) svc = strstr(page, "service:WANPPPConnection:");
    if (!svc) { say("router: UPnP without port forwarding"); return -1; }
    const char *end = strchr(svc, '<');
    if (!end || end - svc > 60) return -1;
    snprintf(g_upnp.type, sizeof(g_upnp.type), "urn:schemas-upnp-org:%.*s", (int)(end - svc), svc);
    const char *ctl = strstr(end, "<controlURL>");
    if (!ctl) return -1;
    ctl += 12;
    end = strchr(ctl, '<');
    if (!end || end == ctl || end - ctl > 200) return -1;
    if (!strncmp(ctl, "http://", 7)) {
        ctl = strchr(ctl + 7, '/');
        if (!ctl || ctl >= end) return -1;
    }
    snprintf(g_upnp.path, sizeof(g_upnp.path), "%s%.*s", *ctl == '/' ? "" : "/", (int)(end - ctl), ctl);
    g_upnp.ok = 1;
    return 0;
}

static int upnp_call_locked(const char *action, const char *args, char *out, int size) {
    char body[1200], request[2000], host[20];
    int blen = snprintf(body, sizeof(body),
        "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
        "<u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>", action, g_upnp.type, args, action);
    inet_ntop(AF_INET, &g_upnp.router.sin_addr, host, sizeof(host));
    snprintf(request, sizeof(request),
        "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
        "SOAPAction: \"%s#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
        g_upnp.path, host, ntohs(g_upnp.router.sin_port), g_upnp.type, action, blen, body);
    if (upnp_http(&g_upnp.router, request, out, size, NULL) <= 0) return -1;
    const char *status = strchr(out, ' ');
    return status && !strncmp(status + 1, "200", 3) ? 0 : -1;
}

static void upnp_discover(void) {
    pthread_mutex_lock(&g_upnp.lock);
    if (!upnp_discover_locked()) {
        static char out[2048];
        g_upnp.external[0] = 0;
        if (!upnp_call_locked("GetExternalIPAddress", "", out, sizeof(out))) {
            const char *a = strstr(out, "<NewExternalIPAddress>");
            if (a) sscanf(a + 22, "%19[0-9.]", g_upnp.external);
        }
        say("router: UPnP %s", g_upnp.external[0] ? "ready" : "without an outside address");
    }
    pthread_mutex_unlock(&g_upnp.lock);
}

// "ip:port" under which the port is now reachable from outside
static int upnp_open(int port, char *out, size_t size) {
    int ok = -1;
    pthread_mutex_lock(&g_upnp.lock);
    if (g_upnp.ok && g_upnp.external[0]) {
        char args[600];
        static char reply[2048];
        snprintf(args, sizeof(args),
            "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort><NewProtocol>UDP</NewProtocol>"
            "<NewInternalPort>%d</NewInternalPort><NewInternalClient>%s</NewInternalClient>"
            "<NewEnabled>1</NewEnabled><NewPortMappingDescription>PS5 Suite play</NewPortMappingDescription>"
            "<NewLeaseDuration>14400</NewLeaseDuration>", port, port, g_upnp.self);
        if (!upnp_call_locked("AddPortMapping", args, reply, sizeof(reply))) {
            snprintf(out, size, "%s:%d", g_upnp.external, port);
            ok = 0;
        }
    }
    pthread_mutex_unlock(&g_upnp.lock);
    return ok;
}

static void upnp_close(int port) {
    pthread_mutex_lock(&g_upnp.lock);
    if (g_upnp.ok) {
        char args[200];
        static char reply[2048];
        snprintf(args, sizeof(args),
            "<NewRemoteHost></NewRemoteHost><NewExternalPort>%d</NewExternalPort><NewProtocol>UDP</NewProtocol>", port);
        upnp_call_locked("DeletePortMapping", args, reply, sizeof(reply));
    }
    pthread_mutex_unlock(&g_upnp.lock);
}
