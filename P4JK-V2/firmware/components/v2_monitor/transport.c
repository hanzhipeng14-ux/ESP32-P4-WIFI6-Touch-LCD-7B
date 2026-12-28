#include "transport.h"
#include "esp_random.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"
#include "nvs.h"
#include <string.h>

// One device identity per installation. Never embed a shared key in the firmware.
typedef struct {
    uint16_t der_len, key_len;
    unsigned char cert[768], key[256];
} identity_t;
static httpd_handle_t server;

static esp_err_t generate(identity_t *id)
{
    psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
    mbedtls_svc_key_id_t key = MBEDTLS_SVC_KEY_ID_INIT;
    psa_set_key_type(&attrs, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attrs, 256);
    psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attrs, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_status_t result = psa_generate_key(&attrs, &key);
    psa_reset_key_attributes(&attrs);
    if (result != PSA_SUCCESS) return ESP_FAIL;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    esp_err_t err = ESP_FAIL;
    unsigned char serial[16];
    esp_fill_random(serial, sizeof(serial));
    serial[0] = (serial[0] & 0x7f) | 1;
    if (mbedtls_pk_copy_from_psa(key, &pk)) goto done;
    int n = mbedtls_pk_write_key_der(&pk, id->key, sizeof(id->key));
    if (n <= 0) goto done;
    id->key_len = n;
    memmove(id->key, id->key + sizeof(id->key) - n, n);
    memset(id->key + n, 0, sizeof(id->key) - n);
    mbedtls_x509write_crt_set_subject_key(&crt, &pk);
    mbedtls_x509write_crt_set_issuer_key(&crt, &pk);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial)) ||
        mbedtls_x509write_crt_set_subject_name(&crt, "CN=P4JK-V2") ||
        mbedtls_x509write_crt_set_issuer_name(&crt, "CN=P4JK-V2") ||
        mbedtls_x509write_crt_set_validity(&crt, "20250101000000", "20500101000000")) goto done;
    n = mbedtls_x509write_crt_der(&crt, id->cert, sizeof(id->cert));
    if (n <= 0) goto done;
    id->der_len = n;
    memmove(id->cert, id->cert + sizeof(id->cert) - n, n);
    err = ESP_OK;
done:
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&pk);
    psa_destroy_key(key);
    return err;
}

static esp_err_t load(identity_t *id)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("v2_monitor", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    size_t len = sizeof(*id);
    err = nvs_get_blob(nvs, "identity", id, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = generate(id);
        if (err == ESP_OK) err = nvs_set_blob(nvs, "identity", id, sizeof(*id));
        if (err == ESP_OK) err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    if (err != ESP_OK) return err;
    if (len != sizeof(*id) || !id->der_len || id->der_len > sizeof(id->cert) ||
        !id->key_len || id->key_len > sizeof(id->key)) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

esp_err_t transport_start(esp_err_t (*handler)(httpd_req_t *), unsigned char fingerprint[32])
{
    if (psa_crypto_init() != PSA_SUCCESS) return ESP_FAIL;
    identity_t id = {0};
    esp_err_t err = load(&id);
    size_t written;
    if (err == ESP_OK && psa_hash_compute(PSA_ALG_SHA_256, id.cert, id.der_len,
                                         fingerprint, 32, &written) != PSA_SUCCESS) err = ESP_FAIL;
    if (err == ESP_OK) {
        httpd_ssl_config_t cfg = HTTPD_SSL_CONFIG_DEFAULT();
        cfg.servercert = id.cert;
        cfg.servercert_len = id.der_len;
        cfg.prvtkey_pem = id.key;
        cfg.prvtkey_len = id.key_len;
        cfg.port_secure = 8443;
        cfg.httpd.max_open_sockets = 2;
        cfg.httpd.recv_wait_timeout = 4;
        cfg.httpd.send_wait_timeout = 3;
        cfg.httpd.lru_purge_enable = true;
        err = httpd_ssl_start(&server, &cfg);
    }
    volatile unsigned char *p = id.key;
    for (size_t i = 0; i < sizeof(id.key); ++i) p[i] = 0;
    if (err != ESP_OK) return err;
    const httpd_uri_t ws = {.uri = "/v1/live", .method = HTTP_GET, .handler = handler, .is_websocket = true};
    err = httpd_register_uri_handler(server, &ws);
    if (err != ESP_OK) transport_stop();
    return err;
}

esp_err_t transport_stop(void)
{
    if (!server) return ESP_OK;
    esp_err_t err = httpd_ssl_stop(server);
    if (err == ESP_OK) server = NULL;
    return err;
}
