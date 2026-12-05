#include "browser.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "Am79C973.h"

#include "images.h"
#include "terminal.h"

int https_mode = 0;
int browser_id;

static BrowserState browser;
static struct tcp_pcb *browser_pcb = NULL;
static char browser_host[1024];
static char browser_path[1024];
static int browser_in_progress = 0;
static int browser_headers_done = 0;

static int encode_utf8(uint32_t cp, char *buf) {
    if (cp <= 0x7F) {
        buf[0] = (char)cp;
        return 1;
    } else if (cp <= 0x7FF) {
        buf[0] = (char)(0xC0 | ((cp >> 6) & 0x1F));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp <= 0xFFFF) {
        buf[0] = (char)(0xE0 | ((cp >> 12) & 0x0F));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else if (cp <= 0x10FFFF) {
        buf[0] = (char)(0xF0 | ((cp >> 18) & 0x07));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

static void https_req_done_wrapper(int status, const char *response, size_t len, void *user_data) {
    https_req_t *req = (https_req_t *)user_data;

    if (!req) {
        for (int i = 0; i < MAX_ACTIVE_HTTPS; i++) {
            if (active_https_reqs[i] != NULL) {
                if ((response != NULL && active_https_reqs[i]->client.response_buf == response) ||
                    (!active_https_reqs[i]->client.is_active)) {
                    req = active_https_reqs[i];
                    break;
                }
            }
        }
    }

    if (!req) return;

    https_pool_remove(req);

    if (req->real_on_done) {
        req->real_on_done(status, response, len, req->real_user_data);
    }

    if (req->client.response_buf) {
        kfree(req->client.response_buf);
        req->client.response_buf = NULL;
    }
    kfree(req);
}

static int tag_match(const char* html, const char* tag) {
    int i = 0;
    while (tag[i]) {
        char c1 = html[i];
        char c2 = tag[i];
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return 0;
        i++;
    }
    char next = html[i];
    return (next == '\0' || next == '>' || next == ' ' || next == '\t' || next == '\n' || next == '\r' || next == '/');
}

void on_image_downloaded(RenderItem* item, uint8_t* data, size_t size) {
    if (size >= 26 && data[0] == 'B' && data[1] == 'M') {
        item->img_data = data;
        item->img_size = size;
        item->img_loaded = 1;
        browser.last_body_w = -1;
    } else {
        if (data) kfree(data);
    }
}

static void add_control_item(ItemType type) {
    if (browser.item_count >= MAX_RENDER_ITEMS) return;
    if (browser.item_count > 0) {
        ItemType last = browser.items[browser.item_count - 1].type;
        if ((type == ITEM_NEWLINE || type == ITEM_PARAGRAPH) && 
            (last == ITEM_PARAGRAPH || last == ITEM_LI)) {
            return;
        }
    }
    RenderItem* item = &browser.items[browser.item_count++];
    item->type = type;
    item->text[0] = '\0';
    item->href[0] = '\0';
}

void resolve_url(const char* base_url, const char* href, char* out_url, size_t max_len) {

    if (!href || href[0] == '\0') {
        out_url[0] = '\0';
        return;
    }

    if (strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0) {
        strncpy(out_url, href, max_len - 1);
        out_url[max_len - 1] = '\0';
        return;
    }

    if (href[0] == '/' && href[1] == '/') {
        const char* proto = (strncmp(base_url, "https://", 8) == 0) ? "https:" : "http:";
        ksnprintf(out_url, max_len, "%s%s", proto, href);
        return;
    }

    char host_part[256] = {0};
    const char* path_start = NULL;

    int proto_len = 0;
    if (strncmp(base_url, "https://", 8) == 0) proto_len = 8;
    else if (strncmp(base_url, "http://", 7) == 0) proto_len = 7;

    if (proto_len > 0) {
        const char* slash = base_url + proto_len;
        while (*slash && *slash != '/') slash++;
        size_t host_len = slash - base_url;
        if (host_len >= sizeof(host_part)) host_len = sizeof(host_part) - 1;
        strncpy(host_part, base_url, host_len);
        host_part[host_len] = '\0';
        path_start = (*slash == '/') ? slash : "/";
    }

    if (href[0] == '/') {
        ksnprintf(out_url, max_len, "%s%s", host_part, href);
        return;
    }

    char dir_path[256];
    strncpy(dir_path, path_start, sizeof(dir_path) - 1);
    dir_path[sizeof(dir_path) - 1] = '\0';

    char* last_slash = NULL;
    for (char* p = dir_path; *p; p++) {
        if (*p == '/') last_slash = p;
    }
    if (last_slash) {
        *(last_slash + 1) = '\0';
    } else {
        strcpy(dir_path, "/");
    }

    ksnprintf(out_url, max_len, "%s%s%s", host_part, dir_path, href);
}

int parse_url(const char *url, parsed_url_t *out) {
    if (!url || !out) return -1;

    out->is_https = 0;
    out->port = 80;
    out->host[0] = '\0';
    out->path[0] = '/';
    out->path[1] = '\0';

    const char *p = url;

    while (*p == ' ' || *p == '\t') p++;
    if (*p == '\0') return -1;

    if (strncmp(p, "https://", 8) == 0) {
        out->is_https = 1;
        out->port = 443;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        out->is_https = 0;
        out->port = 80;
        p += 7;
    }

    if (*p == '\0' || *p == '/') return -1;

    size_t h_idx = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#') {
        if (h_idx < sizeof(out->host) - 1) {
            out->host[h_idx++] = *p;
        }
        p++;
    }
    out->host[h_idx] = '\0';

    if (*p == ':') {
        p++;
        uint32_t custom_port = 0;
        while (*p >= '0' && *p <= '9') {
            custom_port = custom_port * 10 + (*p - '0');
            p++;
        }
        if (custom_port > 0 && custom_port <= 65535) {
            out->port = (uint16_t)custom_port;
        }
    }

    if (*p == '/' || *p == '?') {
        size_t p_idx = 0;
        if (*p == '?') {
            out->path[p_idx++] = '/';
        }
        while (*p && *p != '#' && p_idx < sizeof(out->path) - 1) {
            out->path[p_idx++] = *p++;
        }
        out->path[p_idx] = '\0';
    }

    return 0;
}

static void fetch_start_transport(const ip_addr_t *ipaddr, fetch_ctx_t *ctx) {
    if (ctx->url.is_https) {
        https_req_t *req = (https_req_t *)kmalloc(sizeof(https_req_t));
        if (!req) {
            if (ctx->on_done) ctx->on_done(-1, NULL, 0, ctx->user_data);
            kfree(ctx);
            return;
        }
        memset(req, 0, sizeof(https_req_t));

        if (https_pool_add(req) < 0) {
            kfree(req);
            if (ctx->on_done) ctx->on_done(-5, NULL, 0, ctx->user_data);
            kfree(ctx);
            return;
        }

        req->client.response_capacity = 524288;
        req->client.response_buf = (char *)kmalloc(req->client.response_capacity);
        if (!req->client.response_buf) {
            https_pool_remove(req);
            kfree(req);
            if (ctx->on_done) ctx->on_done(-1, NULL, 0, ctx->user_data);
            kfree(ctx);
            return;
        }

        strncpy(req->host, ctx->url.host, sizeof(req->host) - 1);
        strncpy(req->path, ctx->url.path, sizeof(req->path) - 1);
        req->real_on_done = ctx->on_done;
        req->real_user_data = ctx->user_data;

        int year, month, day, hour, min, sec;
        read_rtc(&year, &month, &day, &hour, &min, &sec);
        uint64_t unix_timestamp = to_unix_timestamp(year, month, day, hour, min, sec);
        uint32_t days = (uint32_t)(unix_timestamp / 86400) + 719528;
        uint32_t seconds = (uint32_t)(unix_timestamp % 86400);

        https_init(days, seconds, &req->client);
        req->client.response_len = 0;
        req->client.is_finished = 0;
        req->client.current_host = req->host;
        req->client.current_path = req->path;
        req->client.request_sent = 0;
        req->client.rx_len = 0;
        req->client.is_active = 1;
        req->client.on_done = https_req_done_wrapper;
        req->client.user_data = req;

        req->client.pcb = tcp_new();
        if (!req->client.pcb) {
            kfree(req->client.response_buf);
            https_pool_remove(req);
            kfree(req);
            if (ctx->on_done) ctx->on_done(-4, NULL, 0, ctx->user_data);
            kfree(ctx);
            return;
        }

        tcp_arg(req->client.pcb, &req->client);
        tcp_recv(req->client.pcb, https_on_tcp_recv);
        tcp_err(req->client.pcb, https_on_tcp_err);
        tcp_connect(req->client.pcb, ipaddr, ctx->url.port, https_on_tcp_connected);
    } else {
        int res = http_start_request(ipaddr, ctx->url.host, ctx->url.path, ctx->on_done, ctx->user_data);
        if (res != 0 && ctx->on_done) {
            ctx->on_done(-3, NULL, 0, ctx->user_data);
        }
    }

    kfree(ctx);
}

static void fetch_dns_cb(const char *name, const ip_addr_t *ipaddr, void *callback_arg) {
    (void)name;
    fetch_ctx_t *ctx = (fetch_ctx_t *)callback_arg;
    if (!ctx) return;

    if (ipaddr == NULL) {
        if (ctx->on_done) {
            ctx->on_done(-10, NULL, 0, ctx->user_data);
        }
        kfree(ctx);
        return;
    }

    fetch_start_transport(ipaddr, ctx);
}

int browser_fetch_url(const char *raw_url, http_done_cb_t on_done, void *user_data) {
    fetch_ctx_t *ctx = (fetch_ctx_t *)kmalloc(sizeof(fetch_ctx_t));
    if (!ctx) {
        if (on_done) on_done(-1, NULL, 0, user_data);
        return -1;
    }

    if (parse_url(raw_url, &ctx->url) != 0) {
        kfree(ctx);
        if (on_done) on_done(-2, NULL, 0, user_data);
        return -2;
    }

    ctx->on_done = on_done;
    ctx->user_data = user_data;

    ip_addr_t resolved_ip;
    err_t err = dns_gethostbyname(ctx->url.host, &resolved_ip, fetch_dns_cb, ctx);

    if (err == ERR_OK) {
        fetch_start_transport(&resolved_ip, ctx);
        return 0;
    } else if (err == ERR_INPROGRESS) {
        return 0;
    } else {
        kfree(ctx);
        if (on_done) on_done(-11, NULL, 0, user_data);
        return -11;
    }
}

char *http_split_headers_and_body(char *response_buf, size_t total_len, size_t *out_body_len) {
    if (!response_buf || total_len < 4) {
        return NULL;
    }

    for (size_t i = 0; i <= total_len - 4; i++) {
        if (response_buf[i]     == '\r' &&
            response_buf[i + 1] == '\n' &&
            response_buf[i + 2] == '\r' &&
            response_buf[i + 3] == '\n') {
            
            response_buf[i] = '\0';

            size_t body_offset = i + 4;
            if (out_body_len) {
                *out_body_len = total_len - body_offset;
            }

            return response_buf + body_offset;
        }
    }

    return NULL;
}

static int str_contains_icase(const char *haystack, const char *needle) {
    if (!haystack || !needle) return 0;
    for (size_t i = 0; haystack[i] != '\0'; i++) {
        size_t j = 0;
        while (needle[j] != '\0' && haystack[i + j] != '\0') {
            char c1 = haystack[i + j];
            char c2 = needle[j];
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
            if (c1 != c2) break;
            j++;
        }
        if (needle[j] == '\0') {
            return 1;
        }
    }
    return 0;
}

int http_is_chunked(const char *headers) {
    return str_contains_icase(headers, "transfer-encoding:") &&
           str_contains_icase(headers, "chunked");
}

size_t http_decode_chunked_inplace(char *body, size_t body_len) {
    if (!body || body_len == 0) return 0;

    size_t read_pos = 0;
    size_t write_pos = 0;

    while (read_pos < body_len) {
        size_t chunk_size = 0;
        int has_digits = 0;

        while (read_pos < body_len) {
            char c = body[read_pos];
            if (c >= '0' && c <= '9') {
                chunk_size = (chunk_size << 4) | (size_t)(c - '0');
                has_digits = 1;
            } else if (c >= 'a' && c <= 'f') {
                chunk_size = (chunk_size << 4) | (size_t)(c - 'a' + 10);
                has_digits = 1;
            } else if (c >= 'A' && c <= 'F') {
                chunk_size = (chunk_size << 4) | (size_t)(c - 'A' + 10);
                has_digits = 1;
            } else {
                break;
            }
            read_pos++;
        }

        if (!has_digits) {
            break;
        }

        while (read_pos < body_len && body[read_pos] != '\n') {
            read_pos++;
        }
        if (read_pos < body_len && body[read_pos] == '\n') {
            read_pos++;
        }

        if (chunk_size == 0) {
            break;
        }

        if (read_pos + chunk_size > body_len) {
            chunk_size = body_len - read_pos;
        }

        memmove(body + write_pos, body + read_pos, chunk_size);
        write_pos += chunk_size;
        read_pos += chunk_size;

        if (read_pos < body_len && body[read_pos] == '\r') read_pos++;
        if (read_pos < body_len && body[read_pos] == '\n') read_pos++;
    }

    body[write_pos] = '\0';
    return write_pos;
}

void on_image_loaded(int status, const char *response, size_t len, void *user_data) {

    img_fetch_ctx_t *img_ctx = (img_fetch_ctx_t *)user_data;
    if (!img_ctx) return;

    term_printf("[IMG DEBUG] status=%d url=%s\n", status, img_ctx->item->href);

    if (img_ctx->generation != browser.page_generation || status != 0 || !response) {
        kfree(img_ctx);
        return;
    }

    RenderItem *item = img_ctx->item;
    kfree(img_ctx);

    size_t body_len = 0;
    char *body = http_split_headers_and_body((char *)response, len, &body_len);
    if (!body || body_len == 0) return;

    if (http_is_chunked(response)) {
        body_len = http_decode_chunked_inplace(body, body_len);
    }

    size_t bmp_size = 0;
    uint8_t *bmp_data = decode_image_to_bmp((const uint8_t *)body, body_len, &bmp_size);
    if (bmp_data) {
        item->img_data = bmp_data;
        item->img_size = bmp_size;
        item->img_loaded = 1;
        browser.last_body_w = -1;
    }
}

void parse_html(const char* html) {
    browser.item_count = 0;
    browser.scroll_y = 0;

    ItemType current_type = ITEM_TEXT;
    char current_href[256] = {0};
    int in_invisible = 0;
    int in_list = 0;
    int i = 0;

    int in_title = 0;
    int title_idx = 0;
    browser.page_title[0] = '\0';

    while (html[i] && browser.item_count < MAX_RENDER_ITEMS) {
        if (html[i] == '<') {
            const char* tag = &html[i] + 1;

            if (strncmp(tag, "!--", 3) == 0) {
                const char* end_comment = strstr(tag + 3, "-->");
                if (end_comment) {
                    i = (end_comment - html) + 3;
                    continue;
                }
            }

            if (tag_match(tag, "head") || tag_match(tag, "style") || tag_match(tag, "script")) {
                in_invisible = 1;
            } else if (tag_match(tag, "/head") || tag_match(tag, "/style") || tag_match(tag, "/script")) {
                in_invisible = 0;
            } 

            if (tag_match(tag, "title")) {
                in_title = 1;
                title_idx = 0;
            } else if (tag_match(tag, "/title")) {
                in_title = 0;
                browser.page_title[title_idx] = '\0';
                uint64_t new_title = (uint64_t)kmalloc(256);
                if(new_title != 0) {
                    ksnprintf((char*)new_title, 256, "%s - Browser", browser.page_title);
                    set_window_title(browser_id, (const char*)new_title);
                }
            }

            else if (!in_invisible) {
                if (tag_match(tag, "h1") || tag_match(tag, "h2") || tag_match(tag, "h3")) {
                    add_control_item(ITEM_PARAGRAPH);
                    current_type = ITEM_HEADER;
                } else if (tag_match(tag, "/h1") || tag_match(tag, "/h2") || tag_match(tag, "/h3")) {
                    current_type = ITEM_TEXT;
                    add_control_item(ITEM_PARAGRAPH);
                } else if (tag_match(tag, "p") || tag_match(tag, "div") || tag_match(tag, "/div")) {
                    add_control_item(ITEM_PARAGRAPH);
                } else if (tag_match(tag, "br")) {
                    add_control_item(ITEM_NEWLINE);
                } else if (tag_match(tag, "hr")) {
                    add_control_item(ITEM_HR);
                } else if (tag_match(tag, "ul") || tag_match(tag, "ol")) {
                    in_list = 1;
                    add_control_item(ITEM_NEWLINE);
                } else if (tag_match(tag, "/ul") || tag_match(tag, "/ol")) {
                    in_list = 0;
                    add_control_item(ITEM_PARAGRAPH);
                } else if (tag_match(tag, "li")) {
                    add_control_item(ITEM_LI);
                } else if (tag_match(tag, "b") || tag_match(tag, "strong")) {
                    if (current_type == ITEM_TEXT) current_type = ITEM_BOLD;
                } else if (tag_match(tag, "/b") || tag_match(tag, "/strong")) {
                    if (current_type == ITEM_BOLD) current_type = ITEM_TEXT;
                } else if (tag_match(tag, "code") || tag_match(tag, "pre")) {
                    if (current_type == ITEM_TEXT) current_type = ITEM_CODE;
                } else if (tag_match(tag, "/code") || tag_match(tag, "/pre")) {
                    if (current_type == ITEM_CODE) current_type = ITEM_TEXT;
                } else if (tag_match(tag, "a")) {
                    current_type = ITEM_LINK;
                    current_href[0] = '\0';
                    const char* p = tag + 1;
                    while (*p && *p != '>') {
                        if ((strncmp(p, "href=", 5) == 0 || strncmp(p, "HREF=", 5) == 0)) {
                            p += 5;
                            char quote = 0;
                            if (*p == '"' || *p == '\'') quote = *p++;
                            int h_idx = 0;
                            while (*p && *p != '>' && (quote ? *p != quote : *p != ' ') && h_idx < 255) {
                                current_href[h_idx++] = *p++;
                            }
                            current_href[h_idx] = '\0';
                            break;
                        }
                        p++;
                    }
                } else if (tag_match(tag, "/a")) {
                    current_type = ITEM_TEXT;
                } else if (tag_match(tag, "img")) {
                    term_printf("[RAW IMG] %.120s\n", tag);

                    char src_raw[256] = {0};
                    const char* p = tag + 3;
                    while (*p && *p != '>') {
                        if ((p == tag + 3 || *(p - 1) == ' ' || *(p - 1) == '\t' || *(p - 1) == '\n' || *(p - 1) == '\r') &&
                            (strncmp(p, "src=", 4) == 0 || strncmp(p, "SRC=", 4) == 0)) {
                            p += 4;
                            char quote = 0;
                            if (*p == '"' || *p == '\'') quote = *p++;
                            int s_idx = 0;
                            while (*p && *p != '>' && (quote ? *p != quote : *p != ' ') && s_idx < 255) {
                                src_raw[s_idx++] = *p++;
                            }
                            src_raw[s_idx] = '\0';
                            if (src_raw[0] != '\0') break;
                        }
                        p++;
                    }

                    if (src_raw[0] != '\0' && browser.item_count < MAX_RENDER_ITEMS) {
                        RenderItem* item = &browser.items[browser.item_count++];
                        memset(item, 0, sizeof(RenderItem));
                        item->type = ITEM_IMG;
                        item->indent = in_list ? 20 : 0;

                        resolve_url(browser.url, src_raw, item->href, sizeof(item->href));

                        if (item->href[0] != '\0') {
                            img_fetch_ctx_t *img_ctx = (img_fetch_ctx_t *)kmalloc(sizeof(img_fetch_ctx_t));
                            if (img_ctx) {
                                img_ctx->item = item;
                                img_ctx->generation = browser.page_generation;
                                browser_fetch_url(item->href, on_image_loaded, img_ctx);
                            }
                        }
                    }
                }
                
            }

            while (html[i] && html[i] != '>') i++;
            if (html[i] == '>') i++;
        } else {

            if (in_title) {
                if (title_idx < 127 && html[i] != '\n' && html[i] != '\r') {
                    browser.page_title[title_idx++] = html[i];
                }
                i++;
                continue;
            }

            if (in_invisible) {
                i++;
                continue;
            }

            while (html[i] == ' ' || html[i] == '\n' || html[i] == '\r' || html[i] == '\t') i++;
            if (html[i] == '<' || html[i] == '\0') continue;

            char word[128];
            int w_idx = 0;

            while (html[i] && html[i] != '<' && html[i] != ' ' && html[i] != '\n' && html[i] != '\r' && html[i] != '\t' && w_idx < 127) {
                if (html[i] == '&') {
                    if (strncmp(&html[i], "&nbsp;", 6) == 0) { word[w_idx++] = ' '; i += 6; continue; }
                    if (strncmp(&html[i], "&lt;", 4) == 0)   { word[w_idx++] = '<'; i += 4; continue; }
                    if (strncmp(&html[i], "&gt;", 4) == 0)   { word[w_idx++] = '>'; i += 4; continue; }
                    if (strncmp(&html[i], "&amp;", 5) == 0)  { word[w_idx++] = '&'; i += 5; continue; }
                    if (strncmp(&html[i], "&quot;", 6) == 0) { word[w_idx++] = '"'; i += 6; continue; }
                    if (strncmp(&html[i], "&copy;", 6) == 0) {
                        word[w_idx++] = (char)0xC2;
                        word[w_idx++] = (char)0xA9;
                        i += 6;
                        continue;
                    }
                }
                if (html[i] == '&' && html[i + 1] == '#') {
                    int j = i + 2;
                    uint32_t cp = 0;
                    int is_hex = 0;
                    if (html[j] == 'x' || html[j] == 'X') {
                        is_hex = 1;
                        j++;
                    }
                    while (html[j] && html[j] != ';' && j - i < 12) {
                        char c = html[j];
                        if (!is_hex && c >= '0' && c <= '9') {
                            cp = cp * 10 + (c - '0');
                        } else if (is_hex && c >= '0' && c <= '9') {
                            cp = cp * 16 + (c - '0');
                        } else if (is_hex && c >= 'a' && c <= 'f') {
                            cp = cp * 16 + (c - 'a' + 10);
                        } else if (is_hex && c >= 'A' && c <= 'F') {
                            cp = cp * 16 + (c - 'A' + 10);
                        } else {
                            break;
                        }
                        j++;
                    }
                    if (html[j] == ';' && cp > 0 && w_idx < 123) {
                        w_idx += encode_utf8(cp, &word[w_idx]);
                        i = j + 1;
                        continue;
                    }
                }
                word[w_idx++] = html[i++];
            }
            word[w_idx] = '\0';

            if (w_idx > 0) {
                RenderItem* item = &browser.items[browser.item_count++];
                item->type = current_type;
                item->indent = in_list ? 20 : 0;
                strncpy(item->text, word, 128);
                strncpy(item->href, current_href, 256);
            }

        }
    }
    browser.last_body_w = -1;
}

void layout_items(int body_w) {
    if (body_w == browser.last_body_w) return;
    browser.last_body_w = body_w;

    int margin = 10;
    int cur_x = margin;
    int cur_y = TOOLBAR_H + 10;

    for (int i = 0; i < browser.item_count; i++) {
        RenderItem* item = &browser.items[i];

        if (item->type == ITEM_NEWLINE) {
            cur_x = margin + item->indent;
            cur_y += LINE_HEIGHT;
            item->w = 0; item->h = 0;
            continue;
        }

        if (item->type == ITEM_PARAGRAPH) {
            cur_x = margin + item->indent;
            cur_y += LINE_HEIGHT + 6;
            item->w = 0; item->h = 0;
            continue;
        }

        if (item->type == ITEM_LI) {
            cur_y += LINE_HEIGHT + 2;
            item->x = margin + 12;
            item->y = cur_y;
            item->w = 6;
            item->h = CHAR_H;
            cur_x = margin + 24;
            continue;
        }

        if (item->type == ITEM_HR) {
            cur_y += LINE_HEIGHT;
            item->x = margin;
            item->y = cur_y;
            item->w = body_w - margin * 2;
            item->h = 2;
            cur_x = margin;
            cur_y += 8;
            continue;
        }

        if (item->type == ITEM_IMG) {
            int img_w = 64;
            int img_h = 64;

            if (item->img_loaded && item->img_data && item->img_size >= 26) {
                img_w = *(int32_t*)(item->img_data + 18);
                img_h = *(int32_t*)(item->img_data + 22);
                if (img_h < 0) img_h = -img_h;
            }

            int left_bound = margin + item->indent;
            if (cur_x + img_w > body_w - margin && cur_x > left_bound) {
                cur_x = left_bound;
                cur_y += LINE_HEIGHT;
            }

            item->x = cur_x;
            item->y = cur_y;
            item->w = img_w;
            item->h = img_h;

            cur_x += img_w + CHAR_W;
            if (img_h > LINE_HEIGHT) {
                cur_y += (img_h - LINE_HEIGHT);
            }
            continue;
        }

        int word_w = get_string_width(item->text);
        int left_bound = margin + item->indent;

        if (cur_x < left_bound) {
            cur_x = left_bound;
        }

        if (cur_x + word_w > body_w - margin && cur_x > left_bound) {
            cur_x = left_bound;
            cur_y += LINE_HEIGHT;
        }

        item->x = cur_x;
        item->y = cur_y;
        item->w = word_w;
        item->h = CHAR_H;

        cur_x += word_w + CHAR_W;
    }
}

static void browser_close(struct tcp_pcb *tpcb) {
    if (tpcb != NULL) {
        tcp_arg(tpcb, NULL);
        tcp_sent(tpcb, NULL);
        tcp_recv(tpcb, NULL);
        tcp_err(tpcb, NULL);
        tcp_close(tpcb);
    }
    browser_pcb = NULL;
    browser_in_progress = 0;
}

static void browser_err_cb(void *arg, err_t err) {
    (void)arg;
    const char* dns_error_html = 
        "<h1>TCP Error</h1>"
        "<p>ERR_CONNECTION_RESET</p>";
        browser_in_progress = 0;
        parse_html(dns_error_html);
    browser_pcb = NULL;
    browser_in_progress = 0;
}

static err_t browser_connected_cb(void *arg, struct tcp_pcb *tpcb, err_t err) {
    (void)arg;

    if (err != ERR_OK) {
        const char* dns_error_html = 
        "<h1>This site can't be reached</h1>"
        "<p>ERR_CONNECTION_REFUSED</p>";
        browser_in_progress = 0;
        parse_html(dns_error_html);
        browser_close(tpcb);
        return err;
    }

    char request[512];
    strcpy(request, "GET ");
    strcat(request, browser_path);
    strcat(request, " HTTP/1.0\r\nHost: ");
    strcat(request, browser_host);
    strcat(request, "\r\nUser-Agent: OrangeOS/1.2\r\nConnection: close\r\n\r\n");

    err_t wr_err = tcp_write(tpcb, request, (u16_t)strlen(request), TCP_WRITE_FLAG_COPY);
    if (wr_err == ERR_OK) {
        tcp_output(tpcb);
    } else {
        const char* dns_error_html = 
        "<h1>TCP Error</h1>"
        "<p>Could not write TCP.</p>";
        browser_in_progress = 0;
        parse_html(dns_error_html);
        browser_close(tpcb);
    }

    return ERR_OK;
}

int curl_headers_done = 0;

static char *html_buffer = NULL;
static size_t html_size = 0;
static size_t html_capacity = 0;
static char prev_char = 0;

void browser_reset_html() {
    if (html_buffer != NULL) {
        kfree(html_buffer);
        html_buffer = NULL;
    }
    html_size = 0;
    html_capacity = 0;
    prev_char = 0;
    curl_headers_done = 0;

    for(int i = 0; i < MAX_RENDER_ITEMS; i++) {
        if(browser.items[i].img_data != 0) {
            kfree(browser.items[i].img_data);
            browser.items[i].img_data = 0;
        }
    }

}

static void append_html_data(const char *data, size_t len) {
    if (len == 0) return;

    if (html_buffer == NULL || html_size + len + 1 > html_capacity) {
        size_t new_capacity = (html_capacity == 0) ? 4096 : html_capacity * 2;
        while (new_capacity < html_size + len + 1) {
            new_capacity *= 2;
        }

        char *new_buf = (char *)kmalloc(new_capacity);
        if (!new_buf) return;

        if (html_buffer != NULL) {
            memcpy(new_buf, html_buffer, html_size);
            kfree(html_buffer);
        }

        html_buffer = new_buf;
        html_capacity = new_capacity;
    }

    memcpy(html_buffer + html_size, data, len);
    html_size += len;
    html_buffer[html_size] = '\0';
}

static err_t browser_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    (void)arg;

    if (p == NULL) {
        browser_close(tpcb);
        parse_html(html_buffer);
        return ERR_OK;
    }

    if (err != ERR_OK) {
        pbuf_free(p);
        return err;
    }

    tcp_recved(tpcb, p->tot_len);

    struct pbuf *q = p;
    while (q != NULL) {
        const char *data = (const char *)q->payload;
        u16_t i = 0;

        if (!curl_headers_done) {
            for (; i < q->len; i++) {
                char c = data[i];
                if (c == '\r') continue;

                if (c == '\n' && prev_char == '\n') {
                    curl_headers_done = 1;
                    i++;
                    break;
                }
                prev_char = c;
            }
        }

        if (curl_headers_done && i < q->len) {
            append_html_data(data + i, q->len - i);
        }

        q = q->next;
    }

    pbuf_free(p);
    return ERR_OK;
}

void on_page_loaded(int status, const char *response, size_t len, void *user_data) {
    (void)user_data;

    if (status == 0 && response != NULL) {
        size_t body_len = 0;
        char *body = http_split_headers_and_body((char *)response, len, &body_len);

        if (body != NULL) {
            if (http_is_chunked(response)) {
                body_len = http_decode_chunked_inplace(body, body_len);
            }
            body[body_len] = '\0';
            parse_html(body);
        }
    } else {
        char error_html[1024];
        ksnprintf(error_html, sizeof(error_html), "<h1>Connection Error</h1><p>Error code: %d</p>", status);
        parse_html(error_html);
    }

    browser_in_progress = 0;
}

void load_url(const char* url) {

    parsed_url_t* target = kmalloc(sizeof(parsed_url_t));
    if(target == 0) {
        parse_html("<h1>Out of memory</h1>");
        return;
    }

    if (parse_url(url, target) != 0) {
        parse_html("<h1>Invalid URL</h1>");
        return;
    }

    ksnprintf(browser.url, sizeof(browser.url), "%s://%s%s", target->is_https ? "https" : "http", target->host, target->path);
    browser.url_len = strlen(browser.url);

    https_mode = target->is_https;

    browser_reset_html();

    memcpy(browser_host, target->host, sizeof(browser_host));
    memcpy(browser_path, target->path, sizeof(browser_path));

    browser_in_progress = 1;
    browser_headers_done = 0;

    browser_fetch_url(browser.url, on_page_loaded, NULL);

}

static int hex_char_to_int(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void url_decode_utf8(const char *src, char *dst, size_t max_dst) {
    if (!src || !dst || max_dst == 0) return;

    size_t s = 0;
    size_t d = 0;

    while (src[s] != '\0' && d + 1 < max_dst) {
        if (src[s] == '%' && src[s + 1] != '\0' && src[s + 2] != '\0') {
            int hi = hex_char_to_int(src[s + 1]);
            int lo = hex_char_to_int(src[s + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[d++] = (char)((hi << 4) | lo);
                s += 3;
                continue;
            }
        }
        dst[d++] = src[s++];
    }
    dst[d] = '\0';
}

static int is_url_safe_char(unsigned char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return 1;
    if (c == '-' || c == '_' || c == '.' || c == '~' ||
        c == '/' || c == ':' || c == '?' || c == '&' ||
        c == '=' || c == '#' || c == '+' || c == '%') {
        return 1;
    }
    return 0;
}

void url_encode_path(const char *src, char *dst, size_t max_dst) {
    static const char hex[] = "0123456789ABCDEF";
    if (!src || !dst || max_dst == 0) return;

    size_t s = 0;
    size_t d = 0;

    while (src[s] != '\0') {
        unsigned char c = (unsigned char)src[s];
        if (is_url_safe_char(c)) {
            if (d + 1 >= max_dst) break;
            dst[d++] = (char)c;
        } else {
            if (d + 3 >= max_dst) break;
            dst[d++] = '%';
            dst[d++] = hex[(c >> 4) & 0x0F];
            dst[d++] = hex[c & 0x0F];
        }
        s++;
    }
    dst[d] = '\0';
}

void browser_on_draw(const struct window* win, int body_x, int body_y, int body_w, int body_h) {
    layout_items(win->width);
    
    draw_window_rect(win, 0, 0, win->width, win->height, 245, 245, 245, 255);
    
    for (int i = 0; i < browser.item_count; i++) {
        RenderItem* item = &browser.items[i];

        if (item->type == ITEM_NEWLINE || item->type == ITEM_PARAGRAPH) {
            continue;
        }

        int draw_y = item->y - browser.scroll_y;
        if (draw_y + item->h < TOOLBAR_H || draw_y > win->height) {
            continue;
        }

        int draw_x = item->x;

        if (item->type == ITEM_IMG) {
            if (item->img_loaded && item->img_data != NULL) {
                //draw_window_bmp(win, item->img_data, item->img_size, draw_x, draw_y);
            } else {
                draw_window_rect(win, draw_x, draw_y, item->w, item->h, 220, 220, 220, 255);
                draw_window_line(win, draw_x, draw_y, draw_x + item->w, draw_y + item->h, 160, 160, 160, 255);
                draw_window_line(win, draw_x + item->w, draw_y, draw_x, draw_y + item->h, 160, 160, 160, 255);
            }
        } else if (item->type == ITEM_LI) {
            draw_window_rect(win, draw_x, draw_y + (CHAR_H / 2) - 2, 4, 4, 40, 40, 40, 255);
        } else if (item->type == ITEM_HR) {
            draw_window_line(win, draw_x, draw_y, draw_x + item->w, draw_y, 160, 160, 160, 255);
        } else if (item->type == ITEM_HEADER) {
            win_printf(win, draw_x, draw_y, 160, 20, 20, 255, "%s", item->text);
            win_printf(win, draw_x + 1, draw_y, 160, 20, 20, 255, "%s", item->text);
            draw_window_line(win, draw_x, draw_y + CHAR_H + 1, draw_x + item->w, draw_y + CHAR_H + 1, 160, 20, 20, 255);
        } else if (item->type == ITEM_BOLD) {
            win_printf(win, draw_x, draw_y, 10, 10, 10, 255, "%s", item->text);
            win_printf(win, draw_x + 1, draw_y, 10, 10, 10, 255, "%s", item->text);
        } else if (item->type == ITEM_CODE) {
            draw_window_rect(win, draw_x - 2, draw_y - 1, item->w + 4, CHAR_H + 2, 230, 230, 235, 255);
            win_printf(win, draw_x, draw_y, 150, 30, 90, 255, "%s", item->text);
        } else if (item->type == ITEM_LINK) {
            win_printf(win, draw_x, draw_y, 0, 80, 220, 255, "%s", item->text);
            draw_window_line(win, draw_x, draw_y + CHAR_H, draw_x + item->w, draw_y + CHAR_H, 0, 80, 220, 255);
        } else {
            win_printf(win, draw_x, draw_y, 20, 20, 20, 255, "%s", item->text);
        }
    }
    
    draw_window_rect(win, 0, 0, win->width, TOOLBAR_H, 210, 210, 210, 255);
    draw_window_line(win, 0, TOOLBAR_H, win->width, TOOLBAR_H, 120, 120, 120, 255);
    
    browser.btn_back.rel_x = 6; browser.btn_back.rel_y = 6; browser.btn_back.width = 28; browser.btn_back.height = 28;
    browser.btn_go.rel_x = win->width - 46; browser.btn_go.rel_y = 6; browser.btn_go.width = 40; browser.btn_go.height = 28;
    
    draw_window_button(win, 0, 0, &browser.btn_back);
    draw_window_button(win, 0, 0, &browser.btn_go);
    
    int url_box_x = 40;
    int url_box_y = 6;
    int url_box_w = win->width - 92;
    int url_box_h = 28;
    
    draw_window_rect(win, url_box_x, url_box_y, url_box_w, url_box_h, 255, 255, 255, 255);
    if (browser.url_focused) {
        draw_window_line(win, url_box_x, url_box_y, url_box_x + url_box_w, url_box_y, 0, 120, 215, 255);
        draw_window_line(win, url_box_x, url_box_y + url_box_h, url_box_x + url_box_w, url_box_y + url_box_h, 0, 120, 215, 255);
    }

    char encoded_url[1024];
    url_encode_path(browser.url, encoded_url, sizeof(encoded_url));

    win_printf(win, url_box_x + 6, url_box_y + 6, 0, 0, 0, 255, "%s%s", encoded_url, browser.url_focused ? "_" : "");
}

void browser_on_mouse(const struct window* win, int click_x, int click_y, int is_left_pressed) {
    if (!is_left_pressed) return;
    
    if (is_button_clicked(&browser.btn_back, click_x, click_y, is_left_pressed)) {
        browser.scroll_y = 0;
        return;
    }
    if (is_button_clicked(&browser.btn_go, click_x, click_y, is_left_pressed)) {
        browser.url_focused = 0;
        load_url(browser.url);
        return;
    }
    
    if (click_y < TOOLBAR_H && click_x >= 40) {
        browser.url_focused = 1;
        return;
    }
    
    browser.url_focused = 0;
    
    int page_y = click_y + browser.scroll_y;
    for (int i = 0; i < browser.item_count; i++) {
        RenderItem* item = &browser.items[i];
        if (item->type == ITEM_LINK) {
            if (click_x >= item->x && click_x <= item->x + item->w &&
                page_y >= item->y && page_y <= item->y + item->h) {
                char target_url[1024];
                resolve_url(browser_host, item->href, target_url, sizeof(target_url));
                load_url(item->href);
                return;
            }
        }
    }
}

void browser_on_key(const struct window* win, char key) {
    if (browser.url_focused) {
        if (key == '\n' || key == '\r') {
            browser.url_focused = 0;
            load_url(browser.url);
        } else if (key == '\b' || key == 127) {
            if (browser.url_len > 0) {
                browser.url[--browser.url_len] = '\0';
            }
        } else if (key >= 32 && key <= 126 && browser.url_len < 254) {
            browser.url[browser.url_len++] = key;
            browser.url[browser.url_len] = '\0';
        }
    } else {
        if (key == 's' || key == 'S') browser.scroll_y += 20;
        if (key == 'w' || key == 'W') {
            browser.scroll_y -= 20;
            if (browser.scroll_y < 0) browser.scroll_y = 0;
        }
    }
}

void launch_browser() {
    browser_id = createWindow(100, 80, 640, 480, "Browser", browser_on_draw, browser_on_mouse);
    set_window_key_callback(browser_id, browser_on_key);
}