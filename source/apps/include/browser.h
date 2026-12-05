#include "core.h"
#include "https.h"

void launch_browser();

#define CHAR_W 5
#define CHAR_H 15
#define LINE_HEIGHT (CHAR_H + 4)
#define TOOLBAR_H 40

typedef enum {
    ITEM_TEXT,
    ITEM_LINK,
    ITEM_HEADER,
    ITEM_BOLD,
    ITEM_CODE,
    ITEM_NEWLINE,
    ITEM_PARAGRAPH,
    ITEM_LI,
    ITEM_HR,
    ITEM_IMG
} ItemType;

typedef struct {
    ItemType type;
    char text[128];
    char href[256];
    int x, y, w, h;
    int indent;
    uint8_t* img_data;
    size_t img_size;
    int img_loaded;
} RenderItem;

#define MAX_RENDER_ITEMS 8192

typedef struct {
    char url[256];
    int url_len;
    int url_focused;
    int scroll_y;
    
    RenderItem items[MAX_RENDER_ITEMS];
    int item_count;
    
    button_t btn_back;
    button_t btn_go;
    int last_body_w;

    char page_title[128];

    uint32_t page_generation;

} BrowserState;

typedef struct {
    int is_https;
    uint16_t port;
    char host[1024];
    char path[1024];
} parsed_url_t;

typedef struct {
    parsed_url_t url;
    http_done_cb_t on_done;
    void *user_data;
} fetch_ctx_t;

typedef struct {
    RenderItem *item;
    uint32_t generation;
} img_fetch_ctx_t;