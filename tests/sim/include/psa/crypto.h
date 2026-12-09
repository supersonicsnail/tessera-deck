/* SHA-256 only: what the OTA check needs. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int32_t psa_status_t;
typedef uint32_t psa_algorithm_t;
#define PSA_SUCCESS ((psa_status_t)0)
#define PSA_ERROR_BAD_STATE ((psa_status_t)-137)
#define PSA_ERROR_BUFFER_TOO_SMALL ((psa_status_t)-138)
#define PSA_ALG_SHA_256 ((psa_algorithm_t)0x02000009)
typedef struct { uint32_t state[8]; uint64_t bits; uint8_t block[64]; uint32_t used; int active; } psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT {{0}, 0, {0}, 0, 0}
#ifdef __cplusplus
extern "C" {
#endif
psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg);
psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *input, size_t length);
psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *hash, size_t size, size_t *length);
psa_status_t psa_hash_abort(psa_hash_operation_t *op);
#ifdef __cplusplus
}
#endif
