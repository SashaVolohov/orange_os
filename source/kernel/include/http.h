#include "lwip/tcp.h"

typedef void (*http_done_cb_t)(int status, const char *response, size_t len, void *user_data);

typedef struct {
    struct tcp_pcb *pcb;
    char host[1024];
    char path[1024];

    char *response_buf;
    size_t response_len;
    size_t response_capacity;

    int is_active;
    http_done_cb_t on_done;
    void *user_data;
} http_client_t;

int http_start_request(const ip_addr_t *ipaddr, const char *host, const char *path, http_done_cb_t on_done, void *user_data);