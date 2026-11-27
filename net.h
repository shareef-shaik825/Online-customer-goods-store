/* net.h - simulated network stack between the shopper's device and the store.
 *
 * Nothing here opens a real socket. It re-creates, step by step, what really
 * happens on the wire when a customer uses an online shop:
 *   DHCP/ARP -> DNS -> NAT -> TCP handshake -> TLS -> HTTP -> load balancer
 *   -> app server -> database / payment gateway / SMTP -> HTTP response -> FIN
 */
#ifndef NET_H
#define NET_H

#define SERVER_HOST "www.hearthandhand.in"

/* One HTTP call from the shopper to the store. */
typedef struct {
    const char *method;            /* "GET", "POST", "PUT" */
    const char *path;              /* "/api/products"      */
    const char *body;              /* JSON text or NULL    */
    int         resp_bytes;        /* size of the reply body */
    int       (*handler)(void *);  /* server-side work; returns HTTP status (NULL = plain 200) */
    void       *ctx;
    int         status;            /* out: HTTP status, -1 = network failure */
    double      ms;                /* out: total time */
} NetRequest;

/* ---- life of a connection ---- */
void net_init(void);
int  net_request(NetRequest *r);   /* connects first if needed; returns status or -1 */
void net_close(void);              /* TCP four-way close (FIN/ACK) */

/* ---- server-side steps (call these from a handler) ---- */
void net_backend_db(const char *sql);
int  net_backend_payment(int paise, const char *op);   /* "authorize" or "void"; 0 = ok */
void net_backend_email(const char *customer);

/* ---- settings ---- */
void net_set_verbose(int on);
int  net_is_verbose(void);
void net_set_loss(int percent);    /* 0..40 */
int  net_get_loss(void);

/* ---- Network Lab tools ---- */
void net_ping(int count);
void net_traceroute(void);
void net_dns_lookup(const char *host);
void net_show_routes(void);
void net_show_map(void);
void net_show_capture(int last_n);
void net_show_stats(void);
void net_explain_layers(void);

#endif
