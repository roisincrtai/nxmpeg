#pragma once

#include <cstdint>

namespace nx::h264 {

extern const std::int8_t cabac_init_mn[4][460][2];
extern const std::uint8_t range_tab_lps[64][4];
extern const std::uint8_t trans_idx_lps[64];
extern const std::uint8_t sig_coeff_ctx_8x8_frame[63];
extern const std::uint8_t last_coeff_ctx_8x8[63];

extern const std::uint8_t coeff_token_len[4][68];
extern const std::uint8_t coeff_token_code[4][68];
extern const std::uint8_t chroma_dc_coeff_token_len[20];
extern const std::uint8_t chroma_dc_coeff_token_code[20];
extern const std::uint8_t total_zeros_len[15][16];
extern const std::uint8_t total_zeros_code[15][16];
extern const std::uint8_t chroma_dc_total_zeros_len[3][4];
extern const std::uint8_t chroma_dc_total_zeros_code[3][4];
extern const std::uint8_t run_before_len[7][16];
extern const std::uint8_t run_before_code[7][16];
extern const std::uint8_t me_intra_cbp[48];
extern const std::uint8_t me_inter_cbp[48];

extern const std::uint8_t default_scaling_4x4[2][16];
extern const std::uint8_t default_scaling_8x8[2][64];

extern const std::uint8_t deblock_alpha[52];
extern const std::uint8_t deblock_beta[52];
extern const std::uint8_t deblock_tc0[52][3];

extern const std::uint8_t zigzag_4x4[16];
extern const std::uint8_t zigzag_8x8[64];
extern const std::uint8_t norm_adjust_4x4[6][3];
extern const std::uint8_t norm_adjust_8x8[6][6];
extern const std::uint8_t chroma_qp_table[52];

}
