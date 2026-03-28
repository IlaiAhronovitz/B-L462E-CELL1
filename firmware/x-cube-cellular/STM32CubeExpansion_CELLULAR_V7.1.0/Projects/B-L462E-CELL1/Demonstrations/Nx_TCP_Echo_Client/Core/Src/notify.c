/**
  ******************************************************************************
  * @file    notify.c
  * @brief   HTTP POST to ntfy.sh over plain TCP port 80 (no TLS required)
  *
  * Phase 4 implementation.
  * Uses NetXDuo NX_TCP_SOCKET directly — no HTTPS, no certificate needed.
  ******************************************************************************
  */

#include "notify.h"
#include "nx_api.h"
#include "nxd_dns.h"
#include <stdio.h>
#include <string.h>

#define LOG(fmt, ...) printf("[%s] " fmt "\r\n", __func__, ##__VA_ARGS__)

#define NTFY_SERVER_IP   IP_ADDRESS(188, 166, 150, 208)  /* ntfy.sh — resolved once */
#define NTFY_PORT        80U
#define NTFY_TIMEOUT     (30U * NX_IP_PERIODIC_RATE)     /* 30 seconds */
#define PACKET_WAIT      (5U  * NX_IP_PERIODIC_RATE)

/* ntfy.sh HTTP POST format:
   POST /<topic> HTTP/1.0\r\n
   Host: ntfy.sh\r\n
   Content-Type: text/plain\r\n
   Content-Length: <n>\r\n
   \r\n
   <message>
*/

int notify_send(NX_IP *ip_ptr, NX_PACKET_POOL *pool_ptr,
                const char *topic, const char *message)
{
    NX_TCP_SOCKET sock;
    NX_PACKET *pkt;
    UINT status;
    char headers[256];
    int msg_len = (int)strlen(message);

    /* Build HTTP request */
    int hdr_len = snprintf(headers, sizeof(headers),
        "POST /%s HTTP/1.0\r\n"
        "Host: ntfy.sh\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: %d\r\n"
        "\r\n",
        topic, msg_len);

    if (hdr_len < 0 || hdr_len >= (int)sizeof(headers)) {
        LOG("header buffer overflow");
        return -1;
    }

    /* Create socket */
    status = nx_tcp_socket_create(ip_ptr, &sock, (CHAR *)"ntfy",
                                  NX_IP_NORMAL, NX_FRAGMENT_OKAY,
                                  NX_IP_TIME_TO_LIVE, 4096, NULL, NULL);
    if (status != NX_SUCCESS) {
        LOG("socket create fail: %u", status);
        return -2;
    }

    status = nx_tcp_client_socket_bind(&sock, NX_ANY_PORT, NTFY_TIMEOUT);
    if (status != NX_SUCCESS) {
        LOG("bind fail: %u", status);
        nx_tcp_socket_delete(&sock);
        return -3;
    }

    /* Connect to ntfy.sh:80 */
    status = nx_tcp_client_socket_connect(&sock, NTFY_SERVER_IP,
                                          NTFY_PORT, NTFY_TIMEOUT);
    if (status != NX_SUCCESS) {
        LOG("connect fail: %u — check network link", status);
        nx_tcp_client_socket_unbind(&sock);
        nx_tcp_socket_delete(&sock);
        return -4;
    }
    LOG("connected to ntfy.sh:80");

    /* Allocate and send headers */
    status = nx_packet_allocate(pool_ptr, &pkt, NX_TCP_PACKET, PACKET_WAIT);
    if (status == NX_SUCCESS) {
        nx_packet_data_append(pkt, headers, (ULONG)hdr_len, pool_ptr, PACKET_WAIT);
        nx_packet_data_append(pkt, (void *)message, (ULONG)msg_len, pool_ptr, PACKET_WAIT);
        status = nx_tcp_socket_send(&sock, pkt, NTFY_TIMEOUT);
        if (status != NX_SUCCESS) {
            LOG("send fail: %u", status);
            nx_packet_release(pkt);
        }
    } else {
        LOG("packet alloc fail: %u", status);
    }

    /* Wait briefly for server response (optional — ntfy.sh returns 200 OK) */
    NX_PACKET *resp = NULL;
    if (nx_tcp_socket_receive(&sock, &resp, NTFY_TIMEOUT) == NX_SUCCESS) {
        nx_packet_release(resp);
        LOG("ntfy.sh responded OK");
    }

    /* Tear down */
    nx_tcp_socket_disconnect(&sock, NTFY_TIMEOUT);
    nx_tcp_client_socket_unbind(&sock);
    nx_tcp_socket_delete(&sock);

    if (status != NX_SUCCESS) {
        return -5;
    }

    LOG("notification sent: %s", message);
    return 0;
}
