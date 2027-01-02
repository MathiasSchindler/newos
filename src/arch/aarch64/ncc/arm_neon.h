#ifndef NEWOS_NCC_ARM_NEON_H
#define NEWOS_NCC_ARM_NEON_H

/* The frontend recognizes the reserved 128-bit vector tags for AAPCS64.
   Narrowed byte masks use a single 64-bit carrier. */
typedef struct __ncc_u8x16 { unsigned char lanes[16]; } uint8x16_t;
typedef struct __ncc_u16x8 { unsigned short lanes[8]; } uint16x8_t;
typedef unsigned long long uint8x8_t;
typedef unsigned long long uint64x1_t;
typedef struct __ncc_u8x16x2 { uint8x16_t val[2]; } uint8x16x2_t;
typedef struct __ncc_u8x16x3 { uint8x16_t val[3]; } uint8x16x3_t;
typedef struct __ncc_u8x16x4 { uint8x16_t val[4]; } uint8x16x4_t;

#define vld1q_u8 __builtin_neon_ld1
#define vld1q_u8_x2 __builtin_neon_ld1x2
#define vld1q_u8_x4 __builtin_neon_ld1x4
#define vld3q_u8 __builtin_neon_ld3
#define vld4q_u8 __builtin_neon_ld4
#define vst1q_u8 __builtin_neon_st1
#define vst1q_u8_x2 __builtin_neon_st1x2
#define vst1q_u8_x4 __builtin_neon_st1x4
#define vst3q_u8 __builtin_neon_st3
#define vst4q_u8 __builtin_neon_st4
#define vdupq_n_u8 __builtin_neon_dup8
#define vdupq_n_u16 __builtin_neon_dup16
#define vceqq_u8 __builtin_neon_eq
#define vceqzq_u8 __builtin_neon_eqz
#define vcleq_u8 __builtin_neon_le
#define vorrq_u8 __builtin_neon_or
#define veorq_u8 __builtin_neon_xor
#define vandq_u8 __builtin_neon_and
#define vbicq_u8 __builtin_neon_bic
#define vmvnq_u8 __builtin_neon_not
#define vtstq_u8 __builtin_neon_test
#define vaddq_u8 __builtin_neon_add
#define vsubq_u8 __builtin_neon_sub
#define vshrq_n_u8 __builtin_neon_shr
#define vshlq_u8 __builtin_neon_shl
#define vsliq_n_u8 __builtin_neon_sli
#define vextq_u8 __builtin_neon_ext
#define vreinterpretq_s8_u8(x) x
#define vpadalq_u8 __builtin_neon_padal
#define vqtbl2q_u8 __builtin_neon_tbl2
#define vqtbl4q_u8 __builtin_neon_tbl4
#define vqtbx4q_u8 __builtin_neon_tbx4
#define vmaxvq_u8 __builtin_neon_max
#define vaddlvq_u16 __builtin_neon_sum
#define vgetq_lane_u8 __builtin_neon_lane
#define vshrn_n_u16 __builtin_neon_shrn
#define vreinterpretq_u16_u8(x) x
#define vreinterpret_u64_u8(x) x
#define vget_lane_u64 __builtin_neon_lane64

#endif
