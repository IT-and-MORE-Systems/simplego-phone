#pragma once
#include <string.h>
#include <stddef.h>
static inline void sodium_memzero(void *p, size_t n) { volatile unsigned char *v = p; while (n--) *v++ = 0; }
static inline int sodium_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n) ? -1 : 0; }
static inline int sodium_is_zero(const unsigned char *p, size_t n) { unsigned char d = 0; for (size_t i = 0; i < n; i++) d |= p[i]; return d == 0; }
#define SODIUM_IS_A_STUB 1
typedef struct { int x; } crypto_hash_sha256_state;
int crypto_hash_sha256_init(crypto_hash_sha256_state *s);
int crypto_hash_sha256_update(crypto_hash_sha256_state *s, const unsigned char *in, unsigned long long n);
int crypto_hash_sha256_final(crypto_hash_sha256_state *s, unsigned char *out);
int crypto_hash_sha3256(unsigned char *out, const unsigned char *in, unsigned long long n);
#define crypto_sign_SECRETKEYBYTES 64
#define crypto_sign_PUBLICKEYBYTES 32
#define crypto_box_PUBLICKEYBYTES 32
#define crypto_box_SECRETKEYBYTES 32
#define crypto_box_MACBYTES 16
