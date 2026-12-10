/* Noise_NNpsk0_25519_ChaChaPoly_SHA512 (noiseprotocol.org, revision 34), just this one pattern:
 *   -> psk, e
 *   <- e, ee
 * host/noise_link.py is the same protocol in Python; tests/test_wifi_link.py checks the two against each other. */
#include "noise.h"

#include <string.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"

static const char PROTOCOL_NAME[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA512";

void noise_wipe(void *secret, size_t size) { crypto_wipe(secret, size); }

static void hmac(const uint8_t key[64], const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len, uint8_t out[64])
{
    crypto_sha512_hmac_ctx ctx;
    crypto_sha512_hmac_init(&ctx, key, 64);
    crypto_sha512_hmac_update(&ctx, a, a_len);
    if (b_len) crypto_sha512_hmac_update(&ctx, b, b_len);
    crypto_sha512_hmac_final(&ctx, out);
}

/* HKDF(chaining_key, ikm) with two or three outputs. */
static void hkdf(const uint8_t ck[64], const uint8_t *ikm, size_t ikm_len, uint8_t out1[64], uint8_t out2[64],
                 uint8_t *out3)
{
    uint8_t temp[64], one = 1, two = 2, three = 3;
    hmac(ck, ikm, ikm_len, NULL, 0, temp);
    hmac(temp, &one, 1, NULL, 0, out1);
    hmac(temp, out1, 64, &two, 1, out2);
    if (out3) hmac(temp, out2, 64, &three, 1, out3);
    crypto_wipe(temp, sizeof(temp));
}

static void mix_hash(noise_handshake_t *s, const uint8_t *data, size_t len)
{
    crypto_sha512_ctx ctx;
    crypto_sha512_init(&ctx);
    crypto_sha512_update(&ctx, s->h, 64);
    crypto_sha512_update(&ctx, data, len);
    crypto_sha512_final(&ctx, s->h);
}

static void mix_key(noise_handshake_t *s, const uint8_t *ikm, size_t len)
{
    uint8_t ck[64], k[64];
    hkdf(s->ck, ikm, len, ck, k, NULL);
    memcpy(s->ck, ck, 64);
    memcpy(s->k, k, NOISE_KEY_LEN);
    s->has_k = 1;
    s->n = 0;
    crypto_wipe(ck, sizeof(ck));
    crypto_wipe(k, sizeof(k));
}

static void mix_key_and_hash(noise_handshake_t *s, const uint8_t *ikm, size_t len)
{
    uint8_t ck[64], h[64], k[64];
    hkdf(s->ck, ikm, len, ck, h, k);
    memcpy(s->ck, ck, 64);
    mix_hash(s, h, 64);
    memcpy(s->k, k, NOISE_KEY_LEN);
    s->has_k = 1;
    s->n = 0;
    crypto_wipe(ck, sizeof(ck));
    crypto_wipe(h, sizeof(h));
    crypto_wipe(k, sizeof(k));
}

static void nonce_of(uint64_t n, uint8_t nonce[12])
{
    memset(nonce, 0, 4);
    for (int i = 0; i < 8; ++i) nonce[4 + i] = (uint8_t)(n >> (8 * i));
}

/* ChaCha20-Poly1305 as RFC 8439: a fresh Monocypher context per message (its first write is the RFC construction). */
static void seal(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t ad_len, const uint8_t *plain, size_t len,
                 uint8_t *out)
{
    crypto_aead_ctx ctx;
    uint8_t nonce[12];
    nonce_of(n, nonce);
    crypto_aead_init_ietf(&ctx, k, nonce);
    crypto_aead_write(&ctx, out, out + len, ad, ad_len, plain, len);
    crypto_wipe(&ctx, sizeof(ctx));
}

static int open_sealed(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t ad_len, const uint8_t *in, size_t len,
                       uint8_t *plain)
{
    if (len < NOISE_TAG_LEN) return -1;
    crypto_aead_ctx ctx;
    uint8_t nonce[12];
    nonce_of(n, nonce);
    crypto_aead_init_ietf(&ctx, k, nonce);
    const int result = crypto_aead_read(&ctx, plain, in + len - NOISE_TAG_LEN, ad, ad_len, in, len - NOISE_TAG_LEN);
    crypto_wipe(&ctx, sizeof(ctx));
    return result == 0 ? 0 : -1;
}

/* EncryptAndHash / DecryptAndHash of the empty handshake payload: only the tag. */
static void encrypt_empty(noise_handshake_t *s, uint8_t out[NOISE_TAG_LEN])
{
    seal(s->k, s->n++, s->h, 64, NULL, 0, out);
    mix_hash(s, out, NOISE_TAG_LEN);
}

static int decrypt_empty(noise_handshake_t *s, const uint8_t in[NOISE_TAG_LEN])
{
    if (open_sealed(s->k, s->n, s->h, 64, in, NOISE_TAG_LEN, NULL)) return -1;
    s->n++;
    mix_hash(s, in, NOISE_TAG_LEN);
    return 0;
}

static void initialize(noise_handshake_t *s, const uint8_t *prologue, size_t prologue_len)
{
    memset(s, 0, sizeof(*s));
    memcpy(s->h, PROTOCOL_NAME, sizeof(PROTOCOL_NAME) - 1); /* shorter than HASHLEN: padded with zeros */
    memcpy(s->ck, s->h, 64);
    mix_hash(s, prologue, prologue_len);
}

static int all_zero(const uint8_t *data, size_t len)
{
    uint8_t any = 0;
    for (size_t i = 0; i < len; ++i) any |= data[i];
    return any == 0;
}

/* ee: a low-order public key gives an all-zero secret; such a handshake is refused. */
static int mix_dh(noise_handshake_t *s)
{
    uint8_t shared[32];
    crypto_x25519(shared, s->e_secret, s->re);
    const int bad = all_zero(shared, sizeof(shared));
    mix_key(s, shared, sizeof(shared));
    crypto_wipe(shared, sizeof(shared));
    return bad ? -1 : 0;
}

static void split(noise_handshake_t *s, noise_cipher_t *first, noise_cipher_t *second)
{
    uint8_t k1[64], k2[64];
    hkdf(s->ck, NULL, 0, k1, k2, NULL);
    memcpy(first->k, k1, NOISE_KEY_LEN);
    memcpy(second->k, k2, NOISE_KEY_LEN);
    first->n = second->n = 0;
    crypto_wipe(k1, sizeof(k1));
    crypto_wipe(k2, sizeof(k2));
    crypto_wipe(s, sizeof(*s));
}

int noise_respond(const uint8_t psk[32], const uint8_t *prologue, size_t prologue_len, const uint8_t msg1[NOISE_MSG1_LEN],
                  const uint8_t e_secret[32], uint8_t out[NOISE_MSG2_LEN], noise_cipher_t *send, noise_cipher_t *recv)
{
    noise_handshake_t s;
    initialize(&s, prologue, prologue_len);
    /* -> psk, e */
    mix_key_and_hash(&s, psk, 32);
    memcpy(s.re, msg1, 32);
    mix_hash(&s, s.re, 32);
    mix_key(&s, s.re, 32);
    if (decrypt_empty(&s, msg1 + 32)) {
        crypto_wipe(&s, sizeof(s));
        return -1;
    }
    /* <- e, ee */
    memcpy(s.e_secret, e_secret, 32);
    crypto_x25519_public_key(s.e_public, s.e_secret);
    memcpy(out, s.e_public, 32);
    mix_hash(&s, s.e_public, 32);
    mix_key(&s, s.e_public, 32);
    if (mix_dh(&s)) {
        crypto_wipe(&s, sizeof(s));
        return -1;
    }
    encrypt_empty(&s, out + 32);
    split(&s, recv, send); /* the first cipher is the initiator's sending one */
    return 0;
}

void noise_initiate(noise_handshake_t *s, const uint8_t psk[32], const uint8_t *prologue, size_t prologue_len,
                    const uint8_t e_secret[32], uint8_t out[NOISE_MSG1_LEN])
{
    initialize(s, prologue, prologue_len);
    mix_key_and_hash(s, psk, 32);
    memcpy(s->e_secret, e_secret, 32);
    crypto_x25519_public_key(s->e_public, s->e_secret);
    memcpy(out, s->e_public, 32);
    mix_hash(s, s->e_public, 32);
    mix_key(s, s->e_public, 32);
    encrypt_empty(s, out + 32);
}

int noise_initiate_finish(noise_handshake_t *s, const uint8_t msg2[NOISE_MSG2_LEN], noise_cipher_t *send,
                          noise_cipher_t *recv)
{
    memcpy(s->re, msg2, 32);
    mix_hash(s, s->re, 32);
    mix_key(s, s->re, 32);
    if (mix_dh(s) || decrypt_empty(s, msg2 + 32)) {
        crypto_wipe(s, sizeof(*s));
        return -1;
    }
    split(s, send, recv);
    return 0;
}

void noise_encrypt(noise_cipher_t *cipher, const uint8_t *plain, size_t len, uint8_t *out)
{
    seal(cipher->k, cipher->n++, NULL, 0, plain, len, out);
}

int noise_decrypt(noise_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *plain)
{
    if (open_sealed(cipher->k, cipher->n, NULL, 0, in, len, plain)) return -1;
    cipher->n++;
    return 0;
}
