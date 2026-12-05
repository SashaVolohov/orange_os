#include "lwip/tcp.h"
#include "bearssl.h"

#include "http.h"

#define MAX_ACTIVE_HTTPS 8

typedef void (*https_done_cb_t)(int status, const char *response, size_t len, void *user_data);

typedef struct {
    struct tcp_pcb *pcb;
    https_done_cb_t on_done;
    void *user_data;
    const char *current_host;
    const char *current_path;
    char *response_buf;
    size_t response_len;
    size_t response_capacity;
    size_t rx_len;
    int request_sent;
    int is_active;
    int is_finished;

    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI]; 
    uint8_t rx_queue[16384];
} https_client_t;

typedef struct {
    https_client_t client;
    char host[1024];
    char path[1024];
    http_done_cb_t real_on_done;
    void *real_user_data;
    int slot_idx;
} https_req_t;

void https_poll(https_client_t *client);

extern https_req_t *active_https_reqs[MAX_ACTIVE_HTTPS];

err_t https_on_tcp_connected(void *arg, struct tcp_pcb *tpcb, err_t err);
err_t https_on_tcp_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err);
void https_init(uint32_t days, uint32_t seconds, https_client_t* client);
void https_on_tcp_err(void *arg, err_t err);
void get_entropy(void *dst, size_t len);
void https_pool_remove(https_req_t *req);
int https_pool_add(https_req_t *req);