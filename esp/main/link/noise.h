#pragma once
/* Noise_NNpsk0_25519_ChaChaPoly_SHA512 for the Wi-Fi link (docs/WIFI.md), on Monocypher. Portable C: the firmware and
 * the virtual panel (tests/sim) build the same file. The panel is always the responder; the initiator half exists for
 * the native tests. Both handshake payloads are empty. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NOISE_KEY_LEN 32
#define NOISE_TAG_LEN 16
#define NOISE_MSG1_LEN (32 + NOISE_TAG_LEN) /* e, then the encrypted empty payload */
#define NOISE_MSG2_LEN (32 + NOISE_TAG_LEN)

typedef struct {
    uint8_t k[NOISE_KEY_LEN];
    uint64_t n;
} noise_cipher_t;

typedef struct {
    uint8_t h[64], ck[64];
    uint8_t k[NOISE_KEY_LEN];
    int has_k;
    uint64_t n;
    uint8_t e_secret[32], e_public[32], re[32];
} noise_handshake_t;

/* Responder: read message 1 with the device's key, write message 2 into out[NOISE_MSG2_LEN] (e_secret: 32 random
 * bytes), and split into the two transport ciphers. 0 on success, -1 when message 1 does not verify. */
int noise_respond(const uint8_t psk[32], const uint8_t *prologue, size_t prologue_len, const uint8_t msg1[NOISE_MSG1_LEN],
                  const uint8_t e_secret[32], uint8_t out[NOISE_MSG2_LEN], noise_cipher_t *send, noise_cipher_t *recv);

/* Initiator, in two steps (for the tests and tools). */
void noise_initiate(noise_handshake_t *state, const uint8_t psk[32], const uint8_t *prologue, size_t prologue_len,
                    const uint8_t e_secret[32], uint8_t out[NOISE_MSG1_LEN]);
int noise_initiate_finish(noise_handshake_t *state, const uint8_t msg2[NOISE_MSG2_LEN], noise_cipher_t *send,
                          noise_cipher_t *recv);

/* Transport messages: out gets len + NOISE_TAG_LEN bytes. Decrypt returns 0, or -1 when the message was forged or
 * replayed (the nonce only goes up), and then the session must end. */
void noise_encrypt(noise_cipher_t *cipher, const uint8_t *plain, size_t len, uint8_t *out);
int noise_decrypt(noise_cipher_t *cipher, const uint8_t *in, size_t len, uint8_t *plain);

void noise_wipe(void *secret, size_t size);

#ifdef __cplusplus
}
#endif
