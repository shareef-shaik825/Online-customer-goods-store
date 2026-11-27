/* net.c - simulated network layers for the online store (see net.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include "net.h"

#define CLIENT_IP   "192.168.1.23"     /* shopper's phone/laptop (private address) */
#define ROUTER_IP   "192.168.1.1"      /* home Wi-Fi router = default gateway      */
#define PUBLIC_IP   "49.37.120.5"      /* address the internet sees (after NAT)    */
#define DNS_IP      "8.8.8.8"          /* DNS resolver                              */
#define LB_IP       "13.233.10.4"      /* store's public load balancer              */
#define DB_IP       "10.0.2.5"         /* database (private network)                */
#define MAIL_IP     "10.0.3.8"         /* mail relay (private network)              */
#define PAY_IP      "52.66.12.30"      /* payment gateway (outside company)         */

#define MSS         128    /* demo-sized segments so you can see splitting; real Ethernet = 1460 */
#define LOCAL_MS    0.4    /* latency inside the data-centre / home LAN */
#define LOG_LINES   300
#define LOG_W       170

static const char *APP_IP[3] = { "10.0.1.11", "10.0.1.12", "10.0.1.13" };
static const char *cur_app = "10.0.1.11";

typedef struct { const char *name, *ip, *role; double ms; } Hop;   /* ms = one-way delay from client */
static const Hop hops[] = {
    { "home-router.local",      "192.168.1.1",  "Home Wi-Fi router (NAT + DHCP)",        1 },
    { "isp-gateway.hyd",        "10.20.0.1",    "ISP access gateway",                    5 },
    { "core1.hyd.isp.net",      "103.21.4.9",   "ISP core router",                       9 },
    { "mumbai-ix.net",          "180.179.8.2",  "Internet exchange (BGP peering)",      18 },
    { "edge.hearthandhand.in",  "104.18.22.7",  "CDN edge + firewall (WAF)",            22 },
    { "lb.hearthandhand.in",    "13.233.10.4",  "Store load balancer (port 443)",       25 }
};
#define N_HOPS ((int)(sizeof hops / sizeof hops[0]))

/* ---- state ---- */
static char  cap[LOG_LINES][LOG_W];
static int   cap_n = 0, quiet = 0;
static int   verbose = 0, loss_pct = 0;
static double clock_ms = 0;
static int   connected = 0, dns_cached = 0, booted = 0, rr = 0;
static unsigned client_port = 50000, c_seq = 0, s_seq = 0;
static long  pk_sent = 0, pk_lost = 0, pk_retx = 0, bytes_total = 0;
static int   req_count = 0, ok_count = 0, err_count = 0, fail_count = 0, conn_count = 0;
static double rtt_sum = 0;

/* ------------------------------------------------------------ logging */

static void emit(const char *fmt, ...)
{
    char line[LOG_W];
    va_list ap;
    if (quiet) return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    snprintf(cap[cap_n % LOG_LINES], LOG_W, "%s", line);
    cap_n++;
    if (verbose) printf("%s\n", line);
}

static void note(const char *fmt, ...)
{
    char text[LOG_W - 16];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    emit("            | %s", text);
}

static void addr(char *out, const char *ip, unsigned port) { snprintf(out, 40, "%s:%u", ip, port); }
static double ow(void) { return hops[N_HOPS - 1].ms + (rand() % 600) / 100.0 - 3.0; }  /* one-way delay + jitter */

static unsigned short csum(const char *d, int n)    /* Internet (ones-complement) checksum */
{
    unsigned long s = 0;
    int i;
    for (i = 0; i + 1 < n; i += 2) s += ((unsigned char)d[i] << 8) | (unsigned char)d[i + 1];
    if (n & 1) s += (unsigned char)d[n - 1] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (unsigned short)~s;
}

/* Sends one packet. Only WAN links (ms > 2) can lose packets. If a packet is lost the
 * sender waits for its retransmission timer (RTO), doubles it, and tries again. */
static int send_pkt(const char *proto, const char *src, const char *dst,
                    const char *info, int len, double ms)
{
    int attempt;
    double rto = 200;
    for (attempt = 0; attempt < 4; attempt++) {
        pk_sent++;
        if (ms > 2.0 && rand() % 100 < loss_pct) {
            pk_lost++;
            clock_ms += rto;
            emit("%8.1f ms  %-4s %-21s -x %-21s LOST - no ACK within %.0f ms", clock_ms, proto, src, dst, rto);
            rto *= 2;
            if (attempt < 3) { pk_retx++; note("retransmitting (attempt %d of 4), timer doubled", attempt + 2); }
            continue;
        }
        clock_ms += ms;
        bytes_total += len;
        emit("%8.1f ms  %-4s %-21s -> %-21s %s", clock_ms, proto, src, dst, info);
        return 0;
    }
    return -1;
}

static int tcp_seg(int to_server, const char *flags, int len, const char *info)
{
    char s[40], d[40], buf[LOG_W];
    if (to_server) {
        addr(s, CLIENT_IP, client_port); addr(d, LB_IP, 443);
        snprintf(buf, sizeof buf, "[%s] seq=%u ack=%u len=%d %s", flags, c_seq, strcmp(flags, "SYN") ? s_seq : 0u, len, info);
    } else {
        addr(s, LB_IP, 443); addr(d, CLIENT_IP, client_port);
        snprintf(buf, sizeof buf, "[%s] seq=%u ack=%u len=%d %s", flags, s_seq, c_seq, len, info);
    }
    if (send_pkt("TCP", s, d, buf, len, ow()) < 0) return -1;
    if (to_server) c_seq += len; else s_seq += len;
    return 0;
}

/* Splits a message into MSS-sized TCP segments, then the receiver ACKs it. */
static int tcp_data(int to_server, int total, const char *what)
{
    int nseg = (total + MSS - 1) / MSS, i, left = total, rc = 0;
    for (i = 0; i < nseg && rc == 0; i++) {
        char info[100], tmp[64];
        int len = left > MSS ? MSS : left;
        left -= len;
        if (nseg > 4 && i == 2) note("... %d more segments (same pattern) ...", nseg - 3);
        quiet = (nseg > 4 && i >= 2 && i < nseg - 1);
        snprintf(tmp, sizeof tmp, "%s#%d#%d", what, i, len);
        snprintf(info, sizeof info, "%s %d/%d chk=0x%04X", what, i + 1, nseg, csum(tmp, (int)strlen(tmp)));
        rc = tcp_seg(to_server, "PSH,ACK", len, info);
        quiet = 0;
    }
    if (rc < 0) return -1;
    return tcp_seg(!to_server, "ACK", 0, "cumulative ACK - everything received, checksums OK");
}

/* ------------------------------------------------------------ connection setup */

static void boot(void)
{
    emit("--- STEP 0: JOINING THE LOCAL NETWORK (only the first time) ---");
    send_pkt("UDP", "0.0.0.0:68", "255.255.255.255:67", "DHCP DISCOVER  'any DHCP server? I need an address'", 300, LOCAL_MS);
    send_pkt("UDP", ROUTER_IP ":67", "255.255.255.255:68", "DHCP OFFER     'take 192.168.1.23'", 300, LOCAL_MS);
    send_pkt("UDP", "0.0.0.0:68", "255.255.255.255:67", "DHCP REQUEST   'I accept 192.168.1.23'", 300, LOCAL_MS);
    send_pkt("UDP", ROUTER_IP ":67", CLIENT_IP ":68", "DHCP ACK       lease 24h, gateway 192.168.1.1, DNS 8.8.8.8", 300, LOCAL_MS);
    send_pkt("ARP", "aa:11:22:33:44:55", "ff:ff:ff:ff:ff:ff", "ARP  who-has 192.168.1.1? tell 192.168.1.23", 28, LOCAL_MS);
    send_pkt("ARP", "a4:2b:b0:5c:11:9e", "aa:11:22:33:44:55", "ARP  192.168.1.1 is-at a4:2b:b0:5c:11:9e (gateway MAC learned)", 28, LOCAL_MS);
    booted = 1;
}

static int net_connect(void)
{
    char a[40], b[40];
    double t0;
    if (connected) {
        note("HTTP keep-alive: re-using the open TCP + TLS connection (no new handshake)");
        return 0;
    }
    if (!booted) boot();
    conn_count++;
    t0 = clock_ms;
    client_port = 49152 + (unsigned)(rand() % 16000);

    emit("--- STEP 1: DNS  (name -> IP address) ---");
    if (dns_cached) note("DNS cache hit: %s = %s - no query needed", SERVER_HOST, LB_IP);
    else {
        addr(a, CLIENT_IP, 53000 + (unsigned)(rand() % 1000)); addr(b, DNS_IP, 53);
        if (send_pkt("UDP", a, b, "DNS query   A? " SERVER_HOST, 34, ow()) < 0) return -1;
        note("resolver asks: root (.) -> .in TLD servers -> ns1.hearthandhand.in (authoritative)");
        if (send_pkt("UDP", b, a, "DNS answer  " SERVER_HOST " A " LB_IP "  TTL=300s", 50, ow()) < 0) return -1;
        dns_cached = 1;
    }

    emit("--- STEP 2: ROUTING + NAT (network layer) ---");
    note("destination %s is not on my LAN -> send to default gateway %s", LB_IP, ROUTER_IP);
    note("NAT: %s:%u is rewritten to %s:%u (private -> public address)", CLIENT_IP, client_port, PUBLIC_IP, client_port - 9000);
    note("route: home-router > ISP > ISP core > Mumbai IX > CDN edge > load balancer (%d hops, TTL decreases at each)", N_HOPS);
    note("edge firewall rule: ALLOW tcp/443 from anywhere, DROP everything else");

    emit("--- STEP 3: TCP three-way handshake (reliable connection) ---");
    c_seq = 1000 + (unsigned)(rand() % 9000);
    s_seq = 5000 + (unsigned)(rand() % 9000);
    if (tcp_seg(1, "SYN", 0, "'I want to talk, my numbering starts here'") < 0) goto timeout;
    c_seq++;
    if (tcp_seg(0, "SYN,ACK", 0, "'OK, and my numbering starts here'") < 0) goto timeout;
    s_seq++;
    if (tcp_seg(1, "ACK", 0, "'Connection established'") < 0) goto timeout;

    emit("--- STEP 4: TLS 1.3 handshake (encryption = the padlock / https) ---");
    if (tcp_data(1, 300, "TLS ClientHello") < 0) goto timeout;
    note("client offers cipher suites + a key share, and names the site (SNI)");
    if (tcp_data(0, 700, "TLS ServerHello+Cert") < 0) goto timeout;
    note("client verifies: certificate signed by a trusted CA, name matches, not expired");
    if (tcp_data(1, 74, "TLS Finished") < 0) goto timeout;
    note("both sides now share a secret key -> all later data is AES-256-GCM encrypted");

    connected = 1;
    note("connection ready after %.1f ms (DNS + TCP + TLS). Next requests re-use it.", clock_ms - t0);
    return 0;
timeout:
    note("connection attempt timed out");
    return -1;
}

void net_close(void)
{
    if (!connected) return;
    emit("");
    emit("==== closing the connection (TCP four-way close) ====");
    tcp_seg(1, "FIN,ACK", 0, "'I have nothing more to send'");  c_seq++;
    tcp_seg(0, "ACK", 0, "'Got it'");
    tcp_seg(0, "FIN,ACK", 0, "'I am done as well'");            s_seq++;
    tcp_seg(1, "ACK", 0, "'Goodbye' - client waits in TIME_WAIT, then frees port");
    connected = 0;
    if (!verbose) printf("  [net] connection closed cleanly (FIN/ACK)\n");
}

/* ------------------------------------------------------------ HTTP */

static const char *status_text(int s)
{
    switch (s) {
    case 200: return "OK";                  case 201: return "Created";
    case 400: return "Bad Request";         case 401: return "Unauthorized";
    case 402: return "Payment Required";    case 404: return "Not Found";
    case 409: return "Conflict";            case 502: return "Bad Gateway";
    case 504: return "Gateway Timeout";     default:  return "Status";
    }
}

int net_request(NetRequest *r)
{
    int body_len = r->body ? (int)strlen(r->body) : 0;
    int req_total, status, app, ok;
    long p0 = pk_sent;
    double work;

    req_count++;
    clock_ms = 0;
    r->status = -1;
    emit("");
    emit("==== %s %s ====", r->method, r->path);
    if (net_connect() < 0) goto fail;

    emit("--- APPLICATION LAYER: HTTP request (what the browser/app says) ---");
    note("> %s %s HTTP/1.1", r->method, r->path);
    note("> Host: %s", SERVER_HOST);
    note("> Cookie: session=7f3a9c1e   (tells the server which shopper's bag this is)");
    if (body_len) { note("> Content-Length: %d", body_len); note("> %s", r->body); }
    req_total = 160 + (int)strlen(r->path) + body_len;
    emit("--- TRANSPORT LAYER: TCP cuts the request into numbered segments ---");
    if (tcp_data(1, req_total, "HTTP-request") < 0) goto fail;

    emit("--- INSIDE THE STORE'S DATA CENTRE ---");
    app = rr++ % 3;
    cur_app = APP_IP[app];
    note("WAF checks the request (no SQL-injection / script patterns found)");
    note("load balancer (round robin) picks app%d [%s]; TLS ends here, private network inside", app + 1, cur_app);
    work = 6 + rand() % 8;
    clock_ms += LOCAL_MS + work;
    status = r->handler ? r->handler(r->ctx) : 200;
    note("app%d built the reply: HTTP %d (%.0f ms of work)", app + 1, status, work);

    emit("--- APPLICATION LAYER: HTTP response ---");
    note("< HTTP/1.1 %d %s", status, status_text(status));
    note("< Content-Type: application/json   Content-Length: %d", r->resp_bytes);
    if (tcp_data(0, 140 + r->resp_bytes, "HTTP-response") < 0) goto fail;

    r->status = status;
    r->ms = clock_ms;
    ok = status < 400;
    if (ok) ok_count++; else err_count++;
    rtt_sum += clock_ms;
    printf("  [net] %-4s %-24s -> %d %-16s %4.0f ms, %ld packets\n",
           r->method, r->path, status, status_text(status), clock_ms, pk_sent - p0);
    return status;

fail:
    connected = 0;
    fail_count++;
    r->ms = clock_ms;
    note("FAILED: no reply after 4 attempts (timeout)");
    printf("  [net] %-4s %-24s -> FAILED (timeout after %.0f ms)\n", r->method, r->path, clock_ms);
    return -1;
}

/* ------------------------------------------------------------ server-side steps */

void net_backend_db(const char *sql)
{
    char a[40], b[40], info[LOG_W];
    addr(a, cur_app, 40000 + (unsigned)(rand() % 1000)); addr(b, DB_IP, 5432);
    snprintf(info, sizeof info, "SQL  %s", sql);
    send_pkt("TCP", a, b, info, (int)strlen(sql) + 8, LOCAL_MS);
    send_pkt("TCP", b, a, "SQL  OK", 12, LOCAL_MS);
}

int net_backend_payment(int paise, const char *op)
{
    char a[40], b[40], info[LOG_W];
    addr(a, cur_app, 41000 + (unsigned)(rand() % 1000)); addr(b, PAY_IP, 443);
    snprintf(info, sizeof info, "HTTPS POST pay.gateway.in/v1/%s  amount=Rs %d.%02d  Idempotency-Key=ord-7C21",
             op, paise / 100, paise % 100);
    if (send_pkt("TCP", a, b, info, 220, 11.0) < 0) return -1;
    snprintf(info, sizeof info, "HTTP 200 %s  auth=AUTH%05d", strcmp(op, "void") ? "approved" : "voided", rand() % 99999);
    if (send_pkt("TCP", b, a, info, 160, 11.0) < 0) return -1;
    note("card data never touches our server: gateway tokenises it (PCI-DSS)");
    return 0;
}

void net_backend_email(const char *customer)
{
    char a[40], b[40], info[LOG_W];
    addr(a, cur_app, 42000 + (unsigned)(rand() % 1000)); addr(b, MAIL_IP, 587);
    snprintf(info, sizeof info, "SMTP MAIL FROM:<orders@hearthandhand.in> RCPT TO:<%s> DATA (confirmation)", customer);
    send_pkt("TCP", a, b, info, 400, LOCAL_MS);
    send_pkt("TCP", b, a, "SMTP 250 2.0.0 Ok: queued for delivery", 40, LOCAL_MS);
}

/* ------------------------------------------------------------ settings */

void net_init(void)
{
    srand((unsigned)time(NULL));
    verbose = 0;
}
void net_set_verbose(int on) { verbose = on; }
int  net_is_verbose(void)    { return verbose; }
void net_set_loss(int percent) { loss_pct = percent < 0 ? 0 : percent > 40 ? 40 : percent; }
int  net_get_loss(void)      { return loss_pct; }

/* ------------------------------------------------------------ Network Lab tools */

void net_ping(int count)
{
    int i, got = 0;
    double mn = 1e9, mx = 0, sum = 0;
    printf("\nPinging %s [%s] with 32 bytes of data (ICMP echo):\n", SERVER_HOST, LB_IP);
    for (i = 0; i < count; i++) {
        pk_sent++;
        if (rand() % 100 < loss_pct) { pk_lost++; printf("  Request timed out.\n"); continue; }
        {
            double t = 2 * ow();
            printf("  Reply from %s: bytes=32 time=%.1fms TTL=%d\n", LB_IP, t, 64 - N_HOPS);
            got++; sum += t;
            if (t < mn) mn = t;
            if (t > mx) mx = t;
        }
    }
    printf("\n  Sent = %d, Received = %d, Lost = %d (%d%% loss)\n", count, got, count - got, (count - got) * 100 / count);
    if (got) printf("  RTT min/avg/max = %.1f / %.1f / %.1f ms\n", mn, sum / got, mx);
    printf("  Meaning: ICMP echo checks that the IP layer path works end to end.\n");
}

void net_traceroute(void)
{
    int h, p;
    printf("\nTracing route to %s [%s], max 30 hops\n", SERVER_HOST, LB_IP);
    printf("(Each probe has a small TTL. The router where TTL hits 0 drops the packet and\n"
           " replies 'ICMP Time Exceeded' - that is how every hop reveals itself.)\n\n");
    printf("Hop   Probe 1    Probe 2    Probe 3   Router\n");
    for (h = 0; h < N_HOPS; h++) {
        printf("%3d  ", h + 1);
        for (p = 0; p < 3; p++) {
            if (rand() % 100 < loss_pct) printf("      *    ");
            else printf(" %6.1f ms ", 2 * hops[h].ms + (rand() % 300) / 100.0);
        }
        printf(" %s [%s]\n", hops[h].name, hops[h].ip);
        printf("                                         %s\n", hops[h].role);
    }
    printf("\nTrace complete. The app servers (10.0.1.x), database and mail relay sit on a\n"
           "private network behind the load balancer - customers can never reach them directly.\n");
}

typedef struct { const char *net; int len; const char *via, *iface, *why; } Route;

static uint32_t ip2u(const char *s)
{
    unsigned a = 0, b = 0, c = 0, d = 0;
    sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d);
    return ((uint32_t)a << 24) | (b << 16) | (c << 8) | d;
}

static void lookup(const Route *rt, int n, const char *dest)
{
    int i, best = -1;
    uint32_t dst = ip2u(dest);
    printf("\n  Lookup for destination %s:\n", dest);
    for (i = 0; i < n; i++) {
        uint32_t mask = rt[i].len ? 0xFFFFFFFFu << (32 - rt[i].len) : 0;
        if ((dst & mask) == (ip2u(rt[i].net) & mask)) {
            printf("    matches %-16s /%-2d\n", rt[i].net, rt[i].len);
            if (best < 0 || rt[i].len > rt[best].len) best = i;
        }
    }
    if (best >= 0)
        printf("    -> longest prefix wins: %s/%d via %s (%s)\n", rt[best].net, rt[best].len, rt[best].via, rt[best].iface);
}

void net_show_routes(void)
{
    static const Route isp[] = {
        { "10.20.0.0",   16, "direct",      "access0", "customers of this ISP" },
        { "103.21.0.0",  16, "direct",      "core0",   "ISP's own network" },
        { "13.232.0.0",  14, "180.179.8.2", "ix0",     "cloud region (Mumbai), learned by BGP" },
        { "52.66.0.0",   16, "180.179.8.2", "ix0",     "payment gateway network" },
        { "104.18.0.0",  15, "180.179.8.2", "ix0",     "CDN edge network" },
        { "0.0.0.0",      0, "180.179.8.2", "ix0",     "default route: send to upstream" }
    };
    int i;
    printf("\n1) Routing table inside the shopper's device\n\n");
    printf("  Destination        Gateway        Interface  Meaning\n");
    printf("  192.168.1.0/24     0.0.0.0        wlan0      directly connected (home Wi-Fi)\n");
    printf("  0.0.0.0/0          192.168.1.1    wlan0      default route: everything else goes to the router\n");
    printf("\n2) Routing table of the ISP core router (filled by BGP, the internet's routing protocol)\n\n");
    printf("  Destination        Gateway        Interface  Meaning\n");
    for (i = 0; i < (int)(sizeof isp / sizeof isp[0]); i++)
        printf("  %-12s /%-3d  %-13s  %-9s  %s\n", isp[i].net, isp[i].len, isp[i].via, isp[i].iface, isp[i].why);
    lookup(isp, (int)(sizeof isp / sizeof isp[0]), LB_IP);
    lookup(isp, (int)(sizeof isp / sizeof isp[0]), PAY_IP);
    printf("\n  Rule: the router picks the MOST SPECIFIC matching prefix. The default route\n"
           "  (0.0.0.0/0) also matches, but with length 0 it is only the last resort.\n");
}

void net_show_map(void)
{
    printf("\n"
"  SHOPPER                      INTERNET                         HEARTH & HAND DATA CENTRE\n"
"  -------                      --------                         -------------------------\n"
"  [Phone/Laptop]                                                          +--> [app1 10.0.1.11]\n"
"   192.168.1.23                                                           |\n"
"        | Wi-Fi                                                           +--> [app2 10.0.1.12] --> [Database 10.0.2.5]\n"
"  [Home router]                                                           |                    --> [Mail relay 10.0.3.8]\n"
"   192.168.1.1  (NAT: 49.37.120.5)                                        +--> [app3 10.0.1.13]\n"
"        |                                                                 |\n"
"  [ISP gateway] -- [ISP core] -- [Mumbai IX] -- [CDN edge + WAF] -- [Load balancer 13.233.10.4]\n"
"   10.20.0.1        103.21.4.9    180.179.8.2     104.18.22.7                |\n"
"                                                                             +--> app server --> [Payment gateway 52.66.12.30]\n"
"\n"
"  Public: only the load balancer answers (port 443).  Private: servers, database, mail.\n");
}

void net_show_capture(int last_n)
{
    int total = cap_n < LOG_LINES ? cap_n : LOG_LINES;
    int i, start;
    if (last_n > total) last_n = total;
    if (last_n <= 0) { printf("\nNothing captured yet - use the shop first.\n"); return; }
    printf("\nPacket capture (last %d lines, like a Wireshark view):\n\n", last_n);
    start = cap_n - last_n;
    for (i = start; i < cap_n; i++) printf("%s\n", cap[i % LOG_LINES]);
}

void net_show_stats(void)
{
    printf("\n+--------------- Network statistics ---------------+\n");
    printf("  HTTP requests sent        : %d\n", req_count);
    printf("  Successful (2xx/3xx)      : %d\n", ok_count);
    printf("  Server errors (4xx/5xx)   : %d\n", err_count);
    printf("  Network failures          : %d\n", fail_count);
    printf("  TCP+TLS connections opened: %d   (keep-alive saves the rest)\n", conn_count);
    printf("  Packets sent              : %ld\n", pk_sent);
    printf("  Packets lost / resent     : %ld / %ld\n", pk_lost, pk_retx);
    printf("  Payload bytes moved       : %ld\n", bytes_total);
    printf("  Average request time      : %.1f ms\n", req_count - fail_count > 0 ? rtt_sum / (req_count - fail_count) : 0.0);
    printf("  Configured packet loss    : %d%%\n", loss_pct);
    printf("+--------------------------------------------------+\n");
}

void net_dns_lookup(const char *host)
{
    static const char *names[] = { "www.hearthandhand.in", "api.hearthandhand.in", "pay.gateway.in", "mail.hearthandhand.in" };
    static const char *ips[]   = { LB_IP, LB_IP, PAY_IP, MAIL_IP };
    int i, found = -1;
    for (i = 0; i < 4; i++) if (strcmp(names[i], host) == 0) found = i;
    printf("\nDNS lookup for \"%s\"\n", host);
    printf("  1. Local cache ........ %s\n", (found == 0 && dns_cached) ? "HIT (answer reused, no network traffic)" : "miss");
    if (found == 0 && dns_cached) { printf("  Answer: %s\n", ips[0]); return; }
    printf("  2. Resolver 8.8.8.8 ... asked (UDP port 53)\n");
    printf("  3. Root server (.) .... 'ask the .in servers'\n");
    printf("  4. .in TLD server ..... 'ask ns1.hearthandhand.in'\n");
    if (found < 0) { printf("  5. Authoritative ...... NXDOMAIN (this name does not exist)\n"); return; }
    printf("  5. Authoritative ...... A record found\n");
    printf("  Answer: %s  (TTL 300 s)\n", ips[found]);
    if (found == 0) dns_cached = 1;
}

void net_explain_layers(void)
{
    printf("\n"
"  HOW ONE CLICK BECOMES PACKETS  (TCP/IP model, top to bottom)\n"
"  ------------------------------------------------------------------------------\n"
"  Layer         Protocols here          What it does in this store\n"
"  ------------------------------------------------------------------------------\n"
"  Application   HTTP/1.1, DNS, SMTP     'GET /api/products' - the shopper's request;\n"
"                                        DNS finds the IP; SMTP mails the receipt\n"
"  Security      TLS 1.3                 Encrypts everything (padlock); proves the site's identity\n"
"  Transport     TCP, UDP                TCP: numbered segments, ACKs, retransmission, order.\n"
"                                        UDP: tiny fast DNS/DHCP messages\n"
"  Network       IP, ICMP, NAT, BGP      Addresses + routing hop by hop; ping/traceroute;\n"
"                                        NAT hides 192.168.x.x behind one public IP\n"
"  Link          Wi-Fi, Ethernet, ARP    Moves frames to the next device using MAC addresses\n"
"  ------------------------------------------------------------------------------\n"
"  Extra real-world parts: load balancer (spreads shoppers over 3 servers), firewall/WAF\n"
"  (blocks attacks), CDN edge, payment gateway (card handling), database, mail relay.\n");
}
