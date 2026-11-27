/* store.h - Online Consumer-Goods Store: data structures and function list */
#ifndef STORE_H
#define STORE_H

#define MAX_PRODUCTS   200
#define MAX_CART       50
#define NAME_LEN       50
#define CAT_LEN        20
#define TEXT_LEN       100
#define MAX_PER_LINE   10

#define PRODUCT_FILE   "products.txt"
#define ORDER_FILE     "orders.txt"

#define FREE_SHIP_MIN  99900   /* free shipping at or above Rs 999.00 */
#define FLAT_SHIPPING   8000   /* otherwise Rs 80.00 */

/* All money is stored in paise (integer) so totals never drift. */
typedef struct {
    int  id;
    char name[NAME_LEN];
    char category[CAT_LEN];
    int  price;      /* paise */
    int  stock;
} Product;

typedef struct {
    int product_id;
    int qty;
} CartItem;

typedef struct {
    int subtotal;
    int shipping;
    int total;
} Bill;

/* ---- catalogue ---- */
void     store_init(void);                       /* load products, or create sample data */
int      product_count(void);
Product *product_at(int index);
Product *product_find(int id);
void     product_list(const char *category);     /* NULL or "" = all */
void     product_search(const char *keyword);
int      product_add(const char *name, const char *category, int price, int stock);
int      product_restock(int id, int qty);
int      products_save(void);

/* ---- shopping cart ---- */
int      cart_add(int product_id, int qty);      /* 0 = ok, else error code */
void     cart_set_qty(int product_id, int qty);  /* qty 0 removes the line */
void     cart_show(void);
int      cart_is_empty(void);
int      cart_count(void);                       /* total units in the bag */
Bill     cart_bill(void);

/* ---- checkout and orders ---- */
int      checkout(const char *customer, const char *address);  /* returns order id, or -1 */
void     orders_show(void);

/* ---- helpers ---- */
void     money_text(int paise, char *out, int size);  /* 149900 -> "Rs 1499.00" */

#endif
