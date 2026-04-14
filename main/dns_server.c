/*
 * dns_server.c — Captive portal DNS server implementation
 *
 * A minimal DNS server that responds to ALL A-record queries with
 * the ESP32 SoftAP IP (192.168.4.1).  This causes mobile devices
 * to detect a captive portal and auto-open the web UI.
 *
 * DNS wire format (simplified, enough for captive-portal use):
 *   Request:  [Header 12B] [Question section]
 *   Response: [Header 12B] [Question section] [Answer RR]
 */
#include "dns_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/err.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "DNS_SRV";

#define DNS_PORT       53
#define DNS_BUF_SIZE   512

/* AP IP address in network byte order: 192.168.4.1 */
#define AP_IP_BYTES    { 192, 168, 4, 1 }

/*
 * DNS header structure (12 bytes).
 * All multi-byte fields are network byte order (big-endian).
 */
typedef struct __attribute__((packed)) {
    uint16_t id;
    uint16_t flags;
    uint16_t qcount;   /* number of questions */
    uint16_t acount;   /* number of answers   */
    uint16_t nscount;
    uint16_t arcount;
} dns_header_t;

/*
 * Skip over the question section in a DNS packet.
 * Returns pointer past the question, or NULL on error.
 */
static const uint8_t *skip_question(const uint8_t *p, const uint8_t *end)
{
    /* Skip QNAME (sequence of labels terminated by 0x00) */
    while (p < end) {
        uint8_t len = *p;
        if (len == 0) {
            p++;         /* skip the zero terminator */
            break;
        }
        if ((len & 0xC0) == 0xC0) {
            /* Compressed label pointer — 2 bytes */
            p += 2;
            break;
        }
        p += 1 + len;   /* skip label length + label data */
    }

    /* Skip QTYPE (2) + QCLASS (2) */
    p += 4;

    return (p <= end) ? p : NULL;
}

/*
 * Build a DNS response with a single A record pointing to our AP IP.
 * Returns the total response length, or 0 on error.
 */
static int build_response(const uint8_t *query, int query_len, uint8_t *resp, int resp_size)
{
    if (query_len < (int)sizeof(dns_header_t) + 5) {
        return 0;  /* too short to be a valid query */
    }

    const dns_header_t *qhdr = (const dns_header_t *)query;
    uint16_t qcount = ntohs(qhdr->qcount);

    if (qcount == 0) return 0;

    /* Find end of the first question */
    const uint8_t *qbody = query + sizeof(dns_header_t);
    const uint8_t *qend  = skip_question(qbody, query + query_len);
    if (!qend) return 0;

    int question_len = (int)(qend - qbody);
    int total = sizeof(dns_header_t) + question_len + 16; /* 16 = answer RR */

    if (total > resp_size) return 0;

    /* Copy header and question section */
    memcpy(resp, query, sizeof(dns_header_t) + question_len);

    /* Modify header: set response flags */
    dns_header_t *rhdr = (dns_header_t *)resp;
    rhdr->flags  = htons(0x8000 | 0x0400);  /* QR=1, AA=1, RCODE=0 (no error) */
    rhdr->acount = htons(1);                 /* one answer */
    rhdr->nscount = 0;
    rhdr->arcount = 0;

    /* Append answer RR */
    uint8_t *ans = resp + sizeof(dns_header_t) + question_len;
    /* NAME: pointer to the QNAME in the question section (offset 12) */
    ans[0] = 0xC0;
    ans[1] = 0x0C;
    /* TYPE: A (1) */
    ans[2] = 0x00; ans[3] = 0x01;
    /* CLASS: IN (1) */
    ans[4] = 0x00; ans[5] = 0x01;
    /* TTL: 60 seconds */
    ans[6] = 0x00; ans[7] = 0x00; ans[8] = 0x00; ans[9] = 60;
    /* RDLENGTH: 4 (IPv4) */
    ans[10] = 0x00; ans[11] = 0x04;
    /* RDATA: AP IP address */
    uint8_t ip[] = AP_IP_BYTES;
    memcpy(&ans[12], ip, 4);

    return total;
}

static void dns_task(void *arg)
{
    struct sockaddr_in server_addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create DNS socket: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }

    if (bind(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "DNS socket bind failed: errno %d", errno);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "DNS captive portal server started on port %d", DNS_PORT);

    uint8_t rx_buf[DNS_BUF_SIZE];
    uint8_t tx_buf[DNS_BUF_SIZE];

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);

        int len = recvfrom(sock, rx_buf, sizeof(rx_buf), 0,
                           (struct sockaddr *)&client_addr, &addr_len);
        if (len < 0) {
            ESP_LOGW(TAG, "DNS recvfrom error: errno %d", errno);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        int resp_len = build_response(rx_buf, len, tx_buf, sizeof(tx_buf));
        if (resp_len > 0) {
            sendto(sock, tx_buf, resp_len, 0,
                   (struct sockaddr *)&client_addr, addr_len);
        }
    }

    close(sock);
    vTaskDelete(NULL);
}

esp_err_t dns_server_start(void)
{
    BaseType_t ret = xTaskCreatePinnedToCore(
        dns_task, "dns_server", 4096, NULL, 3, NULL, 0);

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create DNS server task");
        return ESP_FAIL;
    }

    return ESP_OK;
}
