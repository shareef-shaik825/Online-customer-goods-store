/* store.c - catalogue, cart, checkout and order storage */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "store.h"

static Product  products[MAX_PRODUCTS];
static int      n_products = 0;
static CartItem cart[MAX_CART];
static int      n_cart = 0;

/* ------------------------------------------------------------ helpers */

void money_text(int paise, char *out, int size)
{
    snprintf(out, size, "Rs %d.%02d", paise / 100, paise % 100);
}

/* '|' and newlines would break the text files, so replace them with spaces */
static void clean(char *s)
{
    for (; *s; s++)
        if (*s == '|' || *s == '\n' || *s == '\r') *s = ' ';
}

/* returns the text up to the next '|' and moves *rest past it (portable strsep) */
static char *next_field(char **rest)
{
    char *start = *rest, *bar;
    if (!start) return NULL;
    bar = strchr(start, '|');
    if (bar) { *bar = '\0'; *rest = bar + 1; }
    else     { *rest = NULL; }
    return start;
}

static void lower(const char *src, char *dst, int size)
{
    int i;
    for (i = 0; src[i] && i < size - 1; i++) dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = '\0';
}

/* ------------------------------------------------------------ catalogue */

int products_save(void)
{
    FILE *f = fopen(PRODUCT_FILE, "w");
    int i;
    if (!f) return -1;
    for (i = 0; i < n_products; i++)
        fprintf(f, "%d|%s|%s|%d|%d\n", products[i].id, products[i].name,
                products[i].category, products[i].price, products[i].stock);
    fclose(f);
    return 0;
}

static void load_sample_data(void)
{
    product_add("Cast Iron Skillet 10 inch", "Kitchen",  249900, 24);
    product_add("Copper-Base Saucepan",      "Kitchen",  189900, 18);
    product_add("Teak Spoon Set (3)",        "Kitchen",   64900, 60);
    product_add("Glass Storage Jars (4)",    "Kitchen",   89900, 40);
    product_add("Block-Print Bedsheet Set",  "Home",     219900, 30);
    product_add("Woven Jute Rug 4x6",        "Home",     329900,  9);
    product_add("Soy Candle - Monsoon",      "Home",      54900, 75);
    product_add("Neem Wood Comb",            "Care",      29900, 120);
    product_add("Coconut Oil 500ml",         "Care",      44900, 80);
    product_add("Insulated Steel Bottle",    "Desk",     119900, 50);
    product_add("Linen Notebook A5",         "Desk",      34900, 100);
    product_add("Canvas Everyday Tote",      "Desk",      79900, 45);
    products_save();
}

void store_init(void)
{
    FILE *f = fopen(PRODUCT_FILE, "r");
    if (!f) { load_sample_data(); return; }

    n_products = 0;
    while (n_products < MAX_PRODUCTS) {
        Product *p = &products[n_products];
        if (fscanf(f, "%d|%49[^|]|%19[^|]|%d|%d\n",
                   &p->id, p->name, p->category, &p->price, &p->stock) != 5) break;
        n_products++;
    }
    fclose(f);
}

int      product_count(void)      { return n_products; }
Product *product_at(int index)    { return (index >= 0 && index < n_products) ? &products[index] : NULL; }

Product *product_find(int id)
{
    int i;
    for (i = 0; i < n_products; i++)
        if (products[i].id == id) return &products[i];
    return NULL;
}

static void print_rule(void)
{
    printf("+----+------------------------------+-----------+--------------+-------+\n");
}

static void print_header(void)
{
    printf("\n");
    print_rule();
    printf("| ID | Product                      | Category  |        Price | Stock |\n");
    print_rule();
}

static void print_product(const Product *p)
{
    char price[32];
    money_text(p->price, price, sizeof price);
    if (p->stock > 0) printf("| %2d | %-28.28s | %-9.9s | %12s | %5d |\n", p->id, p->name, p->category, price, p->stock);
    else              printf("| %2d | %-28.28s | %-9.9s | %12s | %5s |\n", p->id, p->name, p->category, price, "SOLD");
}

void product_list(const char *category)
{
    int i, shown = 0;
    char want[CAT_LEN], have[CAT_LEN];
    lower(category ? category : "", want, sizeof want);

    print_header();
    for (i = 0; i < n_products; i++) {
        lower(products[i].category, have, sizeof have);
        if (want[0] && strcmp(want, have) != 0) continue;
        print_product(&products[i]);
        shown++;
    }
    if (shown) print_rule(); else printf("No products found.\n");
}

void product_search(const char *keyword)
{
    int i, shown = 0;
    char key[TEXT_LEN], name[NAME_LEN];
    lower(keyword, key, sizeof key);

    print_header();
    for (i = 0; i < n_products; i++) {
        lower(products[i].name, name, sizeof name);
        if (strstr(name, key)) { print_product(&products[i]); shown++; }
    }
    if (shown) print_rule(); else printf("Nothing matched \"%s\".\n", keyword);
}

int product_add(const char *name, const char *category, int price, int stock)
{
    Product *p;
    int i, max_id = 0;
    if (n_products >= MAX_PRODUCTS || price < 0 || stock < 0) return -1;
    for (i = 0; i < n_products; i++)
        if (products[i].id > max_id) max_id = products[i].id;

    p = &products[n_products++];
    p->id = max_id + 1;
    snprintf(p->name, NAME_LEN, "%s", name);         clean(p->name);
    snprintf(p->category, CAT_LEN, "%s", category);  clean(p->category);
    p->price = price;
    p->stock = stock;
    return p->id;
}

int product_restock(int id, int qty)
{
    Product *p = product_find(id);
    if (!p || qty <= 0) return -1;
    p->stock += qty;
    return products_save();
}

/* ------------------------------------------------------------ cart */

static int cart_index(int product_id)
{
    int i;
    for (i = 0; i < n_cart; i++)
        if (cart[i].product_id == product_id) return i;
    return -1;
}

/* returns 0 ok, 1 no such product, 2 out of stock, 3 bag full, 4 bad quantity */
int cart_add(int product_id, int qty)
{
    Product *p = product_find(product_id);
    int idx, want;
    if (!p) return 1;
    if (qty <= 0) return 4;
    if (p->stock <= 0) return 2;

    idx = cart_index(product_id);
    if (idx < 0) {
        if (n_cart >= MAX_CART) return 3;
        idx = n_cart++;
        cart[idx].product_id = product_id;
        cart[idx].qty = 0;
    }
    want = cart[idx].qty + qty;
    if (want > MAX_PER_LINE) want = MAX_PER_LINE;
    if (want > p->stock)     want = p->stock;
    cart[idx].qty = want;
    return 0;
}

void cart_set_qty(int product_id, int qty)
{
    int idx = cart_index(product_id);
    Product *p = product_find(product_id);
    if (idx < 0 || !p) return;
    if (qty > MAX_PER_LINE) qty = MAX_PER_LINE;
    if (qty > p->stock)     qty = p->stock;
    if (qty <= 0) {                               /* remove the line */
        cart[idx] = cart[--n_cart];
        return;
    }
    cart[idx].qty = qty;
}

int cart_is_empty(void) { return n_cart == 0; }

int cart_count(void)
{
    int i, n = 0;
    for (i = 0; i < n_cart; i++) n += cart[i].qty;
    return n;
}

Bill cart_bill(void)
{
    Bill b = {0, 0, 0};
    int i;
    for (i = 0; i < n_cart; i++) {
        Product *p = product_find(cart[i].product_id);
        if (p) b.subtotal += p->price * cart[i].qty;
    }
    b.shipping = (b.subtotal == 0 || b.subtotal >= FREE_SHIP_MIN) ? 0 : FLAT_SHIPPING;
    b.total = b.subtotal + b.shipping;
    return b;
}

void cart_show(void)
{
    int i;
    char a[32], b[32];
    Bill bill;

    if (n_cart == 0) { printf("\nYour bag is empty.\n"); return; }

    printf("\n+----+------------------------------+-----+--------------+\n");
    printf("| ID | Item                         | Qty |   Line total |\n");
    printf("+----+------------------------------+-----+--------------+\n");
    for (i = 0; i < n_cart; i++) {
        Product *p = product_find(cart[i].product_id);
        money_text(p->price * cart[i].qty, a, sizeof a);
        printf("| %2d | %-28.28s | %3d | %12s |\n", p->id, p->name, cart[i].qty, a);
    }
    printf("+----+------------------------------+-----+--------------+\n");
    bill = cart_bill();
    money_text(bill.subtotal, a, sizeof a);
    printf("\nSubtotal: %s\n", a);
    if (bill.shipping) { money_text(bill.shipping, a, sizeof a); printf("Shipping: %s\n", a); }
    else                 printf("Shipping: Free\n");
    money_text(bill.total, a, sizeof a);
    printf("Total:    %s\n", a);
    if (bill.shipping) {
        money_text(FREE_SHIP_MIN - bill.subtotal, b, sizeof b);
        printf("(Add %s more for free shipping)\n", b);
    }
}

/* ------------------------------------------------------------ orders */

static int next_order_id(void)
{
    FILE *f = fopen(ORDER_FILE, "r");
    char line[512];
    int id = 0;
    if (!f) return 1;
    while (fgets(line, sizeof line, f)) {
        int n = atoi(line);
        if (n > id) id = n;
    }
    fclose(f);
    return id + 1;
}

/*
 * Places the order. Stock is checked again just before it is reduced, the order is
 * written to orders.txt, and the cart is emptied. Returns the order id or -1.
 * File line:  id|date|customer|address|subtotal|shipping|total|pid:qty:price;pid:qty:price;
 */
int checkout(const char *customer, const char *address)
{
    char who[TEXT_LEN], where[TEXT_LEN], items[512] = "", piece[40], date[32];
    Bill bill;
    FILE *f;
    int i, id;
    time_t now = time(NULL);

    if (n_cart == 0) return -1;

    /* re-check stock before touching anything */
    for (i = 0; i < n_cart; i++) {
        Product *p = product_find(cart[i].product_id);
        if (!p || p->stock < cart[i].qty) return -1;
    }

    snprintf(who, sizeof who, "%s", customer);     clean(who);
    snprintf(where, sizeof where, "%s", address);  clean(where);
    bill = cart_bill();
    id = next_order_id();
    strftime(date, sizeof date, "%Y-%m-%d %H:%M", localtime(&now));

    for (i = 0; i < n_cart; i++) {
        Product *p = product_find(cart[i].product_id);
        snprintf(piece, sizeof piece, "%d:%d:%d;", p->id, cart[i].qty, p->price);
        strncat(items, piece, sizeof items - strlen(items) - 1);
        p->stock -= cart[i].qty;                   /* sold: reduce stock */
    }

    f = fopen(ORDER_FILE, "a");
    if (!f) return -1;
    fprintf(f, "%d|%s|%s|%s|%d|%d|%d|%s\n", id, date, who, where,
            bill.subtotal, bill.shipping, bill.total, items);
    fclose(f);

    products_save();
    n_cart = 0;
    return id;
}

void orders_show(void)
{
    FILE *f = fopen(ORDER_FILE, "r");
    char line[512];
    int any = 0;

    if (!f) { printf("\nNo orders yet.\n"); return; }

    while (fgets(line, sizeof line, f)) {
        char *id, *date, *who, *where, *sub, *ship, *total, *items, *rest = line;
        char t[32], u[32];
        char *tok;
        line[strcspn(line, "\n")] = '\0';

        id = next_field(&rest);    date  = next_field(&rest);
        who = next_field(&rest);   where = next_field(&rest);
        sub = next_field(&rest);   ship  = next_field(&rest);
        total = next_field(&rest); items = rest;
        if (!id || !date || !who || !where || !sub || !ship || !total || !items) continue;

        money_text(atoi(total), t, sizeof t);
        printf("\nOrder #%s  %s  -  %s  (%s)\n  Ship to: %s\n", id, date, t,
               atoi(ship) ? "shipping charged" : "free shipping", where);
        printf("  Customer: %s\n", who);

        for (tok = strtok(items, ";"); tok; tok = strtok(NULL, ";")) {
            int pid, qty, price;
            if (sscanf(tok, "%d:%d:%d", &pid, &qty, &price) == 3) {
                Product *p = product_find(pid);
                money_text(price * qty, u, sizeof u);
                printf("    %d x %-26.26s %12s\n", qty, p ? p->name : "(removed product)", u);
            }
        }
        any = 1;
    }
    fclose(f);
    if (!any) printf("\nNo orders yet.\n");
}
