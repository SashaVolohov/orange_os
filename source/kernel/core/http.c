#include "core.h"
#include "http.h"

static void http_cleanup_and_finish(http_client_t *client, int status) {
    if (!client) return;
    client->is_active = 0;

    if (client->response_buf && client->response_len < client->response_capacity) {
        client->response_buf[client->response_len] = '\0';
    }

    if (client->on_done) {
        client->on_done(status, client->response_buf, client->response_len, client->user_data);
    }

    if (client->response_buf) {
        kfree(client->response_buf);
        client->response_buf = NULL;
    }
    kfree(client);
}

static err_t http_on_tcp_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    http_client_t *client = (http_client_t *)arg;

    if (p == NULL) {
        tcp_arg(tpcb, NULL);
        tcp_recv(tpcb, NULL);
        tcp_err(tpcb, NULL);
        tcp_close(tpcb);
        http_cleanup_and_finish(client, 0);
        return ERR_OK;
    }

    if (err != ERR_OK || !client) {
        pbuf_free(p);
        return err;
    }

    tcp_recved(tpcb, p->tot_len);

    struct pbuf *q = p;
    while (q != NULL) {
        if (client->response_len + q->len + 1 > client->response_capacity) {
            size_t new_cap = client->response_capacity * 2;
            while (new_cap < client->response_len + q->len + 1) {
                new_cap *= 2;
            }
            char *new_buf = (char *)kmalloc(new_cap);
            if (new_buf) {
                memcpy(new_buf, client->response_buf, client->response_len);
                kfree(client->response_buf);
                client->response_buf = new_buf;
                client->response_capacity = new_cap;
            } else {
                pbuf_free(p);
                tcp_abort(tpcb);
                http_cleanup_and_finish(client, -2);
                return ERR_ABRT;
            }
        }

        memcpy(client->response_buf + client->response_len, q->payload, q->len);
        client->response_len += q->len;
        q = q->next;
    }

    pbuf_free(p);
    return ERR_OK;
}

static void http_on_tcp_err(void *arg, err_t err) {
    (void)err;
    http_client_t *client = (http_client_t *)arg;
    http_cleanup_and_finish(client, -1);
}

static err_t http_on_tcp_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    http_client_t *client = (http_client_t *)arg;
    if (err != ERR_OK || !client) {
        return err;
    }

    char request[1024];
    int req_len = ksnprintf(
        request, sizeof(request),
        "GET %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: OrangeOS/1.2\r\n"
        "Connection: close\r\n\r\n",
        client->path, client->host
    );

    tcp_write(tpcb, request, req_len, TCP_WRITE_FLAG_COPY);
    tcp_output(tpcb);
    return ERR_OK;
}

int http_start_request(const ip_addr_t *ipaddr, const char *host, const char *path, http_done_cb_t on_done, void *user_data) {
    http_client_t *client = (http_client_t *)kmalloc(sizeof(http_client_t));
    if (!client) return -1;

    memset(client, 0, sizeof(http_client_t));
    client->response_capacity = 65536;
    client->response_buf = (char *)kmalloc(client->response_capacity);
    if (!client->response_buf) {
        kfree(client);
        return -1;
    }

    strncpy(client->host, host, sizeof(client->host) - 1);
    strncpy(client->path, (path && path) ? path : "/", sizeof(client->path) - 1);
    client->on_done = on_done;
    client->user_data = user_data;
    client->is_active = 1;

    client->pcb = tcp_new();
    if (!client->pcb) {
        kfree(client->response_buf);
        kfree(client);
        return -1;
    }

    tcp_arg(client->pcb, client);
    tcp_recv(client->pcb, http_on_tcp_recv);
    tcp_err(client->pcb, http_on_tcp_err);

    err_t err = tcp_connect(client->pcb, ipaddr, 80, http_on_tcp_connected);
    if (err != ERR_OK) {
        tcp_abort(client->pcb);
        kfree(client->response_buf);
        kfree(client);
        return -1;
    }

    return 0;
}