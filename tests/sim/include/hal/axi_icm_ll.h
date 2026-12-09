#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void axi_icm_ll_set_dw_gdma_qos_arbiter_prio(int port, int dir, uint32_t prio);  /* recorded in the trace */
#ifdef __cplusplus
}
#endif
