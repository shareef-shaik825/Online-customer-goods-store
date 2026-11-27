/* main.c - Hearth & Hand: customer shop, network lab and admin console */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "store.h"
#include "net.h"

#define ADMIN_PASSWORD "admin123"      /* change this */
#define WIDTH 60

/* ------------------------------------------------------------ input / output helpers */

static void read_line(const char *prompt, char *buf, int size)
{
    printf("%s", prompt);
    if (!fgets(buf, size, stdin)) { buf[0] = '\0'; return; }
    buf[strcspn(buf, "\n")] = '\0';
}

static int read_int(const char *prompt)
{
    char buf[64];
    read_line(prompt, buf, sizeof buf);
    return atoi(buf);
}

static void banner(const char *title)
{
    int i, pad = (WIDTH - 2 - (int)strlen(title)) / 2;
    printf("\n+"); for (i = 0; i < WIDTH - 2; i++) putchar('='); printf("+\n");
    printf("|%*s%s%*s|\n", pad, "", title, WIDTH - 2 - pad - (int)strlen(title), "");
    printf("+"); for (i = 0; i < WIDTH - 2; i++) putchar('='); printf("+\n");
}

static void status_bar(void)
{
    printf(" Bag: %d item(s)  |  Live packet view: %s  |  Packet loss: %d%%\n",
           cart_count(), net_is_verbose() ? "ON " : "OFF", net_get_loss());
}

/* Sends a plain request that needs no server-side work. Returns 1 if the store answered OK. */
static int api(const char *method, const char *path, const char *body, int resp_bytes)
{
    NetRequest r;
    memset(&r, 0, sizeof r);
    r.method = method; r.path = path; r.body = body; r.resp_bytes = resp_bytes;
    net_request(&r);
    if (r.status < 0) { printf("  ! Cannot reach the store right now. Check the connection and try again.\n"); return 0; }
    return r.status < 400;
}

/* ------------------------------------------------------------ server-side handlers */

typedef struct { int id, qty, code; } CartCtx;

static int h_cart_add(void *c)
{
    CartCtx *x = c;
    x->code = cart_add(x->id, x->qty);
    return x->code == 0 ? 200 : x->code == 1 ? 404 : x->code == 2 ? 409 : 400;
}

static int h_cart_set(void *c)
{
    CartCtx *x = c;
    cart_set_qty(x->id, x->qty);
    return 200;
}

typedef struct { const char *name, *address; int online, order_id; } OrderCtx;

static int h_order(void *c)
{
    OrderCtx *o = c;
    Bill b = cart_bill();
    if (o->online && net_backend_payment(b.total, "authorize") < 0) return 504;
    net_backend_db("BEGIN; UPDATE products SET stock=stock-qty; INSERT INTO orders ...");
    o->order_id = checkout(o->name, o->address);
    if (o->order_id < 0) {
        net_backend_db("ROLLBACK  (an item sold out meanwhile)");
        if (o->online) net_backend_payment(b.total, "void");
        return 409;
    }
    net_backend_db("COMMIT");
    net_backend_email("customer@example.com");
    return 201;
}

typedef struct { const char *password; } LoginCtx;
static int h_login(void *c) { return strcmp(((LoginCtx *)c)->password, ADMIN_PASSWORD) == 0 ? 200 : 401; }

/* ------------------------------------------------------------ shopping */

static void say_cart_error(int code)
{
    switch (code) {
    case 1: printf("  No product with that ID.\n"); break;
    case 2: printf("  Sorry, that item is sold out.\n"); break;
    case 3: printf("  Your bag is full.\n"); break;
    case 4: printf("  Enter a quantity of 1 or more.\n"); break;
    default: printf("  Added to your bag.\n");
    }
}

static void add_to_bag(void)
{
    CartCtx x; NetRequest r; char body[64];
    x.id = read_int("Product ID: ");
    x.qty = read_int("Quantity: ");
    snprintf(body, sizeof body, "{\"id\":%d,\"qty\":%d}", x.id, x.qty);
    memset(&r, 0, sizeof r);
    r.method = "POST"; r.path = "/api/cart/items"; r.body = body; r.resp_bytes = 60;
    r.handler = h_cart_add; r.ctx = &x;
    net_request(&r);
    if (r.status < 0) printf("  ! Cannot reach the store right now.\n");
    else say_cart_error(x.code);
}

static void change_bag(void)
{
    if (!api("GET", "/api/cart", NULL, 40 + 60 * cart_count())) return;
    cart_show();
    if (!cart_is_empty()) {
        CartCtx x; NetRequest r; char path[48], body[32];
        x.id = read_int("\nProduct ID to change (0 to skip): ");
        if (!x.id) return;
        x.qty = read_int("New quantity (0 removes): ");
        snprintf(path, sizeof path, "/api/cart/items/%d", x.id);
        snprintf(body, sizeof body, "{\"qty\":%d}", x.qty);
        memset(&r, 0, sizeof r);
        r.method = "PUT"; r.path = path; r.body = body; r.resp_bytes = 40;
        r.handler = h_cart_set; r.ctx = &x;
        net_request(&r);
        if (r.status >= 0) cart_show();
    }
}

static void do_checkout(void)
{
    char name[TEXT_LEN], address[TEXT_LEN], city[TEXT_LEN], full[TEXT_LEN * 2 + 8], body[400];
    OrderCtx o; NetRequest r; Bill b; char amt[32];
    int pay;

    if (cart_is_empty()) { printf("  Your bag is empty.\n"); return; }
    cart_show();

    read_line("\nRecipient name: ", name, sizeof name);
    read_line("Street address: ", address, sizeof address);
    read_line("City and PIN code: ", city, sizeof city);
    if (!name[0] || !address[0] || !city[0]) { printf("  Please fill in every field.\n"); return; }
    snprintf(full, sizeof full, "%s, %s", address, city);

    printf("\nPayment method:\n  1. Cash on delivery\n  2. Pay online (UPI / card via payment gateway)\n");
    pay = read_int("Choose: ");
    o.online = (pay == 2);
    o.name = name; o.address = full; o.order_id = -1;

    b = cart_bill();
    snprintf(body, sizeof body, "{\"name\":\"%.40s\",\"ship_to\":\"%.80s\",\"payment\":\"%s\",\"total\":%d}",
             name, full, o.online ? "online" : "cod", b.total);
    memset(&r, 0, sizeof r);
    r.method = "POST"; r.path = "/api/orders"; r.body = body; r.resp_bytes = 220;
    r.handler = h_order; r.ctx = &o;
    net_request(&r);

    if (r.status < 0)      { printf("\n  ! Network problem - your order was NOT placed. Your bag is safe, try again.\n"); return; }
    if (r.status == 504)   { printf("\n  ! Payment gateway did not answer. You were not charged.\n"); return; }
    if (r.status == 409)   { printf("\n  ! An item just sold out. Check your bag and try again.\n"); return; }
    if (r.status != 201)   { printf("\n  ! Could not place the order.\n"); return; }

    money_text(b.total, amt, sizeof amt);
    printf("\n+--------------------- ORDER CONFIRMED ---------------------+\n");
    printf("  Order number : #%d\n  Deliver to   : %s\n  Amount       : %s\n  Payment      : %s\n",
           o.order_id, name, amt, o.online ? "paid online (gateway approved)" : "cash on delivery");
    printf("  A confirmation e-mail has been queued.\n");
    printf("+------------------------------------------------------------+\n");
}

static void shop_menu(void)
{
    for (;;) {
        char buf[TEXT_LEN], path[160];
        int choice;
        banner("SHOP");
        status_bar();
        printf("  1. Browse all products     4. Add to bag\n"
               "  2. Browse a category       5. View bag / change quantity\n"
               "  3. Search                  6. Checkout\n"
               "  0. Back\n");
        choice = read_int("Choose: ");

        if (choice == 0) { net_close(); return; }
        else if (choice == 1) {
            if (api("GET", "/api/products", NULL, 40 + 72 * product_count())) product_list(NULL);
        }
        else if (choice == 2) {
            read_line("Category (Kitchen, Home, Care, Desk): ", buf, sizeof buf);
            snprintf(path, sizeof path, "/api/products?category=%.40s", buf);
            if (api("GET", path, NULL, 40 + 72 * (product_count() / 3 + 1))) product_list(buf);
        }
        else if (choice == 3) {
            read_line("Search for: ", buf, sizeof buf);
            if (buf[0]) {
                snprintf(path, sizeof path, "/api/search?q=%.40s", buf);
                if (api("GET", path, NULL, 120)) product_search(buf);
            }
        }
        else if (choice == 4) add_to_bag();
        else if (choice == 5) change_bag();
        else if (choice == 6) do_checkout();
        else printf("  Please choose from the menu.\n");
    }
}

/* ------------------------------------------------------------ network lab */

static void lab_menu(void)
{
    for (;;) {
        char host[TEXT_LEN];
        int choice;
        banner("NETWORK LAB");
        status_bar();
        printf("  1. Turn live packet view ON/OFF    6. Routing tables (path selection)\n"
               "  2. Set packet loss (0-40%%)         7. Network map\n"
               "  3. Ping the store                  8. Packet capture (last 40 lines)\n"
               "  4. Traceroute to the store         9. Statistics\n"
               "  5. DNS lookup                     10. How one click becomes packets\n"
               "  0. Back\n");
        choice = read_int("Choose: ");

        if (choice == 0) return;
        else if (choice == 1) {
            net_set_verbose(!net_is_verbose());
            printf("  Live packet view is now %s. %s\n", net_is_verbose() ? "ON" : "OFF",
                   net_is_verbose() ? "Go to Shop and every click shows its packets." : "");
        }
        else if (choice == 2) {
            net_set_loss(read_int("Loss percent: "));
            printf("  Packet loss set to %d%%. Lost packets are retransmitted by TCP.\n", net_get_loss());
        }
        else if (choice == 3) net_ping(4);
        else if (choice == 4) net_traceroute();
        else if (choice == 5) {
            read_line("Host name (try www.hearthandhand.in): ", host, sizeof host);
            if (host[0]) net_dns_lookup(host);
        }
        else if (choice == 6) net_show_routes();
        else if (choice == 7) net_show_map();
        else if (choice == 8) net_show_capture(40);
        else if (choice == 9) net_show_stats();
        else if (choice == 10) net_explain_layers();
        else printf("  Please choose from the menu.\n");
    }
}

/* ------------------------------------------------------------ admin */

static void admin_menu(void)
{
    char buf[TEXT_LEN];
    LoginCtx lc; NetRequest r;

    read_line("Admin password: ", buf, sizeof buf);
    lc.password = buf;
    memset(&r, 0, sizeof r);
    r.method = "POST"; r.path = "/admin/login"; r.body = "{\"password\":\"********\"}"; r.resp_bytes = 50;
    r.handler = h_login; r.ctx = &lc;
    net_request(&r);
    if (r.status != 200) { printf("  Wrong password (or store unreachable).\n"); net_close(); return; }

    for (;;) {
        int choice;
        banner("ADMIN CONSOLE");
        printf("  1. View stock\n  2. Add product\n  3. Restock product\n  4. View orders\n  0. Logout\n");
        choice = read_int("Choose: ");

        if (choice == 0) { net_close(); return; }
        else if (choice == 1) { if (api("GET", "/admin/stock", NULL, 40 + 72 * product_count())) product_list(NULL); }
        else if (choice == 2) {
            char name[NAME_LEN], cat[CAT_LEN];
            int rupees, stock, id;
            read_line("Name: ", name, sizeof name);
            read_line("Category: ", cat, sizeof cat);
            rupees = read_int("Price in rupees: ");
            stock  = read_int("Opening stock: ");
            if (!name[0] || !cat[0]) { printf("  Name and category are required.\n"); continue; }
            if (!api("POST", "/admin/products", "{\"name\":\"...\",\"price\":...}", 60)) continue;
            id = product_add(name, cat, rupees * 100, stock);
            if (id < 0) printf("  Could not add product.\n");
            else { products_save(); printf("  Added as product #%d.\n", id); }
        }
        else if (choice == 3) {
            int id = read_int("Product ID: ");
            int qty = read_int("Units to add: ");
            if (api("PUT", "/admin/stock", "{\"id\":...,\"add\":...}", 40))
                printf(product_restock(id, qty) == 0 ? "  Stock updated.\n" : "  Could not restock.\n");
        }
        else if (choice == 4) { if (api("GET", "/admin/orders", NULL, 600)) orders_show(); }
        else printf("  Please choose from the menu.\n");
    }
}

/* ------------------------------------------------------------ main */

int main(void)
{
    store_init();
    net_init();
    banner("HEARTH & HAND");
    printf("  Everyday goods for home, kitchen and desk.\n"
           "  Free shipping over Rs %d.  Server: %s\n", FREE_SHIP_MIN / 100, SERVER_HOST);

    for (;;) {
        int choice;
        banner("MAIN MENU");
        status_bar();
        printf("  1. Shop\n  2. Network Lab  (see what happens on the wire)\n  3. Admin\n  0. Exit\n");
        choice = read_int("Choose: ");
        if (choice == 0) break;
        else if (choice == 1) shop_menu();
        else if (choice == 2) lab_menu();
        else if (choice == 3) admin_menu();
        else printf("  Please choose from the menu.\n");
    }
    net_close();
    products_save();
    printf("\n  Thank you for visiting Hearth & Hand. Goodbye!\n");
    return 0;
}
