// End-to-end test of collectd_proto.c against collectd (tools/receivers/start.sh collectd):
// one packet for each security level to its listener (None 25826, Sign 25827, Encrypt 25828),
// host "e2e", plugin "e2e_<level>", type "temperature_c". Then tools/collectd_e2e.sh checks the
// whisper files of go-carbon. Also two packets that the listeners must refuse: a plain packet to
// the Sign listener and a signed packet with a wrong password.
// Usage: collectd_e2e <auth file> <host> <utc>
#include <arpa/inet.h>
#include <gcrypt.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "collectd_proto.h"

static int g_sha1(const uint8_t *in, size_t n, uint8_t out[20])
{
    gcry_md_hash_buffer(GCRY_MD_SHA1, out, in, n);
    return 0;
}

static int g_sha256(const uint8_t *in, size_t n, uint8_t out[32])
{
    gcry_md_hash_buffer(GCRY_MD_SHA256, out, in, n);
    return 0;
}

static int g_hmac(const uint8_t *key, size_t kn, const uint8_t *in, size_t n, uint8_t out[32])
{
    gcry_md_hd_t h;
    if (gcry_md_open(&h, GCRY_MD_SHA256, GCRY_MD_FLAG_HMAC) || gcry_md_setkey(h, key, kn)) {
        return -1;
    }
    gcry_md_write(h, in, n);
    memcpy(out, gcry_md_read(h, GCRY_MD_SHA256), 32);
    gcry_md_close(h);
    return 0;
}

static int g_aes(const uint8_t key[32], const uint8_t in[16], uint8_t out[16])
{
    gcry_cipher_hd_t h;
    if (gcry_cipher_open(&h, GCRY_CIPHER_AES256, GCRY_CIPHER_MODE_ECB, 0) || gcry_cipher_setkey(h, key, 32)) {
        return -1;
    }
    int r = gcry_cipher_encrypt(h, out, 16, in, 16) ? -1 : 0;
    gcry_cipher_close(h);
    return r;
}

static int g_random(uint8_t *out, size_t n)
{
    gcry_randomize(out, n, GCRY_STRONG_RANDOM);
    return 0;
}

static const cd_crypto_t k_crypto = {g_sha1, g_sha256, g_hmac, g_aes, g_random};

static int send_to(int port, const uint8_t *b, size_t n)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    ssize_t r = sendto(s, b, n, 0, (struct sockaddr *)&a, sizeof(a));
    close(s);
    return r == (ssize_t)n ? 0 : -1;
}

static int one(const char *host, uint64_t utc, const char *plugin, double v, cd_sec_t sec, const char *pw, int port)
{
    uint8_t pb[CD_PACKET_MAX], out[CD_PACKET_MAX];
    cd_payload_t p;
    if (cd_begin(&p, pb, cd_payload_max(sec, "hub"), host, utc, 60) || cd_add_gauge(&p, plugin, "temperature_c", v)) {
        return -1;
    }
    size_t n = cd_seal(&p, sec, "hub", pw, &k_crypto, out, sizeof(out));
    printf("%-14s level %d port %d: %zu bytes\n", plugin, sec, port, n);
    return n ? send_to(port, out, n) : -1;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <auth file> <host> <utc>\n", argv[0]);
        return 2;
    }
    gcry_check_version(NULL);
    char line[256], pw[200] = "";
    FILE *f = fopen(argv[1], "r");
    if (!f || !fgets(line, sizeof(line), f) || strncmp(line, "hub: ", 5) != 0) {
        fprintf(stderr, "no 'hub: <password>' line in %s\n", argv[1]);
        return 2;
    }
    fclose(f);
    strncpy(pw, line + 5, sizeof(pw) - 1);
    pw[strcspn(pw, "\r\n")] = '\0';
    uint64_t utc = strtoull(argv[3], NULL, 10);
    int r = 0;
    r |= one(argv[2], utc, "e2e_none", 21.25, CD_SEC_NONE, NULL, 25826);
    r |= one(argv[2], utc, "e2e_sign", 22.5, CD_SEC_SIGN, pw, 25827);
    r |= one(argv[2], utc, "e2e_encrypt", 23.75, CD_SEC_ENCRYPT, pw, 25828);
    // must be refused: plain to the Sign listener, wrong password, signed to the Encrypt listener
    r |= one(argv[2], utc, "e2e_bad_plain", 1, CD_SEC_NONE, NULL, 25827);
    r |= one(argv[2], utc, "e2e_bad_pw", 2, CD_SEC_SIGN, "wrong", 25827);
    r |= one(argv[2], utc, "e2e_bad_sign", 3, CD_SEC_SIGN, pw, 25828);
    memset(pw, 0, sizeof(pw));
    return r ? 1 : 0;
}
