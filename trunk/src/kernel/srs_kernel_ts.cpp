//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_kernel_ts.hpp>

#include <fcntl.h>
#include <sstream>
using namespace std;

#include <cstring>
#include <openssl/aes.h>
#include <srs_core_autofree.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_codec.hpp>
#include <srs_kernel_error.hpp>
#include <srs_kernel_log.hpp>
#include <srs_kernel_stream.hpp>
#include <srs_kernel_utility.hpp>

#define HLS_AES_ENCRYPT_BLOCK_LENGTH SRS_TS_PACKET_SIZE * 4

#define TS_PMT_NUMBER 1
#define TS_PMT_PID 0x1001
#define TS_VIDEO_AVC_PID 0x100
#define TS_AUDIO_AAC_PID 0x101
#define TS_AUDIO_MP3_PID 0x102

// @see pycrc reflect at https://github.com/winlinvip/pycrc/blob/master/pycrc/algorithms.py#L107
uint64_t __crc32_reflect(uint64_t data, int width)
{
    uint64_t res = data & 0x01;

    for (int i = 0; i < (int)width - 1; i++) {
        data >>= 1;
        res = (res << 1) | (data & 0x01);
    }

    return res;
}

// @see pycrc gen_table at https://github.com/winlinvip/pycrc/blob/master/pycrc/algorithms.py#L178
void __crc32_make_table(uint32_t t[256], uint32_t poly, bool reflect_in)
{
    int width = 32;
    uint64_t msb_mask = (uint32_t)(0x01 << (width - 1));
    uint64_t mask = (uint32_t)(((msb_mask - 1) << 1) | 1);

    int tbl_idx_width = 8;
    int tbl_width = 0x01 << tbl_idx_width;

    for (int i = 0; i < (int)tbl_width; i++) {
        uint64_t reg = uint64_t(i);

        if (reflect_in) {
            reg = __crc32_reflect(reg, tbl_idx_width);
        }

        reg = reg << (width - tbl_idx_width);
        for (int j = 0; j < tbl_idx_width; j++) {
            if ((reg & msb_mask) != 0) {
                reg = (reg << 1) ^ poly;
            } else {
                reg = reg << 1;
            }
        }

        if (reflect_in) {
            reg = __crc32_reflect(reg, width);
        }

        t[i] = (uint32_t)(reg & mask);
    }
}

// @see pycrc table_driven at https://github.com/winlinvip/pycrc/blob/master/pycrc/algorithms.py#L207
uint32_t __crc32_table_driven(const uint32_t *t, const void *buf, int size, uint32_t previous, bool reflect_in, uint32_t xor_in, bool reflect_out, uint32_t xor_out)
{
    int width = 32;
    uint64_t msb_mask = (uint32_t)(0x01 << (width - 1));
    uint64_t mask = (uint32_t)(((msb_mask - 1) << 1) | 1);

    int tbl_idx_width = 8;

    uint8_t *p = (uint8_t *)buf;
    uint64_t reg = 0;

    if (!reflect_in) {
        reg = xor_in;

        for (int i = 0; i < (int)size; i++) {
            uint8_t tblidx = (uint8_t)((reg >> (width - tbl_idx_width)) ^ p[i]);
            reg = t[tblidx] ^ (reg << tbl_idx_width);
        }
    } else {
        reg = previous ^ __crc32_reflect(xor_in, width);

        for (int i = 0; i < (int)size; i++) {
            uint8_t tblidx = (uint8_t)(reg ^ p[i]);
            reg = t[tblidx] ^ (reg >> tbl_idx_width);
        }

        reg = __crc32_reflect(reg, width);
    }

    if (reflect_out) {
        reg = __crc32_reflect(reg, width);
    }

    reg ^= xor_out;
    return (uint32_t)(reg & mask);
}

// Precomputed slicing-by-8 CRC-32/MPEG-2 tables (poly 0x04C11DB7, MSB-first).
// Row 0 is the standard 8-bit remainder of (i << 24) mod 0x04C11DB7; row k (k=1..7) advances
// row k-1 by one zero byte: T[k][i] = T[0][T[k-1][i] >> 24] ^ (T[k-1][i] << 8).
static const uint32_t __crc32_MPEG_table[8][256] = {
    {
        0x00000000u, 0x04c11db7u, 0x09823b6eu, 0x0d4326d9u, 0x130476dcu, 0x17c56b6bu, 0x1a864db2u, 0x1e475005u,
        0x2608edb8u, 0x22c9f00fu, 0x2f8ad6d6u, 0x2b4bcb61u, 0x350c9b64u, 0x31cd86d3u, 0x3c8ea00au, 0x384fbdbdu,
        0x4c11db70u, 0x48d0c6c7u, 0x4593e01eu, 0x4152fda9u, 0x5f15adacu, 0x5bd4b01bu, 0x569796c2u, 0x52568b75u,
        0x6a1936c8u, 0x6ed82b7fu, 0x639b0da6u, 0x675a1011u, 0x791d4014u, 0x7ddc5da3u, 0x709f7b7au, 0x745e66cdu,
        0x9823b6e0u, 0x9ce2ab57u, 0x91a18d8eu, 0x95609039u, 0x8b27c03cu, 0x8fe6dd8bu, 0x82a5fb52u, 0x8664e6e5u,
        0xbe2b5b58u, 0xbaea46efu, 0xb7a96036u, 0xb3687d81u, 0xad2f2d84u, 0xa9ee3033u, 0xa4ad16eau, 0xa06c0b5du,
        0xd4326d90u, 0xd0f37027u, 0xddb056feu, 0xd9714b49u, 0xc7361b4cu, 0xc3f706fbu, 0xceb42022u, 0xca753d95u,
        0xf23a8028u, 0xf6fb9d9fu, 0xfbb8bb46u, 0xff79a6f1u, 0xe13ef6f4u, 0xe5ffeb43u, 0xe8bccd9au, 0xec7dd02du,
        0x34867077u, 0x30476dc0u, 0x3d044b19u, 0x39c556aeu, 0x278206abu, 0x23431b1cu, 0x2e003dc5u, 0x2ac12072u,
        0x128e9dcfu, 0x164f8078u, 0x1b0ca6a1u, 0x1fcdbb16u, 0x018aeb13u, 0x054bf6a4u, 0x0808d07du, 0x0cc9cdcau,
        0x7897ab07u, 0x7c56b6b0u, 0x71159069u, 0x75d48ddeu, 0x6b93dddbu, 0x6f52c06cu, 0x6211e6b5u, 0x66d0fb02u,
        0x5e9f46bfu, 0x5a5e5b08u, 0x571d7dd1u, 0x53dc6066u, 0x4d9b3063u, 0x495a2dd4u, 0x44190b0du, 0x40d816bau,
        0xaca5c697u, 0xa864db20u, 0xa527fdf9u, 0xa1e6e04eu, 0xbfa1b04bu, 0xbb60adfcu, 0xb6238b25u, 0xb2e29692u,
        0x8aad2b2fu, 0x8e6c3698u, 0x832f1041u, 0x87ee0df6u, 0x99a95df3u, 0x9d684044u, 0x902b669du, 0x94ea7b2au,
        0xe0b41de7u, 0xe4750050u, 0xe9362689u, 0xedf73b3eu, 0xf3b06b3bu, 0xf771768cu, 0xfa325055u, 0xfef34de2u,
        0xc6bcf05fu, 0xc27dede8u, 0xcf3ecb31u, 0xcbffd686u, 0xd5b88683u, 0xd1799b34u, 0xdc3abdedu, 0xd8fba05au,
        0x690ce0eeu, 0x6dcdfd59u, 0x608edb80u, 0x644fc637u, 0x7a089632u, 0x7ec98b85u, 0x738aad5cu, 0x774bb0ebu,
        0x4f040d56u, 0x4bc510e1u, 0x46863638u, 0x42472b8fu, 0x5c007b8au, 0x58c1663du, 0x558240e4u, 0x51435d53u,
        0x251d3b9eu, 0x21dc2629u, 0x2c9f00f0u, 0x285e1d47u, 0x36194d42u, 0x32d850f5u, 0x3f9b762cu, 0x3b5a6b9bu,
        0x0315d626u, 0x07d4cb91u, 0x0a97ed48u, 0x0e56f0ffu, 0x1011a0fau, 0x14d0bd4du, 0x19939b94u, 0x1d528623u,
        0xf12f560eu, 0xf5ee4bb9u, 0xf8ad6d60u, 0xfc6c70d7u, 0xe22b20d2u, 0xe6ea3d65u, 0xeba91bbcu, 0xef68060bu,
        0xd727bbb6u, 0xd3e6a601u, 0xdea580d8u, 0xda649d6fu, 0xc423cd6au, 0xc0e2d0ddu, 0xcda1f604u, 0xc960ebb3u,
        0xbd3e8d7eu, 0xb9ff90c9u, 0xb4bcb610u, 0xb07daba7u, 0xae3afba2u, 0xaafbe615u, 0xa7b8c0ccu, 0xa379dd7bu,
        0x9b3660c6u, 0x9ff77d71u, 0x92b45ba8u, 0x9675461fu, 0x8832161au, 0x8cf30badu, 0x81b02d74u, 0x857130c3u,
        0x5d8a9099u, 0x594b8d2eu, 0x5408abf7u, 0x50c9b640u, 0x4e8ee645u, 0x4a4ffbf2u, 0x470cdd2bu, 0x43cdc09cu,
        0x7b827d21u, 0x7f436096u, 0x7200464fu, 0x76c15bf8u, 0x68860bfdu, 0x6c47164au, 0x61043093u, 0x65c52d24u,
        0x119b4be9u, 0x155a565eu, 0x18197087u, 0x1cd86d30u, 0x029f3d35u, 0x065e2082u, 0x0b1d065bu, 0x0fdc1becu,
        0x3793a651u, 0x3352bbe6u, 0x3e119d3fu, 0x3ad08088u, 0x2497d08du, 0x2056cd3au, 0x2d15ebe3u, 0x29d4f654u,
        0xc5a92679u, 0xc1683bceu, 0xcc2b1d17u, 0xc8ea00a0u, 0xd6ad50a5u, 0xd26c4d12u, 0xdf2f6bcbu, 0xdbee767cu,
        0xe3a1cbc1u, 0xe760d676u, 0xea23f0afu, 0xeee2ed18u, 0xf0a5bd1du, 0xf464a0aau, 0xf9278673u, 0xfde69bc4u,
        0x89b8fd09u, 0x8d79e0beu, 0x803ac667u, 0x84fbdbd0u, 0x9abc8bd5u, 0x9e7d9662u, 0x933eb0bbu, 0x97ffad0cu,
        0xafb010b1u, 0xab710d06u, 0xa6322bdfu, 0xa2f33668u, 0xbcb4666du, 0xb8757bdau, 0xb5365d03u, 0xb1f740b4u
    },
    {
        0x00000000u, 0xd219c1dcu, 0xa0f29e0fu, 0x72eb5fd3u, 0x452421a9u, 0x973de075u, 0xe5d6bfa6u, 0x37cf7e7au,
        0x8a484352u, 0x5851828eu, 0x2abadd5du, 0xf8a31c81u, 0xcf6c62fbu, 0x1d75a327u, 0x6f9efcf4u, 0xbd873d28u,
        0x10519b13u, 0xc2485acfu, 0xb0a3051cu, 0x62bac4c0u, 0x5575babau, 0x876c7b66u, 0xf58724b5u, 0x279ee569u,
        0x9a19d841u, 0x4800199du, 0x3aeb464eu, 0xe8f28792u, 0xdf3df9e8u, 0x0d243834u, 0x7fcf67e7u, 0xadd6a63bu,
        0x20a33626u, 0xf2baf7fau, 0x8051a829u, 0x524869f5u, 0x6587178fu, 0xb79ed653u, 0xc5758980u, 0x176c485cu,
        0xaaeb7574u, 0x78f2b4a8u, 0x0a19eb7bu, 0xd8002aa7u, 0xefcf54ddu, 0x3dd69501u, 0x4f3dcad2u, 0x9d240b0eu,
        0x30f2ad35u, 0xe2eb6ce9u, 0x9000333au, 0x4219f2e6u, 0x75d68c9cu, 0xa7cf4d40u, 0xd5241293u, 0x073dd34fu,
        0xbabaee67u, 0x68a32fbbu, 0x1a487068u, 0xc851b1b4u, 0xff9ecfceu, 0x2d870e12u, 0x5f6c51c1u, 0x8d75901du,
        0x41466c4cu, 0x935fad90u, 0xe1b4f243u, 0x33ad339fu, 0x04624de5u, 0xd67b8c39u, 0xa490d3eau, 0x76891236u,
        0xcb0e2f1eu, 0x1917eec2u, 0x6bfcb111u, 0xb9e570cdu, 0x8e2a0eb7u, 0x5c33cf6bu, 0x2ed890b8u, 0xfcc15164u,
        0x5117f75fu, 0x830e3683u, 0xf1e56950u, 0x23fca88cu, 0x1433d6f6u, 0xc62a172au, 0xb4c148f9u, 0x66d88925u,
        0xdb5fb40du, 0x094675d1u, 0x7bad2a02u, 0xa9b4ebdeu, 0x9e7b95a4u, 0x4c625478u, 0x3e890babu, 0xec90ca77u,
        0x61e55a6au, 0xb3fc9bb6u, 0xc117c465u, 0x130e05b9u, 0x24c17bc3u, 0xf6d8ba1fu, 0x8433e5ccu, 0x562a2410u,
        0xebad1938u, 0x39b4d8e4u, 0x4b5f8737u, 0x994646ebu, 0xae893891u, 0x7c90f94du, 0x0e7ba69eu, 0xdc626742u,
        0x71b4c179u, 0xa3ad00a5u, 0xd1465f76u, 0x035f9eaau, 0x3490e0d0u, 0xe689210cu, 0x94627edfu, 0x467bbf03u,
        0xfbfc822bu, 0x29e543f7u, 0x5b0e1c24u, 0x8917ddf8u, 0xbed8a382u, 0x6cc1625eu, 0x1e2a3d8du, 0xcc33fc51u,
        0x828cd898u, 0x50951944u, 0x227e4697u, 0xf067874bu, 0xc7a8f931u, 0x15b138edu, 0x675a673eu, 0xb543a6e2u,
        0x08c49bcau, 0xdadd5a16u, 0xa83605c5u, 0x7a2fc419u, 0x4de0ba63u, 0x9ff97bbfu, 0xed12246cu, 0x3f0be5b0u,
        0x92dd438bu, 0x40c48257u, 0x322fdd84u, 0xe0361c58u, 0xd7f96222u, 0x05e0a3feu, 0x770bfc2du, 0xa5123df1u,
        0x189500d9u, 0xca8cc105u, 0xb8679ed6u, 0x6a7e5f0au, 0x5db12170u, 0x8fa8e0acu, 0xfd43bf7fu, 0x2f5a7ea3u,
        0xa22feebeu, 0x70362f62u, 0x02dd70b1u, 0xd0c4b16du, 0xe70bcf17u, 0x35120ecbu, 0x47f95118u, 0x95e090c4u,
        0x2867adecu, 0xfa7e6c30u, 0x889533e3u, 0x5a8cf23fu, 0x6d438c45u, 0xbf5a4d99u, 0xcdb1124au, 0x1fa8d396u,
        0xb27e75adu, 0x6067b471u, 0x128ceba2u, 0xc0952a7eu, 0xf75a5404u, 0x254395d8u, 0x57a8ca0bu, 0x85b10bd7u,
        0x383636ffu, 0xea2ff723u, 0x98c4a8f0u, 0x4add692cu, 0x7d121756u, 0xaf0bd68au, 0xdde08959u, 0x0ff94885u,
        0xc3cab4d4u, 0x11d37508u, 0x63382adbu, 0xb121eb07u, 0x86ee957du, 0x54f754a1u, 0x261c0b72u, 0xf405caaeu,
        0x4982f786u, 0x9b9b365au, 0xe9706989u, 0x3b69a855u, 0x0ca6d62fu, 0xdebf17f3u, 0xac544820u, 0x7e4d89fcu,
        0xd39b2fc7u, 0x0182ee1bu, 0x7369b1c8u, 0xa1707014u, 0x96bf0e6eu, 0x44a6cfb2u, 0x364d9061u, 0xe45451bdu,
        0x59d36c95u, 0x8bcaad49u, 0xf921f29au, 0x2b383346u, 0x1cf74d3cu, 0xceee8ce0u, 0xbc05d333u, 0x6e1c12efu,
        0xe36982f2u, 0x3170432eu, 0x439b1cfdu, 0x9182dd21u, 0xa64da35bu, 0x74546287u, 0x06bf3d54u, 0xd4a6fc88u,
        0x6921c1a0u, 0xbb38007cu, 0xc9d35fafu, 0x1bca9e73u, 0x2c05e009u, 0xfe1c21d5u, 0x8cf77e06u, 0x5eeebfdau,
        0xf33819e1u, 0x2121d83du, 0x53ca87eeu, 0x81d34632u, 0xb61c3848u, 0x6405f994u, 0x16eea647u, 0xc4f7679bu,
        0x79705ab3u, 0xab699b6fu, 0xd982c4bcu, 0x0b9b0560u, 0x3c547b1au, 0xee4dbac6u, 0x9ca6e515u, 0x4ebf24c9u
    },
    {
        0x00000000u, 0x01d8ac87u, 0x03b1590eu, 0x0269f589u, 0x0762b21cu, 0x06ba1e9bu, 0x04d3eb12u, 0x050b4795u,
        0x0ec56438u, 0x0f1dc8bfu, 0x0d743d36u, 0x0cac91b1u, 0x09a7d624u, 0x087f7aa3u, 0x0a168f2au, 0x0bce23adu,
        0x1d8ac870u, 0x1c5264f7u, 0x1e3b917eu, 0x1fe33df9u, 0x1ae87a6cu, 0x1b30d6ebu, 0x19592362u, 0x18818fe5u,
        0x134fac48u, 0x129700cfu, 0x10fef546u, 0x112659c1u, 0x142d1e54u, 0x15f5b2d3u, 0x179c475au, 0x1644ebddu,
        0x3b1590e0u, 0x3acd3c67u, 0x38a4c9eeu, 0x397c6569u, 0x3c7722fcu, 0x3daf8e7bu, 0x3fc67bf2u, 0x3e1ed775u,
        0x35d0f4d8u, 0x3408585fu, 0x3661add6u, 0x37b90151u, 0x32b246c4u, 0x336aea43u, 0x31031fcau, 0x30dbb34du,
        0x269f5890u, 0x2747f417u, 0x252e019eu, 0x24f6ad19u, 0x21fdea8cu, 0x2025460bu, 0x224cb382u, 0x23941f05u,
        0x285a3ca8u, 0x2982902fu, 0x2beb65a6u, 0x2a33c921u, 0x2f388eb4u, 0x2ee02233u, 0x2c89d7bau, 0x2d517b3du,
        0x762b21c0u, 0x77f38d47u, 0x759a78ceu, 0x7442d449u, 0x714993dcu, 0x70913f5bu, 0x72f8cad2u, 0x73206655u,
        0x78ee45f8u, 0x7936e97fu, 0x7b5f1cf6u, 0x7a87b071u, 0x7f8cf7e4u, 0x7e545b63u, 0x7c3daeeau, 0x7de5026du,
        0x6ba1e9b0u, 0x6a794537u, 0x6810b0beu, 0x69c81c39u, 0x6cc35bacu, 0x6d1bf72bu, 0x6f7202a2u, 0x6eaaae25u,
        0x65648d88u, 0x64bc210fu, 0x66d5d486u, 0x670d7801u, 0x62063f94u, 0x63de9313u, 0x61b7669au, 0x606fca1du,
        0x4d3eb120u, 0x4ce61da7u, 0x4e8fe82eu, 0x4f5744a9u, 0x4a5c033cu, 0x4b84afbbu, 0x49ed5a32u, 0x4835f6b5u,
        0x43fbd518u, 0x4223799fu, 0x404a8c16u, 0x41922091u, 0x44996704u, 0x4541cb83u, 0x47283e0au, 0x46f0928du,
        0x50b47950u, 0x516cd5d7u, 0x5305205eu, 0x52dd8cd9u, 0x57d6cb4cu, 0x560e67cbu, 0x54679242u, 0x55bf3ec5u,
        0x5e711d68u, 0x5fa9b1efu, 0x5dc04466u, 0x5c18e8e1u, 0x5913af74u, 0x58cb03f3u, 0x5aa2f67au, 0x5b7a5afdu,
        0xec564380u, 0xed8eef07u, 0xefe71a8eu, 0xee3fb609u, 0xeb34f19cu, 0xeaec5d1bu, 0xe885a892u, 0xe95d0415u,
        0xe29327b8u, 0xe34b8b3fu, 0xe1227eb6u, 0xe0fad231u, 0xe5f195a4u, 0xe4293923u, 0xe640ccaau, 0xe798602du,
        0xf1dc8bf0u, 0xf0042777u, 0xf26dd2feu, 0xf3b57e79u, 0xf6be39ecu, 0xf766956bu, 0xf50f60e2u, 0xf4d7cc65u,
        0xff19efc8u, 0xfec1434fu, 0xfca8b6c6u, 0xfd701a41u, 0xf87b5dd4u, 0xf9a3f153u, 0xfbca04dau, 0xfa12a85du,
        0xd743d360u, 0xd69b7fe7u, 0xd4f28a6eu, 0xd52a26e9u, 0xd021617cu, 0xd1f9cdfbu, 0xd3903872u, 0xd24894f5u,
        0xd986b758u, 0xd85e1bdfu, 0xda37ee56u, 0xdbef42d1u, 0xdee40544u, 0xdf3ca9c3u, 0xdd555c4au, 0xdc8df0cdu,
        0xcac91b10u, 0xcb11b797u, 0xc978421eu, 0xc8a0ee99u, 0xcdaba90cu, 0xcc73058bu, 0xce1af002u, 0xcfc25c85u,
        0xc40c7f28u, 0xc5d4d3afu, 0xc7bd2626u, 0xc6658aa1u, 0xc36ecd34u, 0xc2b661b3u, 0xc0df943au, 0xc10738bdu,
        0x9a7d6240u, 0x9ba5cec7u, 0x99cc3b4eu, 0x981497c9u, 0x9d1fd05cu, 0x9cc77cdbu, 0x9eae8952u, 0x9f7625d5u,
        0x94b80678u, 0x9560aaffu, 0x97095f76u, 0x96d1f3f1u, 0x93dab464u, 0x920218e3u, 0x906bed6au, 0x91b341edu,
        0x87f7aa30u, 0x862f06b7u, 0x8446f33eu, 0x859e5fb9u, 0x8095182cu, 0x814db4abu, 0x83244122u, 0x82fceda5u,
        0x8932ce08u, 0x88ea628fu, 0x8a839706u, 0x8b5b3b81u, 0x8e507c14u, 0x8f88d093u, 0x8de1251au, 0x8c39899du,
        0xa168f2a0u, 0xa0b05e27u, 0xa2d9abaeu, 0xa3010729u, 0xa60a40bcu, 0xa7d2ec3bu, 0xa5bb19b2u, 0xa463b535u,
        0xafad9698u, 0xae753a1fu, 0xac1ccf96u, 0xadc46311u, 0xa8cf2484u, 0xa9178803u, 0xab7e7d8au, 0xaaa6d10du,
        0xbce23ad0u, 0xbd3a9657u, 0xbf5363deu, 0xbe8bcf59u, 0xbb8088ccu, 0xba58244bu, 0xb831d1c2u, 0xb9e97d45u,
        0xb2275ee8u, 0xb3fff26fu, 0xb19607e6u, 0xb04eab61u, 0xb545ecf4u, 0xb49d4073u, 0xb6f4b5fau, 0xb72c197du
    },
    {
        0x00000000u, 0xdc6d9ab7u, 0xbc1a28d9u, 0x6077b26eu, 0x7cf54c05u, 0xa098d6b2u, 0xc0ef64dcu, 0x1c82fe6bu,
        0xf9ea980au, 0x258702bdu, 0x45f0b0d3u, 0x999d2a64u, 0x851fd40fu, 0x59724eb8u, 0x3905fcd6u, 0xe5686661u,
        0xf7142da3u, 0x2b79b714u, 0x4b0e057au, 0x97639fcdu, 0x8be161a6u, 0x578cfb11u, 0x37fb497fu, 0xeb96d3c8u,
        0x0efeb5a9u, 0xd2932f1eu, 0xb2e49d70u, 0x6e8907c7u, 0x720bf9acu, 0xae66631bu, 0xce11d175u, 0x127c4bc2u,
        0xeae946f1u, 0x3684dc46u, 0x56f36e28u, 0x8a9ef49fu, 0x961c0af4u, 0x4a719043u, 0x2a06222du, 0xf66bb89au,
        0x1303defbu, 0xcf6e444cu, 0xaf19f622u, 0x73746c95u, 0x6ff692feu, 0xb39b0849u, 0xd3ecba27u, 0x0f812090u,
        0x1dfd6b52u, 0xc190f1e5u, 0xa1e7438bu, 0x7d8ad93cu, 0x61082757u, 0xbd65bde0u, 0xdd120f8eu, 0x017f9539u,
        0xe417f358u, 0x387a69efu, 0x580ddb81u, 0x84604136u, 0x98e2bf5du, 0x448f25eau, 0x24f89784u, 0xf8950d33u,
        0xd1139055u, 0x0d7e0ae2u, 0x6d09b88cu, 0xb164223bu, 0xade6dc50u, 0x718b46e7u, 0x11fcf489u, 0xcd916e3eu,
        0x28f9085fu, 0xf49492e8u, 0x94e32086u, 0x488eba31u, 0x540c445au, 0x8861deedu, 0xe8166c83u, 0x347bf634u,
        0x2607bdf6u, 0xfa6a2741u, 0x9a1d952fu, 0x46700f98u, 0x5af2f1f3u, 0x869f6b44u, 0xe6e8d92au, 0x3a85439du,
        0xdfed25fcu, 0x0380bf4bu, 0x63f70d25u, 0xbf9a9792u, 0xa31869f9u, 0x7f75f34eu, 0x1f024120u, 0xc36fdb97u,
        0x3bfad6a4u, 0xe7974c13u, 0x87e0fe7du, 0x5b8d64cau, 0x470f9aa1u, 0x9b620016u, 0xfb15b278u, 0x277828cfu,
        0xc2104eaeu, 0x1e7dd419u, 0x7e0a6677u, 0xa267fcc0u, 0xbee502abu, 0x6288981cu, 0x02ff2a72u, 0xde92b0c5u,
        0xcceefb07u, 0x108361b0u, 0x70f4d3deu, 0xac994969u, 0xb01bb702u, 0x6c762db5u, 0x0c019fdbu, 0xd06c056cu,
        0x3504630du, 0xe969f9bau, 0x891e4bd4u, 0x5573d163u, 0x49f12f08u, 0x959cb5bfu, 0xf5eb07d1u, 0x29869d66u,
        0xa6e63d1du, 0x7a8ba7aau, 0x1afc15c4u, 0xc6918f73u, 0xda137118u, 0x067eebafu, 0x660959c1u, 0xba64c376u,
        0x5f0ca517u, 0x83613fa0u, 0xe3168dceu, 0x3f7b1779u, 0x23f9e912u, 0xff9473a5u, 0x9fe3c1cbu, 0x438e5b7cu,
        0x51f210beu, 0x8d9f8a09u, 0xede83867u, 0x3185a2d0u, 0x2d075cbbu, 0xf16ac60cu, 0x911d7462u, 0x4d70eed5u,
        0xa81888b4u, 0x74751203u, 0x1402a06du, 0xc86f3adau, 0xd4edc4b1u, 0x08805e06u, 0x68f7ec68u, 0xb49a76dfu,
        0x4c0f7becu, 0x9062e15bu, 0xf0155335u, 0x2c78c982u, 0x30fa37e9u, 0xec97ad5eu, 0x8ce01f30u, 0x508d8587u,
        0xb5e5e3e6u, 0x69887951u, 0x09ffcb3fu, 0xd5925188u, 0xc910afe3u, 0x157d3554u, 0x750a873au, 0xa9671d8du,
        0xbb1b564fu, 0x6776ccf8u, 0x07017e96u, 0xdb6ce421u, 0xc7ee1a4au, 0x1b8380fdu, 0x7bf43293u, 0xa799a824u,
        0x42f1ce45u, 0x9e9c54f2u, 0xfeebe69cu, 0x22867c2bu, 0x3e048240u, 0xe26918f7u, 0x821eaa99u, 0x5e73302eu,
        0x77f5ad48u, 0xab9837ffu, 0xcbef8591u, 0x17821f26u, 0x0b00e14du, 0xd76d7bfau, 0xb71ac994u, 0x6b775323u,
        0x8e1f3542u, 0x5272aff5u, 0x32051d9bu, 0xee68872cu, 0xf2ea7947u, 0x2e87e3f0u, 0x4ef0519eu, 0x929dcb29u,
        0x80e180ebu, 0x5c8c1a5cu, 0x3cfba832u, 0xe0963285u, 0xfc14cceeu, 0x20795659u, 0x400ee437u, 0x9c637e80u,
        0x790b18e1u, 0xa5668256u, 0xc5113038u, 0x197caa8fu, 0x05fe54e4u, 0xd993ce53u, 0xb9e47c3du, 0x6589e68au,
        0x9d1cebb9u, 0x4171710eu, 0x2106c360u, 0xfd6b59d7u, 0xe1e9a7bcu, 0x3d843d0bu, 0x5df38f65u, 0x819e15d2u,
        0x64f673b3u, 0xb89be904u, 0xd8ec5b6au, 0x0481c1ddu, 0x18033fb6u, 0xc46ea501u, 0xa419176fu, 0x78748dd8u,
        0x6a08c61au, 0xb6655cadu, 0xd612eec3u, 0x0a7f7474u, 0x16fd8a1fu, 0xca9010a8u, 0xaae7a2c6u, 0x768a3871u,
        0x93e25e10u, 0x4f8fc4a7u, 0x2ff876c9u, 0xf395ec7eu, 0xef171215u, 0x337a88a2u, 0x530d3accu, 0x8f60a07bu
    },
    {
        0x00000000u, 0x490d678du, 0x921acf1au, 0xdb17a897u, 0x20f48383u, 0x69f9e40eu, 0xb2ee4c99u, 0xfbe32b14u,
        0x41e90706u, 0x08e4608bu, 0xd3f3c81cu, 0x9afeaf91u, 0x611d8485u, 0x2810e308u, 0xf3074b9fu, 0xba0a2c12u,
        0x83d20e0cu, 0xcadf6981u, 0x11c8c116u, 0x58c5a69bu, 0xa3268d8fu, 0xea2bea02u, 0x313c4295u, 0x78312518u,
        0xc23b090au, 0x8b366e87u, 0x5021c610u, 0x192ca19du, 0xe2cf8a89u, 0xabc2ed04u, 0x70d54593u, 0x39d8221eu,
        0x036501afu, 0x4a686622u, 0x917fceb5u, 0xd872a938u, 0x2391822cu, 0x6a9ce5a1u, 0xb18b4d36u, 0xf8862abbu,
        0x428c06a9u, 0x0b816124u, 0xd096c9b3u, 0x999bae3eu, 0x6278852au, 0x2b75e2a7u, 0xf0624a30u, 0xb96f2dbdu,
        0x80b70fa3u, 0xc9ba682eu, 0x12adc0b9u, 0x5ba0a734u, 0xa0438c20u, 0xe94eebadu, 0x3259433au, 0x7b5424b7u,
        0xc15e08a5u, 0x88536f28u, 0x5344c7bfu, 0x1a49a032u, 0xe1aa8b26u, 0xa8a7ecabu, 0x73b0443cu, 0x3abd23b1u,
        0x06ca035eu, 0x4fc764d3u, 0x94d0cc44u, 0xddddabc9u, 0x263e80ddu, 0x6f33e750u, 0xb4244fc7u, 0xfd29284au,
        0x47230458u, 0x0e2e63d5u, 0xd539cb42u, 0x9c34accfu, 0x67d787dbu, 0x2edae056u, 0xf5cd48c1u, 0xbcc02f4cu,
        0x85180d52u, 0xcc156adfu, 0x1702c248u, 0x5e0fa5c5u, 0xa5ec8ed1u, 0xece1e95cu, 0x37f641cbu, 0x7efb2646u,
        0xc4f10a54u, 0x8dfc6dd9u, 0x56ebc54eu, 0x1fe6a2c3u, 0xe40589d7u, 0xad08ee5au, 0x761f46cdu, 0x3f122140u,
        0x05af02f1u, 0x4ca2657cu, 0x97b5cdebu, 0xdeb8aa66u, 0x255b8172u, 0x6c56e6ffu, 0xb7414e68u, 0xfe4c29e5u,
        0x444605f7u, 0x0d4b627au, 0xd65ccaedu, 0x9f51ad60u, 0x64b28674u, 0x2dbfe1f9u, 0xf6a8496eu, 0xbfa52ee3u,
        0x867d0cfdu, 0xcf706b70u, 0x1467c3e7u, 0x5d6aa46au, 0xa6898f7eu, 0xef84e8f3u, 0x34934064u, 0x7d9e27e9u,
        0xc7940bfbu, 0x8e996c76u, 0x558ec4e1u, 0x1c83a36cu, 0xe7608878u, 0xae6deff5u, 0x757a4762u, 0x3c7720efu,
        0x0d9406bcu, 0x44996131u, 0x9f8ec9a6u, 0xd683ae2bu, 0x2d60853fu, 0x646de2b2u, 0xbf7a4a25u, 0xf6772da8u,
        0x4c7d01bau, 0x05706637u, 0xde67cea0u, 0x976aa92du, 0x6c898239u, 0x2584e5b4u, 0xfe934d23u, 0xb79e2aaeu,
        0x8e4608b0u, 0xc74b6f3du, 0x1c5cc7aau, 0x5551a027u, 0xaeb28b33u, 0xe7bfecbeu, 0x3ca84429u, 0x75a523a4u,
        0xcfaf0fb6u, 0x86a2683bu, 0x5db5c0acu, 0x14b8a721u, 0xef5b8c35u, 0xa656ebb8u, 0x7d41432fu, 0x344c24a2u,
        0x0ef10713u, 0x47fc609eu, 0x9cebc809u, 0xd5e6af84u, 0x2e058490u, 0x6708e31du, 0xbc1f4b8au, 0xf5122c07u,
        0x4f180015u, 0x06156798u, 0xdd02cf0fu, 0x940fa882u, 0x6fec8396u, 0x26e1e41bu, 0xfdf64c8cu, 0xb4fb2b01u,
        0x8d23091fu, 0xc42e6e92u, 0x1f39c605u, 0x5634a188u, 0xadd78a9cu, 0xe4daed11u, 0x3fcd4586u, 0x76c0220bu,
        0xccca0e19u, 0x85c76994u, 0x5ed0c103u, 0x17dda68eu, 0xec3e8d9au, 0xa533ea17u, 0x7e244280u, 0x3729250du,
        0x0b5e05e2u, 0x4253626fu, 0x9944caf8u, 0xd049ad75u, 0x2baa8661u, 0x62a7e1ecu, 0xb9b0497bu, 0xf0bd2ef6u,
        0x4ab702e4u, 0x03ba6569u, 0xd8adcdfeu, 0x91a0aa73u, 0x6a438167u, 0x234ee6eau, 0xf8594e7du, 0xb15429f0u,
        0x888c0beeu, 0xc1816c63u, 0x1a96c4f4u, 0x539ba379u, 0xa878886du, 0xe175efe0u, 0x3a624777u, 0x736f20fau,
        0xc9650ce8u, 0x80686b65u, 0x5b7fc3f2u, 0x1272a47fu, 0xe9918f6bu, 0xa09ce8e6u, 0x7b8b4071u, 0x328627fcu,
        0x083b044du, 0x413663c0u, 0x9a21cb57u, 0xd32cacdau, 0x28cf87ceu, 0x61c2e043u, 0xbad548d4u, 0xf3d82f59u,
        0x49d2034bu, 0x00df64c6u, 0xdbc8cc51u, 0x92c5abdcu, 0x692680c8u, 0x202be745u, 0xfb3c4fd2u, 0xb231285fu,
        0x8be90a41u, 0xc2e46dccu, 0x19f3c55bu, 0x50fea2d6u, 0xab1d89c2u, 0xe210ee4fu, 0x390746d8u, 0x700a2155u,
        0xca000d47u, 0x830d6acau, 0x581ac25du, 0x1117a5d0u, 0xeaf48ec4u, 0xa3f9e949u, 0x78ee41deu, 0x31e32653u
    },
    {
        0x00000000u, 0x1b280d78u, 0x36501af0u, 0x2d781788u, 0x6ca035e0u, 0x77883898u, 0x5af02f10u, 0x41d82268u,
        0xd9406bc0u, 0xc26866b8u, 0xef107130u, 0xf4387c48u, 0xb5e05e20u, 0xaec85358u, 0x83b044d0u, 0x989849a8u,
        0xb641ca37u, 0xad69c74fu, 0x8011d0c7u, 0x9b39ddbfu, 0xdae1ffd7u, 0xc1c9f2afu, 0xecb1e527u, 0xf799e85fu,
        0x6f01a1f7u, 0x7429ac8fu, 0x5951bb07u, 0x4279b67fu, 0x03a19417u, 0x1889996fu, 0x35f18ee7u, 0x2ed9839fu,
        0x684289d9u, 0x736a84a1u, 0x5e129329u, 0x453a9e51u, 0x04e2bc39u, 0x1fcab141u, 0x32b2a6c9u, 0x299aabb1u,
        0xb102e219u, 0xaa2aef61u, 0x8752f8e9u, 0x9c7af591u, 0xdda2d7f9u, 0xc68ada81u, 0xebf2cd09u, 0xf0dac071u,
        0xde0343eeu, 0xc52b4e96u, 0xe853591eu, 0xf37b5466u, 0xb2a3760eu, 0xa98b7b76u, 0x84f36cfeu, 0x9fdb6186u,
        0x0743282eu, 0x1c6b2556u, 0x311332deu, 0x2a3b3fa6u, 0x6be31dceu, 0x70cb10b6u, 0x5db3073eu, 0x469b0a46u,
        0xd08513b2u, 0xcbad1ecau, 0xe6d50942u, 0xfdfd043au, 0xbc252652u, 0xa70d2b2au, 0x8a753ca2u, 0x915d31dau,
        0x09c57872u, 0x12ed750au, 0x3f956282u, 0x24bd6ffau, 0x65654d92u, 0x7e4d40eau, 0x53355762u, 0x481d5a1au,
        0x66c4d985u, 0x7decd4fdu, 0x5094c375u, 0x4bbcce0du, 0x0a64ec65u, 0x114ce11du, 0x3c34f695u, 0x271cfbedu,
        0xbf84b245u, 0xa4acbf3du, 0x89d4a8b5u, 0x92fca5cdu, 0xd32487a5u, 0xc80c8addu, 0xe5749d55u, 0xfe5c902du,
        0xb8c79a6bu, 0xa3ef9713u, 0x8e97809bu, 0x95bf8de3u, 0xd467af8bu, 0xcf4fa2f3u, 0xe237b57bu, 0xf91fb803u,
        0x6187f1abu, 0x7aaffcd3u, 0x57d7eb5bu, 0x4cffe623u, 0x0d27c44bu, 0x160fc933u, 0x3b77debbu, 0x205fd3c3u,
        0x0e86505cu, 0x15ae5d24u, 0x38d64aacu, 0x23fe47d4u, 0x622665bcu, 0x790e68c4u, 0x54767f4cu, 0x4f5e7234u,
        0xd7c63b9cu, 0xccee36e4u, 0xe196216cu, 0xfabe2c14u, 0xbb660e7cu, 0xa04e0304u, 0x8d36148cu, 0x961e19f4u,
        0xa5cb3ad3u, 0xbee337abu, 0x939b2023u, 0x88b32d5bu, 0xc96b0f33u, 0xd243024bu, 0xff3b15c3u, 0xe41318bbu,
        0x7c8b5113u, 0x67a35c6bu, 0x4adb4be3u, 0x51f3469bu, 0x102b64f3u, 0x0b03698bu, 0x267b7e03u, 0x3d53737bu,
        0x138af0e4u, 0x08a2fd9cu, 0x25daea14u, 0x3ef2e76cu, 0x7f2ac504u, 0x6402c87cu, 0x497adff4u, 0x5252d28cu,
        0xcaca9b24u, 0xd1e2965cu, 0xfc9a81d4u, 0xe7b28cacu, 0xa66aaec4u, 0xbd42a3bcu, 0x903ab434u, 0x8b12b94cu,
        0xcd89b30au, 0xd6a1be72u, 0xfbd9a9fau, 0xe0f1a482u, 0xa12986eau, 0xba018b92u, 0x97799c1au, 0x8c519162u,
        0x14c9d8cau, 0x0fe1d5b2u, 0x2299c23au, 0x39b1cf42u, 0x7869ed2au, 0x6341e052u, 0x4e39f7dau, 0x5511faa2u,
        0x7bc8793du, 0x60e07445u, 0x4d9863cdu, 0x56b06eb5u, 0x17684cddu, 0x0c4041a5u, 0x2138562du, 0x3a105b55u,
        0xa28812fdu, 0xb9a01f85u, 0x94d8080du, 0x8ff00575u, 0xce28271du, 0xd5002a65u, 0xf8783dedu, 0xe3503095u,
        0x754e2961u, 0x6e662419u, 0x431e3391u, 0x58363ee9u, 0x19ee1c81u, 0x02c611f9u, 0x2fbe0671u, 0x34960b09u,
        0xac0e42a1u, 0xb7264fd9u, 0x9a5e5851u, 0x81765529u, 0xc0ae7741u, 0xdb867a39u, 0xf6fe6db1u, 0xedd660c9u,
        0xc30fe356u, 0xd827ee2eu, 0xf55ff9a6u, 0xee77f4deu, 0xafafd6b6u, 0xb487dbceu, 0x99ffcc46u, 0x82d7c13eu,
        0x1a4f8896u, 0x016785eeu, 0x2c1f9266u, 0x37379f1eu, 0x76efbd76u, 0x6dc7b00eu, 0x40bfa786u, 0x5b97aafeu,
        0x1d0ca0b8u, 0x0624adc0u, 0x2b5cba48u, 0x3074b730u, 0x71ac9558u, 0x6a849820u, 0x47fc8fa8u, 0x5cd482d0u,
        0xc44ccb78u, 0xdf64c600u, 0xf21cd188u, 0xe934dcf0u, 0xa8ecfe98u, 0xb3c4f3e0u, 0x9ebce468u, 0x8594e910u,
        0xab4d6a8fu, 0xb06567f7u, 0x9d1d707fu, 0x86357d07u, 0xc7ed5f6fu, 0xdcc55217u, 0xf1bd459fu, 0xea9548e7u,
        0x720d014fu, 0x69250c37u, 0x445d1bbfu, 0x5f7516c7u, 0x1ead34afu, 0x058539d7u, 0x28fd2e5fu, 0x33d52327u
    },
    {
        0x00000000u, 0x4f576811u, 0x9eaed022u, 0xd1f9b833u, 0x399cbdf3u, 0x76cbd5e2u, 0xa7326dd1u, 0xe86505c0u,
        0x73397be6u, 0x3c6e13f7u, 0xed97abc4u, 0xa2c0c3d5u, 0x4aa5c615u, 0x05f2ae04u, 0xd40b1637u, 0x9b5c7e26u,
        0xe672f7ccu, 0xa9259fddu, 0x78dc27eeu, 0x378b4fffu, 0xdfee4a3fu, 0x90b9222eu, 0x41409a1du, 0x0e17f20cu,
        0x954b8c2au, 0xda1ce43bu, 0x0be55c08u, 0x44b23419u, 0xacd731d9u, 0xe38059c8u, 0x3279e1fbu, 0x7d2e89eau,
        0xc824f22fu, 0x87739a3eu, 0x568a220du, 0x19dd4a1cu, 0xf1b84fdcu, 0xbeef27cdu, 0x6f169ffeu, 0x2041f7efu,
        0xbb1d89c9u, 0xf44ae1d8u, 0x25b359ebu, 0x6ae431fau, 0x8281343au, 0xcdd65c2bu, 0x1c2fe418u, 0x53788c09u,
        0x2e5605e3u, 0x61016df2u, 0xb0f8d5c1u, 0xffafbdd0u, 0x17cab810u, 0x589dd001u, 0x89646832u, 0xc6330023u,
        0x5d6f7e05u, 0x12381614u, 0xc3c1ae27u, 0x8c96c636u, 0x64f3c3f6u, 0x2ba4abe7u, 0xfa5d13d4u, 0xb50a7bc5u,
        0x9488f9e9u, 0xdbdf91f8u, 0x0a2629cbu, 0x457141dau, 0xad14441au, 0xe2432c0bu, 0x33ba9438u, 0x7cedfc29u,
        0xe7b1820fu, 0xa8e6ea1eu, 0x791f522du, 0x36483a3cu, 0xde2d3ffcu, 0x917a57edu, 0x4083efdeu, 0x0fd487cfu,
        0x72fa0e25u, 0x3dad6634u, 0xec54de07u, 0xa303b616u, 0x4b66b3d6u, 0x0431dbc7u, 0xd5c863f4u, 0x9a9f0be5u,
        0x01c375c3u, 0x4e941dd2u, 0x9f6da5e1u, 0xd03acdf0u, 0x385fc830u, 0x7708a021u, 0xa6f11812u, 0xe9a67003u,
        0x5cac0bc6u, 0x13fb63d7u, 0xc202dbe4u, 0x8d55b3f5u, 0x6530b635u, 0x2a67de24u, 0xfb9e6617u, 0xb4c90e06u,
        0x2f957020u, 0x60c21831u, 0xb13ba002u, 0xfe6cc813u, 0x1609cdd3u, 0x595ea5c2u, 0x88a71df1u, 0xc7f075e0u,
        0xbadefc0au, 0xf589941bu, 0x24702c28u, 0x6b274439u, 0x834241f9u, 0xcc1529e8u, 0x1dec91dbu, 0x52bbf9cau,
        0xc9e787ecu, 0x86b0effdu, 0x574957ceu, 0x181e3fdfu, 0xf07b3a1fu, 0xbf2c520eu, 0x6ed5ea3du, 0x2182822cu,
        0x2dd0ee65u, 0x62878674u, 0xb37e3e47u, 0xfc295656u, 0x144c5396u, 0x5b1b3b87u, 0x8ae283b4u, 0xc5b5eba5u,
        0x5ee99583u, 0x11befd92u, 0xc04745a1u, 0x8f102db0u, 0x67752870u, 0x28224061u, 0xf9dbf852u, 0xb68c9043u,
        0xcba219a9u, 0x84f571b8u, 0x550cc98bu, 0x1a5ba19au, 0xf23ea45au, 0xbd69cc4bu, 0x6c907478u, 0x23c71c69u,
        0xb89b624fu, 0xf7cc0a5eu, 0x2635b26du, 0x6962da7cu, 0x8107dfbcu, 0xce50b7adu, 0x1fa90f9eu, 0x50fe678fu,
        0xe5f41c4au, 0xaaa3745bu, 0x7b5acc68u, 0x340da479u, 0xdc68a1b9u, 0x933fc9a8u, 0x42c6719bu, 0x0d91198au,
        0x96cd67acu, 0xd99a0fbdu, 0x0863b78eu, 0x4734df9fu, 0xaf51da5fu, 0xe006b24eu, 0x31ff0a7du, 0x7ea8626cu,
        0x0386eb86u, 0x4cd18397u, 0x9d283ba4u, 0xd27f53b5u, 0x3a1a5675u, 0x754d3e64u, 0xa4b48657u, 0xebe3ee46u,
        0x70bf9060u, 0x3fe8f871u, 0xee114042u, 0xa1462853u, 0x49232d93u, 0x06744582u, 0xd78dfdb1u, 0x98da95a0u,
        0xb958178cu, 0xf60f7f9du, 0x27f6c7aeu, 0x68a1afbfu, 0x80c4aa7fu, 0xcf93c26eu, 0x1e6a7a5du, 0x513d124cu,
        0xca616c6au, 0x8536047bu, 0x54cfbc48u, 0x1b98d459u, 0xf3fdd199u, 0xbcaab988u, 0x6d5301bbu, 0x220469aau,
        0x5f2ae040u, 0x107d8851u, 0xc1843062u, 0x8ed35873u, 0x66b65db3u, 0x29e135a2u, 0xf8188d91u, 0xb74fe580u,
        0x2c139ba6u, 0x6344f3b7u, 0xb2bd4b84u, 0xfdea2395u, 0x158f2655u, 0x5ad84e44u, 0x8b21f677u, 0xc4769e66u,
        0x717ce5a3u, 0x3e2b8db2u, 0xefd23581u, 0xa0855d90u, 0x48e05850u, 0x07b73041u, 0xd64e8872u, 0x9919e063u,
        0x02459e45u, 0x4d12f654u, 0x9ceb4e67u, 0xd3bc2676u, 0x3bd923b6u, 0x748e4ba7u, 0xa577f394u, 0xea209b85u,
        0x970e126fu, 0xd8597a7eu, 0x09a0c24du, 0x46f7aa5cu, 0xae92af9cu, 0xe1c5c78du, 0x303c7fbeu, 0x7f6b17afu,
        0xe4376989u, 0xab600198u, 0x7a99b9abu, 0x35ced1bau, 0xddabd47au, 0x92fcbc6bu, 0x43050458u, 0x0c526c49u
    },
    {
        0x00000000u, 0x5ba1dccau, 0xb743b994u, 0xece2655eu, 0x6a466e9fu, 0x31e7b255u, 0xdd05d70bu, 0x86a40bc1u,
        0xd48cdd3eu, 0x8f2d01f4u, 0x63cf64aau, 0x386eb860u, 0xbecab3a1u, 0xe56b6f6bu, 0x09890a35u, 0x5228d6ffu,
        0xadd8a7cbu, 0xf6797b01u, 0x1a9b1e5fu, 0x413ac295u, 0xc79ec954u, 0x9c3f159eu, 0x70dd70c0u, 0x2b7cac0au,
        0x79547af5u, 0x22f5a63fu, 0xce17c361u, 0x95b61fabu, 0x1312146au, 0x48b3c8a0u, 0xa451adfeu, 0xfff07134u,
        0x5f705221u, 0x04d18eebu, 0xe833ebb5u, 0xb392377fu, 0x35363cbeu, 0x6e97e074u, 0x8275852au, 0xd9d459e0u,
        0x8bfc8f1fu, 0xd05d53d5u, 0x3cbf368bu, 0x671eea41u, 0xe1bae180u, 0xba1b3d4au, 0x56f95814u, 0x0d5884deu,
        0xf2a8f5eau, 0xa9092920u, 0x45eb4c7eu, 0x1e4a90b4u, 0x98ee9b75u, 0xc34f47bfu, 0x2fad22e1u, 0x740cfe2bu,
        0x262428d4u, 0x7d85f41eu, 0x91679140u, 0xcac64d8au, 0x4c62464bu, 0x17c39a81u, 0xfb21ffdfu, 0xa0802315u,
        0xbee0a442u, 0xe5417888u, 0x09a31dd6u, 0x5202c11cu, 0xd4a6caddu, 0x8f071617u, 0x63e57349u, 0x3844af83u,
        0x6a6c797cu, 0x31cda5b6u, 0xdd2fc0e8u, 0x868e1c22u, 0x002a17e3u, 0x5b8bcb29u, 0xb769ae77u, 0xecc872bdu,
        0x13380389u, 0x4899df43u, 0xa47bba1du, 0xffda66d7u, 0x797e6d16u, 0x22dfb1dcu, 0xce3dd482u, 0x959c0848u,
        0xc7b4deb7u, 0x9c15027du, 0x70f76723u, 0x2b56bbe9u, 0xadf2b028u, 0xf6536ce2u, 0x1ab109bcu, 0x4110d576u,
        0xe190f663u, 0xba312aa9u, 0x56d34ff7u, 0x0d72933du, 0x8bd698fcu, 0xd0774436u, 0x3c952168u, 0x6734fda2u,
        0x351c2b5du, 0x6ebdf797u, 0x825f92c9u, 0xd9fe4e03u, 0x5f5a45c2u, 0x04fb9908u, 0xe819fc56u, 0xb3b8209cu,
        0x4c4851a8u, 0x17e98d62u, 0xfb0be83cu, 0xa0aa34f6u, 0x260e3f37u, 0x7dafe3fdu, 0x914d86a3u, 0xcaec5a69u,
        0x98c48c96u, 0xc365505cu, 0x2f873502u, 0x7426e9c8u, 0xf282e209u, 0xa9233ec3u, 0x45c15b9du, 0x1e608757u,
        0x79005533u, 0x22a189f9u, 0xce43eca7u, 0x95e2306du, 0x13463bacu, 0x48e7e766u, 0xa4058238u, 0xffa45ef2u,
        0xad8c880du, 0xf62d54c7u, 0x1acf3199u, 0x416eed53u, 0xc7cae692u, 0x9c6b3a58u, 0x70895f06u, 0x2b2883ccu,
        0xd4d8f2f8u, 0x8f792e32u, 0x639b4b6cu, 0x383a97a6u, 0xbe9e9c67u, 0xe53f40adu, 0x09dd25f3u, 0x527cf939u,
        0x00542fc6u, 0x5bf5f30cu, 0xb7179652u, 0xecb64a98u, 0x6a124159u, 0x31b39d93u, 0xdd51f8cdu, 0x86f02407u,
        0x26700712u, 0x7dd1dbd8u, 0x9133be86u, 0xca92624cu, 0x4c36698du, 0x1797b547u, 0xfb75d019u, 0xa0d40cd3u,
        0xf2fcda2cu, 0xa95d06e6u, 0x45bf63b8u, 0x1e1ebf72u, 0x98bab4b3u, 0xc31b6879u, 0x2ff90d27u, 0x7458d1edu,
        0x8ba8a0d9u, 0xd0097c13u, 0x3ceb194du, 0x674ac587u, 0xe1eece46u, 0xba4f128cu, 0x56ad77d2u, 0x0d0cab18u,
        0x5f247de7u, 0x0485a12du, 0xe867c473u, 0xb3c618b9u, 0x35621378u, 0x6ec3cfb2u, 0x8221aaecu, 0xd9807626u,
        0xc7e0f171u, 0x9c412dbbu, 0x70a348e5u, 0x2b02942fu, 0xada69feeu, 0xf6074324u, 0x1ae5267au, 0x4144fab0u,
        0x136c2c4fu, 0x48cdf085u, 0xa42f95dbu, 0xff8e4911u, 0x792a42d0u, 0x228b9e1au, 0xce69fb44u, 0x95c8278eu,
        0x6a3856bau, 0x31998a70u, 0xdd7bef2eu, 0x86da33e4u, 0x007e3825u, 0x5bdfe4efu, 0xb73d81b1u, 0xec9c5d7bu,
        0xbeb48b84u, 0xe515574eu, 0x09f73210u, 0x5256eedau, 0xd4f2e51bu, 0x8f5339d1u, 0x63b15c8fu, 0x38108045u,
        0x9890a350u, 0xc3317f9au, 0x2fd31ac4u, 0x7472c60eu, 0xf2d6cdcfu, 0xa9771105u, 0x4595745bu, 0x1e34a891u,
        0x4c1c7e6eu, 0x17bda2a4u, 0xfb5fc7fau, 0xa0fe1b30u, 0x265a10f1u, 0x7dfbcc3bu, 0x9119a965u, 0xcab875afu,
        0x3548049bu, 0x6ee9d851u, 0x820bbd0fu, 0xd9aa61c5u, 0x5f0e6a04u, 0x04afb6ceu, 0xe84dd390u, 0xb3ec0f5au,
        0xe1c4d9a5u, 0xba65056fu, 0x56876031u, 0x0d26bcfbu, 0x8b82b73au, 0xd0236bf0u, 0x3cc10eaeu, 0x6760d264u
    }
};

// @see pycrc https://github.com/winlinvip/pycrc/blob/master/pycrc/models.py#L238
//      crc32('123456789') = 0x0376e6e7
uint32_t srs_crc32_mpegts(const void *buf, int size)
{
    if (size <= 0) {
        return 0xffffffffu;
    }

    const uint8_t *p = (const uint8_t *)buf;
    uint32_t crc = 0xffffffffu;
    int i = 0;

    for (; size - i >= 8; i += 8) {
        crc ^= ((uint32_t)p[i] << 24) | ((uint32_t)p[i + 1] << 16) |
               ((uint32_t)p[i + 2] << 8) | (uint32_t)p[i + 3];
        crc = __crc32_MPEG_table[7][(crc >> 24) & 0xffu] ^
              __crc32_MPEG_table[6][(crc >> 16) & 0xffu] ^
              __crc32_MPEG_table[5][(crc >> 8) & 0xffu] ^
              __crc32_MPEG_table[4][crc & 0xffu] ^
              __crc32_MPEG_table[3][p[i + 4]] ^
              __crc32_MPEG_table[2][p[i + 5]] ^
              __crc32_MPEG_table[1][p[i + 6]] ^
              __crc32_MPEG_table[0][p[i + 7]];
    }

    for (; i < size; i++) {
        crc = __crc32_MPEG_table[0][((crc >> 24) ^ p[i]) & 0xffu] ^ (crc << 8);
    }

    return crc;
}

string srs_ts_stream2string(SrsTsStream stream)
{
    switch (stream) {
    case SrsTsStreamReserved:
        return "Reserved";
    case SrsTsStreamAudioMp3:
        return "MP3";
    case SrsTsStreamAudioAAC:
        return "AAC";
    case SrsTsStreamAudioAC3:
        return "AC3";
    case SrsTsStreamAudioDTS:
        return "AudioDTS";
    case SrsTsStreamVideoH264:
        return "H.264";
    case SrsTsStreamVideoHEVC:
        return "H.265";
    case SrsTsStreamVideoMpeg4:
        return "MP4";
    case SrsTsStreamAudioMpeg4:
        return "MP4A";
    default:
        return "Other";
    }
}

SrsTsChannel::SrsTsChannel()
{
    pid_ = 0;
    apply_ = SrsTsPidApplyReserved;
    stream_ = SrsTsStreamReserved;
    msg_ = NULL;
    continuity_counter_ = 0;
    context_ = NULL;
}

SrsTsChannel::~SrsTsChannel()
{
    srs_freep(msg_);
}

SrsTsMessage::SrsTsMessage(SrsTsChannel *c, SrsTsPacket *p)
{
    channel_ = c;
    packet_ = p;
    ps_helper_ = NULL;

    dts_ = pts_ = 0;
    sid_ = (SrsTsPESStreamId)0x00;
    continuity_counter_ = 0;
    PES_packet_length_ = 0;
    payload_ = new SrsSimpleStream();
    is_discontinuity_ = false;

    start_pts_ = 0;
    write_pcr_ = false;
}

SrsTsMessage::~SrsTsMessage()
{
    srs_freep(payload_);
}

srs_error_t SrsTsMessage::dump(SrsBuffer *stream, int *pnb_bytes)
{
    srs_error_t err = srs_success;

    if (stream->empty()) {
        return err;
    }

    int nb_bytes = stream->size() - stream->pos();
    if (PES_packet_length_ > 0) {
        nb_bytes = srs_min(nb_bytes, PES_packet_length_ - payload_->length());
    }

    if (nb_bytes > 0) {
        if (!stream->require(nb_bytes)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: dump PSE bytes failed, requires=%dB", nb_bytes);
        }

        payload_->append(stream->data() + stream->pos(), nb_bytes);
        stream->skip(nb_bytes);
    }

    if (pnb_bytes)
        *pnb_bytes = nb_bytes;

    return err;
}

bool SrsTsMessage::completed(int8_t payload_unit_start_indicator)
{
    if (PES_packet_length_ == 0) {
        return payload_unit_start_indicator;
    }
    return payload_->length() >= PES_packet_length_;
}

bool SrsTsMessage::fresh()
{
    // Note that both must be 0. For PS stream, the payload might be empty but PES_packet_length is not, see
    // PsPacketDecodePrivateStream of KernelPSTest. For TS stream, both should be 0 in the same time.
    return PES_packet_length_ == 0 && payload_->length() == 0;
}

bool SrsTsMessage::is_audio()
{
    return ((sid_ >> 5) & 0x07) == SrsTsPESStreamIdAudioChecker;
}

bool SrsTsMessage::is_video()
{
    return ((sid_ >> 4) & 0x0f) == SrsTsPESStreamIdVideoChecker;
}

int SrsTsMessage::stream_number()
{
    if (is_audio()) {
        return sid_ & 0x1f;
    } else if (is_video()) {
        return sid_ & 0x0f;
    }
    return -1;
}

SrsTsMessage *SrsTsMessage::detach()
{
    // The packet is freed after each decode, but the channel lives with the context.
    SrsTsMessage *cp = new SrsTsMessage(channel_, NULL);
    cp->ps_helper_ = ps_helper_;
    cp->start_pts_ = start_pts_;
    cp->write_pcr_ = write_pcr_;
    cp->is_discontinuity_ = is_discontinuity_;
    cp->dts_ = dts_;
    cp->pts_ = pts_;
    cp->sid_ = sid_;
    cp->PES_packet_length_ = PES_packet_length_;
    cp->continuity_counter_ = continuity_counter_;

    srs_freep(cp->payload_);
    cp->payload_ = payload_;
    payload_ = NULL;

    return cp;
}

ISrsTsHandler::ISrsTsHandler()
{
}

ISrsTsHandler::~ISrsTsHandler()
{
}

ISrsTsContext::ISrsTsContext()
{
}

ISrsTsContext::~ISrsTsContext()
{
}

SrsTsContext::SrsTsContext()
{
    ready_ = false;
    pure_audio_ = false;
    sync_byte_ = 0x47;
    vcodec_ = SrsVideoCodecIdReserved;
    acodec_ = SrsAudioCodecIdReserved1;
    pmt_version_ = 0;
}

SrsTsContext::~SrsTsContext()
{
    std::map<int, SrsTsChannel *>::iterator it;
    for (it = pids_.begin(); it != pids_.end(); ++it) {
        SrsTsChannel *channel = it->second;
        srs_freep(channel);
    }
    pids_.clear();
}

bool SrsTsContext::is_pure_audio()
{
    return pure_audio_;
}

void SrsTsContext::on_pmt_parsed()
{
    pure_audio_ = true;

    std::map<int, SrsTsChannel *>::iterator it;
    for (it = pids_.begin(); it != pids_.end(); ++it) {
        SrsTsChannel *channel = it->second;
        if (channel->apply_ == SrsTsPidApplyVideo) {
            pure_audio_ = false;
        }
    }
}

void SrsTsContext::reset()
{
    ready_ = false;
    vcodec_ = SrsVideoCodecIdReserved;
    acodec_ = SrsAudioCodecIdReserved1;
    pmt_version_ = 0;
}

SrsTsChannel *SrsTsContext::get(int pid)
{
    if (pids_.find(pid) == pids_.end()) {
        return NULL;
    }
    return pids_[pid];
}

void SrsTsContext::set(int pid, SrsTsPidApply apply_pid, SrsTsStream stream)
{
    SrsTsChannel *channel = NULL;

    if (pids_.find(pid) == pids_.end()) {
        channel = new SrsTsChannel();
        channel->context_ = this;
        pids_[pid] = channel;
    } else {
        channel = pids_[pid];
    }

    channel->pid_ = pid;
    channel->apply_ = apply_pid;
    channel->stream_ = stream;
}

srs_error_t SrsTsContext::decode(SrsBuffer *stream, ISrsTsHandler *handler)
{
    srs_error_t err = srs_success;

    while (!stream->empty()) {
        SrsUniquePtr<SrsTsPacket> packet(new SrsTsPacket(this));

        SrsTsMessage *msg_raw = NULL;
        if ((err = packet->decode(stream, &msg_raw)) != srs_success) {
            return srs_error_wrap(err, "ts: ts packet decode");
        }

        if (!msg_raw) {
            continue;
        }

        SrsUniquePtr<SrsTsMessage> msg(msg_raw);

        if ((err = handler->on_ts_message(msg.get())) != srs_success) {
            return srs_error_wrap(err, "ts: handle ts message");
        }
    }

    return err;
}

srs_error_t SrsTsContext::encode(ISrsStreamWriter *writer, SrsTsMessage *msg, SrsVideoCodecId vc, SrsAudioCodecId ac)
{
    srs_error_t err = srs_success;

    SrsTsStream vs, as;
    int16_t video_pid = 0, audio_pid = 0;
    switch (vc) {
    case SrsVideoCodecIdAVC:
        vs = SrsTsStreamVideoH264;
        video_pid = TS_VIDEO_AVC_PID;
        break;
    case SrsVideoCodecIdHEVC:
        vs = SrsTsStreamVideoHEVC;
        video_pid = TS_VIDEO_AVC_PID;
        break;
    case SrsVideoCodecIdDisabled:
        vs = SrsTsStreamReserved;
        break;
    case SrsVideoCodecIdReserved:
    case SrsVideoCodecIdReserved1:
    case SrsVideoCodecIdReserved2:
    case SrsVideoCodecIdSorensonH263:
    case SrsVideoCodecIdScreenVideo:
    case SrsVideoCodecIdOn2VP6:
    case SrsVideoCodecIdOn2VP6WithAlphaChannel:
    case SrsVideoCodecIdScreenVideoVersion2:
    case SrsVideoCodecIdAV1:
    case SrsVideoCodecIdVP9:
        vs = SrsTsStreamReserved;
        break;
    }
    switch (ac) {
    case SrsAudioCodecIdAAC:
        as = SrsTsStreamAudioAAC;
        audio_pid = TS_AUDIO_AAC_PID;
        break;
    case SrsAudioCodecIdMP3:
        as = SrsTsStreamAudioMp3;
        audio_pid = TS_AUDIO_MP3_PID;
        break;
    case SrsAudioCodecIdDisabled:
        as = SrsTsStreamReserved;
        break;
    case SrsAudioCodecIdReserved1:
    case SrsAudioCodecIdLinearPCMPlatformEndian:
    case SrsAudioCodecIdADPCM:
    case SrsAudioCodecIdLinearPCMLittleEndian:
    case SrsAudioCodecIdNellymoser16kHzMono:
    case SrsAudioCodecIdNellymoser8kHzMono:
    case SrsAudioCodecIdNellymoser:
    case SrsAudioCodecIdPCMA:
    case SrsAudioCodecIdPCMU:
    case SrsAudioCodecIdReserved:
    case SrsAudioCodecIdSpeex:
    case SrsAudioCodecIdReservedMP3_8kHz:
    case SrsAudioCodecIdReservedDeviceSpecificSound:
    case SrsAudioCodecIdOpus:
        as = SrsTsStreamReserved;
        break;
    }

    if (as == SrsTsStreamReserved && vs == SrsTsStreamReserved) {
        return srs_error_new(ERROR_HLS_NO_STREAM, "ts: no a/v stream, vcodec=%d, acodec=%d", vc, ac);
    }

    if (vcodec_ != vc || acodec_ != ac) {
        if (vcodec_ != SrsVideoCodecIdReserved || acodec_ != SrsAudioCodecIdReserved1) {
            srs_trace("TS: Refresh PMT when vcodec=%d=>%d, acodec=%d=>%d", vcodec_, vc, acodec_, ac);
        }
        vcodec_ = vc;
        acodec_ = ac;

        if ((err = encode_pat_pmt(writer, video_pid, vs, audio_pid, as)) != srs_success) {
            return srs_error_wrap(err, "ts: encode PAT/PMT");
        }
    }

    if (msg->is_audio()) {
        return encode_pes(writer, msg, audio_pid, as, vs == SrsTsStreamReserved);
    } else {
        return encode_pes(writer, msg, video_pid, vs, vs == SrsTsStreamReserved);
    }
}

srs_error_t SrsTsContext::encode_pat_pmt(ISrsStreamWriter *writer, int16_t vpid, SrsTsStream vs, int16_t apid, SrsTsStream as)
{
    srs_error_t err = srs_success;

    bool codec_ok = (vs == SrsTsStreamVideoH264 || as == SrsTsStreamAudioAAC || as == SrsTsStreamAudioMp3);
    codec_ok = codec_ok ? true : (vs == SrsTsStreamVideoHEVC);
    if (!codec_ok) {
        return srs_error_new(ERROR_HLS_NO_STREAM, "ts: no PID, vs=%d, as=%d", vs, as);
    }

    int16_t pmt_number = TS_PMT_NUMBER;
    int16_t pmt_pid = TS_PMT_PID;
    uint8_t pmt_version = pmt_version_;
    if (true) {
        SrsUniquePtr<SrsTsPacket> pkt(SrsTsPacket::create_pat(this, pmt_number, pmt_pid));

        pkt->sync_byte_ = sync_byte_;

        SrsUniquePtr<char[]> buf(new char[SRS_TS_PACKET_SIZE]);

        int nb_buf = pkt->size();
        srs_assert(nb_buf < SRS_TS_PACKET_SIZE);
        memset(buf.get() + nb_buf, 0xFF, SRS_TS_PACKET_SIZE - nb_buf);

        SrsBuffer stream(buf.get(), nb_buf);
        if ((err = pkt->encode(&stream)) != srs_success) {
            return srs_error_wrap(err, "ts: encode packet");
        }
        if ((err = writer->write(buf.get(), SRS_TS_PACKET_SIZE, NULL)) != srs_success) {
            return srs_error_wrap(err, "ts: write packet");
        }
    }
    if (true) {
        SrsUniquePtr<SrsTsPacket> pkt(SrsTsPacket::create_pmt(this, pmt_number, pmt_pid, vpid, vs, apid, as, pmt_version));

        pkt->sync_byte_ = sync_byte_;

        SrsUniquePtr<char[]> buf(new char[SRS_TS_PACKET_SIZE]);

        int nb_buf = pkt->size();
        srs_assert(nb_buf < SRS_TS_PACKET_SIZE);
        memset(buf.get() + nb_buf, 0xFF, SRS_TS_PACKET_SIZE - nb_buf);

        SrsBuffer stream(buf.get(), nb_buf);
        if ((err = pkt->encode(&stream)) != srs_success) {
            return srs_error_wrap(err, "ts: encode packet");
        }
        if ((err = writer->write(buf.get(), SRS_TS_PACKET_SIZE, NULL)) != srs_success) {
            return srs_error_wrap(err, "ts: write packet");
        }
    }

    pmt_version_ = (pmt_version_ + 1) & 0x1F;

    ready_ = true;

    return err;
}

srs_error_t SrsTsContext::encode_pes(ISrsStreamWriter *writer, SrsTsMessage *msg, int16_t pid, SrsTsStream sid, bool pure_audio)
{
    srs_error_t err = srs_success;

    // Such as when writing the PAT or PMT failed.
    if (!ready_) {
        return srs_error_new(ERROR_TS_CONTEXT_NOT_READY, "ts: not ready");
    }

    if (msg->payload_->length() == 0) {
        return err;
    }

    bool codec_ok = (sid == SrsTsStreamVideoH264 || sid == SrsTsStreamAudioAAC || sid == SrsTsStreamAudioMp3);
    codec_ok = codec_ok ? true : (sid == SrsTsStreamVideoHEVC);
    if (!codec_ok) {
        srs_info("ts: ignore the unknown stream, sid=%d", sid);
        return err;
    }

    SrsTsChannel *channel = get(pid);
    srs_assert(channel);

    char *start = msg->payload_->bytes();
    char *end = start + msg->payload_->length();
    char *p = start;

    while (p < end) {
        SrsTsPacket *pkt_raw = NULL;
        if (p == start) {
            bool write_pcr = msg->write_pcr_;

            // TODO: FIXME: maybe only need to write at begin and end of ts.
            if (pure_audio && msg->is_audio()) {
                write_pcr = true;
            }

            // A PCR equal to the DTS works.
            // @see https://github.com/ossrs/srs/issues/311
            // Fig. 3.18. Program Clock Reference of Digital-Video-and-Audio-Broadcasting-Technology, page 65
            // The PCR is a copy of the encoder's STC counter; the decoder compares it with its own 42-bit
            // system clock.
            int64_t pcr = write_pcr ? msg->dts_ : -1;

            // TODO: FIXME: finger it why use discontinuity of msg.
            pkt_raw = SrsTsPacket::create_pes_first(this,
                                                    pid, msg->sid_, channel->continuity_counter_++, msg->is_discontinuity_,
                                                    pcr, msg->dts_, msg->pts_, msg->payload_->length());
        } else {
            pkt_raw = SrsTsPacket::create_pes_continue(this, pid, msg->sid_, channel->continuity_counter_++);
        }
        SrsUniquePtr<SrsTsPacket> pkt(pkt_raw);

        pkt->sync_byte_ = sync_byte_;

        SrsUniquePtr<char[]> buf(new char[SRS_TS_PACKET_SIZE]);

        int nb_buf = pkt->size();
        srs_assert(nb_buf < SRS_TS_PACKET_SIZE);

        int left = (int)srs_min(end - p, SRS_TS_PACKET_SIZE - nb_buf);
        int nb_stuffings = SRS_TS_PACKET_SIZE - nb_buf - left;
        if (nb_stuffings > 0) {
            memset(buf.get(), 0xFF, SRS_TS_PACKET_SIZE);

            pkt->padding(nb_stuffings);

            nb_buf = pkt->size();
            srs_assert(nb_buf < SRS_TS_PACKET_SIZE);

            left = (int)srs_min(end - p, SRS_TS_PACKET_SIZE - nb_buf);
            nb_stuffings = SRS_TS_PACKET_SIZE - nb_buf - left;
            srs_assert(nb_stuffings == 0);
        }
        memcpy(buf.get() + nb_buf, p, left);
        p += left;

        SrsBuffer stream(buf.get(), nb_buf);
        if ((err = pkt->encode(&stream)) != srs_success) {
            return srs_error_wrap(err, "ts: encode packet");
        }
        if ((err = writer->write(buf.get(), SRS_TS_PACKET_SIZE, NULL)) != srs_success) {
            return srs_error_wrap(err, "ts: write packet");
        }
    }

    return err;
}

SrsTsPacket::SrsTsPacket(ISrsTsContext *c)
{
    context_ = c;

    sync_byte_ = 0;
    transport_error_indicator_ = 0;
    payload_unit_start_indicator_ = 0;
    transport_priority_ = 0;
    pid_ = SrsTsPidPAT;
    transport_scrambling_control_ = SrsTsScrambledDisabled;
    adaption_field_control_ = SrsTsAdaptationFieldTypeReserved;
    continuity_counter_ = 0;
    adaptation_field_ = NULL;
    payload_ = NULL;
}

SrsTsPacket::~SrsTsPacket()
{
    srs_freep(adaptation_field_);
    srs_freep(payload_);
}

srs_error_t SrsTsPacket::decode(SrsBuffer *stream, SrsTsMessage **ppmsg)
{
    srs_error_t err = srs_success;

    int pos = stream->pos();

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_HEADER, "ts: decode packet");
    }

    sync_byte_ = stream->read_1bytes();
    if (sync_byte_ != 0x47) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_SYNC_BYTE, "ts: sync_bytes must be 0x47, actual=%#x", sync_byte_);
    }

    int16_t pidv = stream->read_2bytes();
    transport_error_indicator_ = (pidv >> 15) & 0x01;
    payload_unit_start_indicator_ = (pidv >> 14) & 0x01;
    transport_priority_ = (pidv >> 13) & 0x01;
    pid_ = (SrsTsPid)(pidv & 0x1FFF);

    int8_t ccv = stream->read_1bytes();
    transport_scrambling_control_ = (SrsTsScrambled)((ccv >> 6) & 0x03);
    adaption_field_control_ = (SrsTsAdaptationFieldType)((ccv >> 4) & 0x03);
    continuity_counter_ = ccv & 0x0F;

    // TODO: FIXME: create pids map when got new pid.

    srs_info("ts: header sync=%#x error=%d unit_start=%d priotiry=%d pid=%d scrambling=%d adaption=%d counter=%d",
             sync_byte, transport_error_indicator, payload_unit_start_indicator, transport_priority, pid,
             transport_scrambling_control, adaption_field_control, continuity_counter);

    if (adaption_field_control_ == SrsTsAdaptationFieldTypeAdaptionOnly || adaption_field_control_ == SrsTsAdaptationFieldTypeBoth) {
        srs_freep(adaptation_field_);
        adaptation_field_ = new SrsTsAdaptationField(this);

        if ((err = adaptation_field_->decode(stream)) != srs_success) {
            return srs_error_wrap(err, "ts: demux af field");
        }
        srs_verbose("ts: demux af ok.");
    }

    int nb_payload = SRS_TS_PACKET_SIZE - (stream->pos() - pos);

    if (adaption_field_control_ == SrsTsAdaptationFieldTypePayloadOnly || adaption_field_control_ == SrsTsAdaptationFieldTypeBoth) {
        if (pid_ == SrsTsPidPAT) {
            srs_freep(payload_);
            payload_ = new SrsTsPayloadPAT(this);
        } else {
            SrsTsChannel *channel = context_->get(pid_);
            if (channel && channel->apply_ == SrsTsPidApplyPMT) {
                srs_freep(payload_);
                payload_ = new SrsTsPayloadPMT(this);
            } else if (channel && (channel->apply_ == SrsTsPidApplyVideo || channel->apply_ == SrsTsPidApplyAudio)) {
                srs_freep(payload_);
                payload_ = new SrsTsPayloadPES(this);
            } else {
                stream->skip(srs_min(stream->left(), nb_payload));
            }
        }

        if (payload_ && (err = payload_->decode(stream, ppmsg)) != srs_success) {
            return srs_error_wrap(err, "ts: demux payload");
        }
    }

    return err;
}

int SrsTsPacket::size()
{
    int sz = 4;

    sz += adaptation_field_ ? adaptation_field_->size() : 0;
    sz += payload_ ? payload_->size() : 0;

    return sz;
}

srs_error_t SrsTsPacket::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_HEADER, "ts: requires 4+ bytes");
    }

    stream->write_1bytes(sync_byte_);

    int16_t pidv = pid_ & 0x1FFF;
    pidv |= (transport_priority_ << 13) & 0x2000;
    pidv |= (transport_error_indicator_ << 15) & 0x8000;
    pidv |= (payload_unit_start_indicator_ << 14) & 0x4000;
    stream->write_2bytes(pidv);

    int8_t ccv = continuity_counter_ & 0x0F;
    ccv |= (transport_scrambling_control_ << 6) & 0xC0;
    ccv |= (adaption_field_control_ << 4) & 0x30;
    stream->write_1bytes(ccv);

    srs_info("ts: header sync=%#x error=%d unit_start=%d priotiry=%d pid=%d scrambling=%d adaption=%d counter=%d",
             sync_byte, transport_error_indicator, payload_unit_start_indicator, transport_priority, pid,
             transport_scrambling_control, adaption_field_control, continuity_counter);

    if (adaptation_field_) {
        if ((err = adaptation_field_->encode(stream)) != srs_success) {
            return srs_error_wrap(err, "ts: mux af field");
        }
        srs_verbose("ts: mux af ok.");
    }

    if (payload_) {
        if ((err = payload_->encode(stream)) != srs_success) {
            return srs_error_wrap(err, "ts: mux payload");
        }
        srs_verbose("ts: mux payload ok.");
    }

    return err;
}

void SrsTsPacket::padding(int nb_stuffings)
{
    if (!adaptation_field_) {
        SrsTsAdaptationField *af = new SrsTsAdaptationField(this);
        adaptation_field_ = af;

        af->adaption_field_length_ = 0; // calc in size.
        af->discontinuity_indicator_ = 0;
        af->random_access_indicator_ = 0;
        af->elementary_stream_priority_indicator_ = 0;
        af->PCR_flag_ = 0;
        af->OPCR_flag_ = 0;
        af->splicing_point_flag_ = 0;
        af->transport_private_data_flag_ = 0;
        af->adaptation_field_extension_flag_ = 0;

        nb_stuffings = srs_max(0, nb_stuffings - af->size());
    }

    adaptation_field_->nb_af_reserved_ = nb_stuffings;

    if (adaption_field_control_ == SrsTsAdaptationFieldTypePayloadOnly) {
        adaption_field_control_ = SrsTsAdaptationFieldTypeBoth;
    }
}

SrsTsPacket *SrsTsPacket::create_pat(ISrsTsContext *context, int16_t pmt_number, int16_t pmt_pid)
{
    SrsTsPacket *pkt = new SrsTsPacket(context);
    pkt->sync_byte_ = 0x47;
    pkt->transport_error_indicator_ = 0;
    pkt->payload_unit_start_indicator_ = 1;
    pkt->transport_priority_ = 0;
    pkt->pid_ = SrsTsPidPAT;
    pkt->transport_scrambling_control_ = SrsTsScrambledDisabled;
    pkt->adaption_field_control_ = SrsTsAdaptationFieldTypePayloadOnly;
    pkt->continuity_counter_ = 0;
    pkt->adaptation_field_ = NULL;
    SrsTsPayloadPAT *pat = new SrsTsPayloadPAT(pkt);
    pkt->payload_ = pat;

    pat->pointer_field = 0;
    pat->table_id = SrsTsPsiIdPas;
    pat->section_syntax_indicator = 1;
    pat->section_length = 0; // calc in size.
    pat->transport_stream_id = 1;
    pat->version_number = 0;
    pat->current_next_indicator = 1;
    pat->section_number = 0;
    pat->last_section_number = 0;
    pat->programs.push_back(new SrsTsPayloadPATProgram(pmt_number, pmt_pid));
    pat->CRC_32 = 0; // calc in encode.
    return pkt;
}

SrsTsPacket *SrsTsPacket::create_pmt(ISrsTsContext *context,
                                     int16_t pmt_number, int16_t pmt_pid, int16_t vpid, SrsTsStream vs, int16_t apid, SrsTsStream as, uint8_t version_number)
{
    SrsTsPacket *pkt = new SrsTsPacket(context);
    pkt->sync_byte_ = 0x47;
    pkt->transport_error_indicator_ = 0;
    pkt->payload_unit_start_indicator_ = 1;
    pkt->transport_priority_ = 0;
    pkt->pid_ = (SrsTsPid)pmt_pid;
    pkt->transport_scrambling_control_ = SrsTsScrambledDisabled;
    pkt->adaption_field_control_ = SrsTsAdaptationFieldTypePayloadOnly;
    // TODO: FIXME: maybe should continuous in channel.
    pkt->continuity_counter_ = 0;
    pkt->adaptation_field_ = NULL;
    SrsTsPayloadPMT *pmt = new SrsTsPayloadPMT(pkt);
    pkt->payload_ = pmt;

    pmt->pointer_field = 0;
    pmt->table_id = SrsTsPsiIdPms;
    pmt->section_syntax_indicator = 1;
    pmt->section_length = 0; // calc in size.
    pmt->program_number = pmt_number;
    pmt->version_number = version_number & 0x1F;
    pmt->current_next_indicator = 1;
    pmt->section_number = 0;
    pmt->last_section_number = 0;

    bool codec_ok = (vs == SrsTsStreamVideoH264 || as == SrsTsStreamAudioAAC || as == SrsTsStreamAudioMp3);
    codec_ok = codec_ok ? true : (vs == SrsTsStreamVideoHEVC);
    srs_assert(codec_ok);

    if (as == SrsTsStreamAudioAAC || as == SrsTsStreamAudioMp3) {
        pmt->PCR_PID = apid;
        pmt->infos.push_back(new SrsTsPayloadPMTESInfo(as, apid));
    }

    codec_ok = (vs == SrsTsStreamVideoH264);
    codec_ok = codec_ok ? true : (vs == SrsTsStreamVideoHEVC);
    if (codec_ok) {
        pmt->PCR_PID = vpid;
        pmt->infos.push_back(new SrsTsPayloadPMTESInfo(vs, vpid));
    }

    pmt->CRC_32 = 0; // calc in encode.
    return pkt;
}

SrsTsPacket *SrsTsPacket::create_pes_first(ISrsTsContext *context,
                                           int16_t pid, SrsTsPESStreamId sid, uint8_t continuity_counter, bool discontinuity,
                                           int64_t pcr, int64_t dts, int64_t pts, int size)
{
    SrsTsPacket *pkt = new SrsTsPacket(context);
    pkt->sync_byte_ = 0x47;
    pkt->transport_error_indicator_ = 0;
    pkt->payload_unit_start_indicator_ = 1;
    pkt->transport_priority_ = 0;
    pkt->pid_ = (SrsTsPid)pid;
    pkt->transport_scrambling_control_ = SrsTsScrambledDisabled;
    pkt->adaption_field_control_ = SrsTsAdaptationFieldTypePayloadOnly;
    pkt->continuity_counter_ = continuity_counter;
    pkt->adaptation_field_ = NULL;
    SrsTsPayloadPES *pes = new SrsTsPayloadPES(pkt);
    pkt->payload_ = pes;

    if (pcr >= 0) {
        SrsTsAdaptationField *af = new SrsTsAdaptationField(pkt);
        pkt->adaptation_field_ = af;
        pkt->adaption_field_control_ = SrsTsAdaptationFieldTypeBoth;

        af->adaption_field_length_ = 0; // calc in size.
        af->discontinuity_indicator_ = discontinuity;
        af->random_access_indicator_ = 0;
        af->elementary_stream_priority_indicator_ = 0;
        af->PCR_flag_ = 1;
        af->OPCR_flag_ = 0;
        af->splicing_point_flag_ = 0;
        af->transport_private_data_flag_ = 0;
        af->adaptation_field_extension_flag_ = 0;
        af->program_clock_reference_base_ = pcr;
        af->program_clock_reference_extension_ = 0;
    }

    pes->pes_.packet_start_code_prefix_ = 0x01;
    pes->pes_.stream_id_ = (uint8_t)sid;
    pes->pes_.PES_packet_length_ = (size > 0xFFFF) ? 0 : size;
    pes->pes_.PES_scrambling_control_ = 0;
    pes->pes_.PES_priority_ = 0;
    pes->pes_.data_alignment_indicator_ = 0;
    pes->pes_.copyright_ = 0;
    pes->pes_.original_or_copy_ = 0;
    pes->pes_.PTS_DTS_flags_ = (dts == pts) ? 0x02 : 0x03;
    pes->pes_.ESCR_flag_ = 0;
    pes->pes_.ES_rate_flag_ = 0;
    pes->pes_.DSM_trick_mode_flag_ = 0;
    pes->pes_.additional_copy_info_flag_ = 0;
    pes->pes_.PES_CRC_flag_ = 0;
    pes->pes_.PES_extension_flag_ = 0;
    pes->pes_.PES_header_data_length_ = 0; // calc in size.
    pes->pes_.pts_ = pts;
    pes->pes_.dts_ = dts;
    return pkt;
}

SrsTsPacket *SrsTsPacket::create_pes_continue(ISrsTsContext *context, int16_t pid, SrsTsPESStreamId sid, uint8_t continuity_counter)
{
    SrsTsPacket *pkt = new SrsTsPacket(context);
    pkt->sync_byte_ = 0x47;
    pkt->transport_error_indicator_ = 0;
    pkt->payload_unit_start_indicator_ = 0;
    pkt->transport_priority_ = 0;
    pkt->pid_ = (SrsTsPid)pid;
    pkt->transport_scrambling_control_ = SrsTsScrambledDisabled;
    pkt->adaption_field_control_ = SrsTsAdaptationFieldTypePayloadOnly;
    pkt->continuity_counter_ = continuity_counter;
    pkt->adaptation_field_ = NULL;
    pkt->payload_ = NULL;

    return pkt;
}

SrsTsAdaptationField::SrsTsAdaptationField(SrsTsPacket *pkt)
{
    packet_ = pkt;

    adaption_field_length_ = 0;
    discontinuity_indicator_ = 0;
    random_access_indicator_ = 0;
    elementary_stream_priority_indicator_ = 0;
    PCR_flag_ = 0;
    OPCR_flag_ = 0;
    splicing_point_flag_ = 0;
    transport_private_data_flag_ = 0;
    adaptation_field_extension_flag_ = 0;
    program_clock_reference_base_ = 0;
    program_clock_reference_extension_ = 0;
    original_program_clock_reference_base_ = 0;
    original_program_clock_reference_extension_ = 0;
    splice_countdown_ = 0;
    adaptation_field_extension_length_ = 0;
    ltw_flag_ = 0;
    piecewise_rate_flag_ = 0;
    seamless_splice_flag_ = 0;
    ltw_valid_flag_ = 0;
    ltw_offset_ = 0;
    piecewise_rate_ = 0;
    splice_type_ = 0;
    DTS_next_AU0_ = 0;
    marker_bit0_ = 0;
    DTS_next_AU1_ = 0;
    marker_bit1_ = 0;
    DTS_next_AU2_ = 0;
    marker_bit2_ = 0;
    nb_af_ext_reserved_ = 0;
    nb_af_reserved_ = 0;

    const1_value0_ = 0x3F;
    const1_value1_ = 0x1F;
    const1_value2_ = 0x3F;
}

SrsTsAdaptationField::~SrsTsAdaptationField()
{
}

srs_error_t SrsTsAdaptationField::decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(2)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: decode af");
    }
    adaption_field_length_ = stream->read_1bytes();

    if (packet_->adaption_field_control_ == SrsTsAdaptationFieldTypeBoth && adaption_field_length_ > 182) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af length failed, must in [0, 182], actual=%d", adaption_field_length_);
    }
    if (packet_->adaption_field_control_ == SrsTsAdaptationFieldTypeAdaptionOnly && adaption_field_length_ != 183) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af length failed, must be 183, actual=%d", adaption_field_length_);
    }

    if (adaption_field_length_ == 0) {
        srs_info("ts: demux af empty.");
        return err;
    }

    int pos_af = stream->pos();
    int8_t tmpv = stream->read_1bytes();

    discontinuity_indicator_ = (tmpv >> 7) & 0x01;
    random_access_indicator_ = (tmpv >> 6) & 0x01;
    elementary_stream_priority_indicator_ = (tmpv >> 5) & 0x01;
    PCR_flag_ = (tmpv >> 4) & 0x01;
    OPCR_flag_ = (tmpv >> 3) & 0x01;
    splicing_point_flag_ = (tmpv >> 2) & 0x01;
    transport_private_data_flag_ = (tmpv >> 1) & 0x01;
    adaptation_field_extension_flag_ = tmpv & 0x01;

    if (PCR_flag_) {
        if (!stream->require(6)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af PCR_flag");
        }

        char *pp = NULL;
        char *p = stream->data() + stream->pos();
        stream->skip(6);

        int64_t pcrv = 0;
        pp = (char *)&pcrv;
        pp[5] = *p++;
        pp[4] = *p++;
        pp[3] = *p++;
        pp[2] = *p++;
        pp[1] = *p++;
        pp[0] = *p++;

        // Only the PCR base is used, and the extension is ignored.
        // @see https://github.com/ossrs/srs/issues/250#issuecomment-71349370
        program_clock_reference_extension_ = pcrv & 0x1ff;
        const1_value0_ = (pcrv >> 9) & 0x3F;
        program_clock_reference_base_ = (pcrv >> 15) & 0x1ffffffffLL;
    }

    if (OPCR_flag_) {
        if (!stream->require(6)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af OPCR_flag");
        }

        char *pp = NULL;
        char *p = stream->data() + stream->pos();
        stream->skip(6);

        int64_t opcrv = 0;
        pp = (char *)&opcrv;
        pp[5] = *p++;
        pp[4] = *p++;
        pp[3] = *p++;
        pp[2] = *p++;
        pp[1] = *p++;
        pp[0] = *p++;

        // Only the PCR base is used, and the extension is ignored.
        // @see https://github.com/ossrs/srs/issues/250#issuecomment-71349370
        original_program_clock_reference_extension_ = opcrv & 0x1ff;
        const1_value2_ = (opcrv >> 9) & 0x3F;
        original_program_clock_reference_base_ = (opcrv >> 15) & 0x1ffffffffLL;
    }

    if (splicing_point_flag_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af splicing_point_flag");
        }
        splice_countdown_ = stream->read_1bytes();
    }

    if (transport_private_data_flag_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af transport_private_data_flag");
        }
        // The private data must not extend beyond the adaptation field.
        uint8_t transport_private_data_length = (uint8_t)stream->read_1bytes();

        if (transport_private_data_length > 0) {
            if (!stream->require(transport_private_data_length)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af transport_private_data");
            }
            transport_private_data_.resize(transport_private_data_length);
            stream->read_bytes(&transport_private_data_[0], transport_private_data_length);
        }
    }

    if (adaptation_field_extension_flag_) {
        int pos_af_ext = stream->pos();

        if (!stream->require(2)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af adaptation_field_extension_flag");
        }
        adaptation_field_extension_length_ = (uint8_t)stream->read_1bytes();
        int8_t ltwfv = stream->read_1bytes();

        piecewise_rate_flag_ = (ltwfv >> 6) & 0x01;
        seamless_splice_flag_ = (ltwfv >> 5) & 0x01;
        ltw_flag_ = (ltwfv >> 7) & 0x01;
        const1_value1_ = ltwfv & 0x1F;

        if (ltw_flag_) {
            if (!stream->require(2)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af ltw_flag");
            }
            ltw_offset_ = stream->read_2bytes();

            ltw_valid_flag_ = (ltw_offset_ >> 15) & 0x01;
            ltw_offset_ &= 0x7FFF;
        }

        if (piecewise_rate_flag_) {
            if (!stream->require(3)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af piecewise_rate_flag");
            }
            piecewise_rate_ = stream->read_3bytes();

            piecewise_rate_ &= 0x3FFFFF;
        }

        if (seamless_splice_flag_) {
            if (!stream->require(5)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af seamless_splice_flag");
            }
            marker_bit0_ = stream->read_1bytes();
            DTS_next_AU1_ = stream->read_2bytes();
            DTS_next_AU2_ = stream->read_2bytes();

            splice_type_ = (marker_bit0_ >> 4) & 0x0F;
            DTS_next_AU0_ = (marker_bit0_ >> 1) & 0x07;
            marker_bit0_ &= 0x01;

            marker_bit1_ = DTS_next_AU1_ & 0x01;
            DTS_next_AU1_ = (DTS_next_AU1_ >> 1) & 0x7FFF;

            marker_bit2_ = DTS_next_AU2_ & 0x01;
            DTS_next_AU2_ = (DTS_next_AU2_ >> 1) & 0x7FFF;
        }

        // The adaptation_field_extension_length counts the bytes after itself.
        nb_af_ext_reserved_ = adaptation_field_extension_length_ - (stream->pos() - pos_af_ext - 1);
        if (!stream->require(nb_af_ext_reserved_)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af extension reserved=%d", nb_af_ext_reserved_);
        }
        stream->skip(nb_af_ext_reserved_);
    }

    nb_af_reserved_ = adaption_field_length_ - (stream->pos() - pos_af);
    if (!stream->require(nb_af_reserved_)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: demux af reserved=%d", nb_af_reserved_);
    }
    stream->skip(nb_af_reserved_);

    srs_info("ts: af parsed, discontinuity=%d random=%d priority=%d PCR=%d OPCR=%d slicing=%d private=%d extension=%d/%d pcr=%" PRId64 "/%d opcr=%" PRId64 "/%d",
             discontinuity_indicator, random_access_indicator, elementary_stream_priority_indicator, PCR_flag, OPCR_flag, splicing_point_flag,
             transport_private_data_flag, adaptation_field_extension_flag, adaptation_field_extension_length, program_clock_reference_base,
             program_clock_reference_extension, original_program_clock_reference_base, original_program_clock_reference_extension);

    return err;
}

int SrsTsAdaptationField::size()
{
    int sz = 2;

    sz += PCR_flag_ ? 6 : 0;
    sz += OPCR_flag_ ? 6 : 0;
    sz += splicing_point_flag_ ? 1 : 0;
    sz += transport_private_data_flag_ ? 1 + transport_private_data_.size() : 0;
    sz += adaptation_field_extension_flag_ ? 2 + adaptation_field_extension_length_ : 0;
    sz += nb_af_ext_reserved_;
    sz += nb_af_reserved_;

    adaption_field_length_ = sz - 1;

    return sz;
}

srs_error_t SrsTsAdaptationField::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(2)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af");
    }
    stream->write_1bytes(adaption_field_length_);

    if (packet_->adaption_field_control_ == SrsTsAdaptationFieldTypeBoth && adaption_field_length_ > 182) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af length failed, must in [0, 182], actual=%d", adaption_field_length_);
    }
    if (packet_->adaption_field_control_ == SrsTsAdaptationFieldTypeAdaptionOnly && adaption_field_length_ != 183) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af length failed, must be 183, actual=%d", adaption_field_length_);
    }

    if (adaption_field_length_ == 0) {
        srs_info("ts: mux af empty.");
        return err;
    }
    int8_t tmpv = adaptation_field_extension_flag_ & 0x01;
    tmpv |= (discontinuity_indicator_ << 7) & 0x80;
    tmpv |= (random_access_indicator_ << 6) & 0x40;
    tmpv |= (elementary_stream_priority_indicator_ << 5) & 0x20;
    tmpv |= (PCR_flag_ << 4) & 0x10;
    tmpv |= (OPCR_flag_ << 3) & 0x08;
    tmpv |= (splicing_point_flag_ << 2) & 0x04;
    tmpv |= (transport_private_data_flag_ << 1) & 0x02;
    stream->write_1bytes(tmpv);

    if (PCR_flag_) {
        if (!stream->require(6)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af PCR_flag");
        }

        char *pp = NULL;
        char *p = stream->data() + stream->pos();
        stream->skip(6);

        // Only the PCR base is used, and the extension is ignored.
        // @see https://github.com/ossrs/srs/issues/250#issuecomment-71349370
        int64_t pcrv = program_clock_reference_extension_ & 0x1ff;
        pcrv |= (const1_value0_ << 9) & 0x7E00;
        pcrv |= (program_clock_reference_base_ << 15) & 0xFFFFFFFF8000LL;

        pp = (char *)&pcrv;
        *p++ = pp[5];
        *p++ = pp[4];
        *p++ = pp[3];
        *p++ = pp[2];
        *p++ = pp[1];
        *p++ = pp[0];
    }

    if (OPCR_flag_) {
        if (!stream->require(6)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af OPCR_flag");
        }
        stream->skip(6);
        srs_warn("ts: mux af ignore OPCR");
    }

    if (splicing_point_flag_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af splicing_point_flag");
        }
        stream->write_1bytes(splice_countdown_);
    }

    if (transport_private_data_flag_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af transport_private_data_flag");
        }
        stream->write_1bytes(transport_private_data_.size());

        if (!transport_private_data_.empty()) {
            if (!stream->require((int)transport_private_data_.size())) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af transport_private_data");
            }
            stream->write_bytes(&transport_private_data_[0], (int)transport_private_data_.size());
        }
    }

    if (adaptation_field_extension_flag_) {
        if (!stream->require(2)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af adaptation_field_extension_flag");
        }
        stream->write_1bytes(adaptation_field_extension_length_);
        int8_t ltwfv = const1_value1_ & 0x1F;
        ltwfv |= (ltw_flag_ << 7) & 0x80;
        ltwfv |= (piecewise_rate_flag_ << 6) & 0x40;
        ltwfv |= (seamless_splice_flag_ << 5) & 0x20;
        stream->write_1bytes(ltwfv);

        if (ltw_flag_) {
            if (!stream->require(2)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af ltw_flag");
            }
            stream->skip(2);
            srs_warn("ts: mux af ignore ltw");
        }

        if (piecewise_rate_flag_) {
            if (!stream->require(3)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af piecewise_rate_flag");
            }
            stream->skip(3);
            srs_warn("ts: mux af ignore piecewise_rate");
        }

        if (seamless_splice_flag_) {
            if (!stream->require(5)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_AF, "ts: mux af seamless_splice_flag");
            }
            stream->skip(5);
            srs_warn("ts: mux af ignore seamless_splice");
        }

        if (nb_af_ext_reserved_) {
            stream->skip(nb_af_ext_reserved_);
        }
    }

    if (nb_af_reserved_) {
        stream->skip(nb_af_reserved_);
    }

    srs_info("ts: af parsed, discontinuity=%d random=%d priority=%d PCR=%d OPCR=%d slicing=%d private=%d extension=%d/%d pcr=%" PRId64 "/%d opcr=%" PRId64 "/%d",
             discontinuity_indicator, random_access_indicator, elementary_stream_priority_indicator, PCR_flag, OPCR_flag, splicing_point_flag,
             transport_private_data_flag, adaptation_field_extension_flag, adaptation_field_extension_length, program_clock_reference_base,
             program_clock_reference_extension, original_program_clock_reference_base, original_program_clock_reference_extension);

    return err;
}

SrsTsPayload::SrsTsPayload(SrsTsPacket *p)
{
    packet_ = p;
}

SrsTsPayload::~SrsTsPayload()
{
}

SrsMpegPES::SrsMpegPES()
{
    nb_stuffings_ = 0;
    nb_bytes_ = 0;
    nb_paddings_ = 0;
    const2bits_ = 0x02;
    const1_value0_ = 0x07;

    packet_start_code_prefix_ = 0;
    stream_id_ = 0;
    PES_packet_length_ = 0;
    PES_scrambling_control_ = 0;
    PES_priority_ = 0;
    data_alignment_indicator_ = 0;
    copyright_ = 0;
    original_or_copy_ = 0;
    PTS_DTS_flags_ = 0;
    ESCR_flag_ = 0;
    ES_rate_flag_ = 0;
    DSM_trick_mode_flag_ = 0;
    additional_copy_info_flag_ = 0;
    PES_CRC_flag_ = 0;
    PES_extension_flag_ = 0;
    PES_header_data_length_ = 0;
    pts_ = dts_ = 0;
    ESCR_base_ = 0;
    ESCR_extension_ = 0;
    ES_rate_ = 0;
    trick_mode_control_ = 0;
    trick_mode_value_ = 0;
    additional_copy_info_ = 0;
    previous_PES_packet_CRC_ = 0;
    PES_private_data_flag_ = 0;
    pack_header_field_flag_ = 0;
    program_packet_sequence_counter_flag_ = 0;
    P_STD_buffer_flag_ = 0;
    PES_extension_flag_2_ = 0;
    program_packet_sequence_counter_ = 0;
    MPEG1_MPEG2_identifier_ = 0;
    original_stuff_length_ = 0;
    P_STD_buffer_scale_ = 0;
    P_STD_buffer_size_ = 0;

    has_payload_ = false;
    nb_payload_ = 0;
}

SrsMpegPES::~SrsMpegPES()
{
}

srs_error_t SrsMpegPES::decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(6)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE");
    }
    packet_start_code_prefix_ = stream->read_3bytes();
    stream_id_ = stream->read_1bytes();
    PES_packet_length_ = stream->read_2bytes();

    packet_start_code_prefix_ &= 0xFFFFFF;
    if (packet_start_code_prefix_ != 0x01) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PES start code failed, expect=0x01, actual=%#x", packet_start_code_prefix_);
    }
    int pos_packet = stream->pos();

    SrsTsPESStreamId sid = (SrsTsPESStreamId)stream_id_;
    if (sid != SrsTsPESStreamIdProgramStreamMap && sid != SrsTsPESStreamIdPaddingStream && sid != SrsTsPESStreamIdPrivateStream2 && sid != SrsTsPESStreamIdEcmStream && sid != SrsTsPESStreamIdEmmStream && sid != SrsTsPESStreamIdProgramStreamDirectory && sid != SrsTsPESStreamIdDsmccStream && sid != SrsTsPESStreamIdH2221TypeE) {
        if (!stream->require(3)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE flags");
        }
        int8_t oocv = stream->read_1bytes();
        int8_t pefv = stream->read_1bytes();
        PES_header_data_length_ = stream->read_1bytes();
        int pos_header = stream->pos();

        const2bits_ = (oocv >> 6) & 0x03;
        PES_scrambling_control_ = (oocv >> 4) & 0x03;
        PES_priority_ = (oocv >> 3) & 0x01;
        data_alignment_indicator_ = (oocv >> 2) & 0x01;
        copyright_ = (oocv >> 1) & 0x01;
        original_or_copy_ = oocv & 0x01;

        PTS_DTS_flags_ = (pefv >> 6) & 0x03;
        ESCR_flag_ = (pefv >> 5) & 0x01;
        ES_rate_flag_ = (pefv >> 4) & 0x01;
        DSM_trick_mode_flag_ = (pefv >> 3) & 0x01;
        additional_copy_info_flag_ = (pefv >> 2) & 0x01;
        PES_CRC_flag_ = (pefv >> 1) & 0x01;
        PES_extension_flag_ = pefv & 0x01;

        int nb_required = 0;
        nb_required += (PTS_DTS_flags_ == 0x2) ? 5 : 0;
        nb_required += (PTS_DTS_flags_ == 0x3) ? 10 : 0;
        nb_required += ESCR_flag_ ? 6 : 0;
        nb_required += ES_rate_flag_ ? 3 : 0;
        nb_required += DSM_trick_mode_flag_ ? 1 : 0;
        nb_required += additional_copy_info_flag_ ? 1 : 0;
        nb_required += PES_CRC_flag_ ? 2 : 0;
        nb_required += PES_extension_flag_ ? 1 : 0;
        if (!stream->require(nb_required)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE payload");
        }

        // 5B
        if (PTS_DTS_flags_ == 0x2) {
            if ((err = decode_33bits_dts_pts(stream, &pts_)) != srs_success) {
                return srs_error_wrap(err, "dts/pts");
            }
            dts_ = pts_;
        }

        // 10B
        if (PTS_DTS_flags_ == 0x3) {
            if ((err = decode_33bits_dts_pts(stream, &pts_)) != srs_success) {
                return srs_error_wrap(err, "dts/pts");
            }
            if ((err = decode_33bits_dts_pts(stream, &dts_)) != srs_success) {
                return srs_error_wrap(err, "dts/pts");
            }

            // The DTS and PTS should never differ by more than 1s.
            if (dts_ - pts_ > 90000 || pts_ - dts_ > 90000) {
                srs_warn("ts: sync dts=%" PRId64 ", pts=%" PRId64, dts_, pts_);
            }
        }

        // 6B
        if (ESCR_flag_) {
            ESCR_extension_ = 0;
            ESCR_base_ = 0;

            stream->skip(6);
            srs_warn("ts: demux PES, ignore the escr.");
        }

        // 3B
        if (ES_rate_flag_) {
            ES_rate_ = stream->read_3bytes();

            ES_rate_ = ES_rate_ >> 1;
            ES_rate_ &= 0x3FFFFF;
        }

        // 1B
        if (DSM_trick_mode_flag_) {
            trick_mode_control_ = stream->read_1bytes();

            trick_mode_value_ = trick_mode_control_ & 0x1f;
            trick_mode_control_ = (trick_mode_control_ >> 5) & 0x03;
        }

        // 1B
        if (additional_copy_info_flag_) {
            additional_copy_info_ = stream->read_1bytes();

            additional_copy_info_ &= 0x7f;
        }

        // 2B
        if (PES_CRC_flag_) {
            previous_PES_packet_CRC_ = stream->read_2bytes();
        }

        // 1B
        if (PES_extension_flag_) {
            int8_t efv = stream->read_1bytes();

            PES_private_data_flag_ = (efv >> 7) & 0x01;
            pack_header_field_flag_ = (efv >> 6) & 0x01;
            program_packet_sequence_counter_flag_ = (efv >> 5) & 0x01;
            P_STD_buffer_flag_ = (efv >> 4) & 0x01;
            const1_value0_ = (efv >> 1) & 0x07;
            PES_extension_flag_2_ = efv & 0x01;

            nb_required = 0;
            nb_required += PES_private_data_flag_ ? 16 : 0;
            nb_required += pack_header_field_flag_ ? 1 : 0; // 1+x bytes.
            nb_required += program_packet_sequence_counter_flag_ ? 2 : 0;
            nb_required += P_STD_buffer_flag_ ? 2 : 0;
            nb_required += PES_extension_flag_2_ ? 1 : 0; // 1+x bytes.
            if (!stream->require(nb_required)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE ext payload");
            }

            // 16B
            if (PES_private_data_flag_) {
                PES_private_data_.resize(16);
                stream->read_bytes(&PES_private_data_[0], 16);
            }

            // (1+x)B
            if (pack_header_field_flag_) {
                uint8_t pack_field_length = stream->read_1bytes();
                if (pack_field_length > 0) {
                    // The private data and the length byte are already read.
                    nb_required = nb_required - (PES_private_data_flag_ ? 16 : 0) - 1 + pack_field_length;
                    if (!stream->require(nb_required)) {
                        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE ext pack");
                    }
                    pack_field_.resize(pack_field_length);
                    stream->read_bytes(&pack_field_[0], pack_field_length);
                }
            }

            // 2B
            if (program_packet_sequence_counter_flag_) {
                program_packet_sequence_counter_ = stream->read_1bytes();
                program_packet_sequence_counter_ &= 0x7f;

                original_stuff_length_ = stream->read_1bytes();
                MPEG1_MPEG2_identifier_ = (original_stuff_length_ >> 6) & 0x01;
                original_stuff_length_ &= 0x3f;
            }

            // 2B
            if (P_STD_buffer_flag_) {
                P_STD_buffer_size_ = stream->read_2bytes();

                // '01'
                // int8_t const2bits = (P_STD_buffer_scale >>14) & 0x03;

                P_STD_buffer_scale_ = (P_STD_buffer_size_ >> 13) & 0x01;
                P_STD_buffer_size_ &= 0x1FFF;
            }

            // (1+x)B
            if (PES_extension_flag_2_) {
                // The bytes after this field in the PES extension, with the reserved bytes.
                uint8_t PES_extension_field_length = stream->read_1bytes();
                PES_extension_field_length &= 0x7F;

                if (PES_extension_field_length > 0) {
                    if (!stream->require(PES_extension_field_length)) {
                        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE ext field");
                    }
                    PES_extension_field_.resize(PES_extension_field_length);
                    stream->read_bytes(&PES_extension_field_[0], PES_extension_field_length);
                }
            }
        }

        nb_stuffings_ = PES_header_data_length_ - (stream->pos() - pos_header);
        if (nb_stuffings_ > 0) {
            if (!stream->require(nb_stuffings_)) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE stuffings");
            }
            stream->skip(nb_stuffings_);
        }

        // PES_packet_data_byte, page58.
        // PES_packet_length counts the header bytes after it too. It is 0 when the size does not fit in
        // uint16_t, and then the message takes the bytes until the next unit start.
        if (PES_packet_length_ > 0) {
            int nb_packet = PES_packet_length_ - (stream->pos() - pos_packet);
            if (nb_packet < 0) {
                return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: Invalid PES_packet_length=%d, pos_packet=%d, pos=%d", PES_packet_length_, pos_packet, stream->pos());
            }
            nb_payload_ = nb_packet;
        }

        has_payload_ = true;

    } else if (sid == SrsTsPESStreamIdProgramStreamMap || sid == SrsTsPESStreamIdPrivateStream2 || sid == SrsTsPESStreamIdEcmStream || sid == SrsTsPESStreamIdEmmStream || sid == SrsTsPESStreamIdProgramStreamDirectory || sid == SrsTsPESStreamIdDsmccStream || sid == SrsTsPESStreamIdH2221TypeE) {
        // for (i = 0; i < PES_packet_length; i++) {
        //         PES_packet_data_byte
        // }

        // For PS, the PES packet should never be empty, because there is no continuity for PS packet.
        if (PES_packet_length_ <= 0) {
            return srs_error_new(ERROR_GB_PS_PSE, "ts: Invalid PES_packet_length=%d for PS", PES_packet_length_);
        }

        // No header follows PES_packet_length here, so it is the payload length.
        nb_payload_ = PES_packet_length_;
        has_payload_ = true;
    } else if (sid == SrsTsPESStreamIdPaddingStream) {
        // for (i = 0; i < PES_packet_length; i++) {
        //         padding_byte
        // }
        nb_paddings_ = stream->size() - stream->pos();
        stream->skip(nb_paddings_);
        srs_info("ts: drop %dB padding bytes", nb_paddings);

    } else {
        int nb_drop = stream->size() - stream->pos();
        stream->skip(nb_drop);
        srs_warn("ts: drop the pes packet %dB for stream_id=%#x", nb_drop, stream_id_);
    }

    return err;
}

int SrsMpegPES::size()
{
    int sz = 0;

    PES_header_data_length_ = 0;
    SrsTsPESStreamId sid = (SrsTsPESStreamId)stream_id_;

    if (sid != SrsTsPESStreamIdProgramStreamMap && sid != SrsTsPESStreamIdPaddingStream && sid != SrsTsPESStreamIdPrivateStream2 && sid != SrsTsPESStreamIdEcmStream && sid != SrsTsPESStreamIdEmmStream && sid != SrsTsPESStreamIdProgramStreamDirectory && sid != SrsTsPESStreamIdDsmccStream && sid != SrsTsPESStreamIdH2221TypeE) {
        sz += 6;
        sz += 3;
        PES_header_data_length_ = sz;

        sz += (PTS_DTS_flags_ == 0x2) ? 5 : 0;
        sz += (PTS_DTS_flags_ == 0x3) ? 10 : 0;
        sz += ESCR_flag_ ? 6 : 0;
        sz += ES_rate_flag_ ? 3 : 0;
        sz += DSM_trick_mode_flag_ ? 1 : 0;
        sz += additional_copy_info_flag_ ? 1 : 0;
        sz += PES_CRC_flag_ ? 2 : 0;
        sz += PES_extension_flag_ ? 1 : 0;

        if (PES_extension_flag_) {
            sz += PES_private_data_flag_ ? 16 : 0;
            sz += pack_header_field_flag_ ? 1 + pack_field_.size() : 0; // 1+x bytes.
            sz += program_packet_sequence_counter_flag_ ? 2 : 0;
            sz += P_STD_buffer_flag_ ? 2 : 0;
            sz += PES_extension_flag_2_ ? 1 + PES_extension_field_.size() : 0; // 1+x bytes.
        }
        PES_header_data_length_ = sz - PES_header_data_length_;

        sz += nb_stuffings_;
    } else if (sid == SrsTsPESStreamIdProgramStreamMap || sid == SrsTsPESStreamIdPrivateStream2 || sid == SrsTsPESStreamIdEcmStream || sid == SrsTsPESStreamIdEmmStream || sid == SrsTsPESStreamIdProgramStreamDirectory || sid == SrsTsPESStreamIdDsmccStream || sid == SrsTsPESStreamIdH2221TypeE) {
        // packet bytes
    } else {
        // nb_drop
    }

    return sz;
}

srs_error_t SrsMpegPES::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(6)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE");
    }

    stream->write_3bytes(packet_start_code_prefix_);
    stream->write_1bytes(stream_id_);
    // PES_packet_length_ holds the payload size, but the field on the wire counts the header too.
    int32_t pplv = 0;
    if (PES_packet_length_ > 0) {
        pplv = PES_packet_length_ + 3 + PES_header_data_length_;
        pplv = (pplv > 0xFFFF) ? 0 : pplv;
    }
    stream->write_2bytes(pplv);

    packet_start_code_prefix_ &= 0xFFFFFF;
    if (packet_start_code_prefix_ != 0x01) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE start code failed, expect=0x01, actual=%#x", packet_start_code_prefix_);
    }

    if (!stream->require(3)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE flags");
    }
    int8_t oocv = original_or_copy_ & 0x01;
    oocv |= (const2bits_ << 6) & 0xC0;
    oocv |= (PES_scrambling_control_ << 4) & 0x30;
    oocv |= (PES_priority_ << 3) & 0x08;
    oocv |= (data_alignment_indicator_ << 2) & 0x04;
    oocv |= (copyright_ << 1) & 0x02;
    stream->write_1bytes(oocv);
    int8_t pefv = PES_extension_flag_ & 0x01;
    pefv |= (PTS_DTS_flags_ << 6) & 0xC0;
    pefv |= (ESCR_flag_ << 5) & 0x20;
    pefv |= (ES_rate_flag_ << 4) & 0x10;
    pefv |= (DSM_trick_mode_flag_ << 3) & 0x08;
    pefv |= (additional_copy_info_flag_ << 2) & 0x04;
    pefv |= (PES_CRC_flag_ << 1) & 0x02;
    stream->write_1bytes(pefv);
    stream->write_1bytes(PES_header_data_length_);

    int nb_required = 0;
    nb_required += (PTS_DTS_flags_ == 0x2) ? 5 : 0;
    nb_required += (PTS_DTS_flags_ == 0x3) ? 10 : 0;
    nb_required += ESCR_flag_ ? 6 : 0;
    nb_required += ES_rate_flag_ ? 3 : 0;
    nb_required += DSM_trick_mode_flag_ ? 1 : 0;
    nb_required += additional_copy_info_flag_ ? 1 : 0;
    nb_required += PES_CRC_flag_ ? 2 : 0;
    nb_required += PES_extension_flag_ ? 1 : 0;
    if (!stream->require(nb_required)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE payload");
    }

    // 5B
    if (PTS_DTS_flags_ == 0x2) {
        if ((err = encode_33bits_dts_pts(stream, 0x02, pts_)) != srs_success) {
            return srs_error_wrap(err, "dts/pts");
        }
    }

    // 10B
    if (PTS_DTS_flags_ == 0x3) {
        if ((err = encode_33bits_dts_pts(stream, 0x03, pts_)) != srs_success) {
            return srs_error_wrap(err, "dts/pts");
        }
        if ((err = encode_33bits_dts_pts(stream, 0x01, dts_)) != srs_success) {
            return srs_error_wrap(err, "dts/pts");
        }

        // The DTS and PTS should never differ by more than 1s.
        if (dts_ - pts_ > 90000 || pts_ - dts_ > 90000) {
            srs_warn("ts: sync dts=%" PRId64 ", pts=%" PRId64, dts_, pts_);
        }
    }

    // 6B
    if (ESCR_flag_) {
        stream->skip(6);
        srs_warn("ts: demux PES, ignore the escr.");
    }

    // 3B
    if (ES_rate_flag_) {
        stream->skip(3);
        srs_warn("ts: demux PES, ignore the ES_rate.");
    }

    // 1B
    if (DSM_trick_mode_flag_) {
        stream->skip(1);
        srs_warn("ts: demux PES, ignore the DSM_trick_mode.");
    }

    // 1B
    if (additional_copy_info_flag_) {
        stream->skip(1);
        srs_warn("ts: demux PES, ignore the additional_copy_info.");
    }

    // 2B
    if (PES_CRC_flag_) {
        stream->skip(2);
        srs_warn("ts: demux PES, ignore the PES_CRC.");
    }

    // 1B
    if (PES_extension_flag_) {
        int8_t efv = PES_extension_flag_2_ & 0x01;
        efv |= (PES_private_data_flag_ << 7) & 0x80;
        efv |= (pack_header_field_flag_ << 6) & 0x40;
        efv |= (program_packet_sequence_counter_flag_ << 5) & 0x20;
        efv |= (P_STD_buffer_flag_ << 4) & 0x10;
        efv |= (const1_value0_ << 1) & 0xE0;
        stream->write_1bytes(efv);

        nb_required = 0;
        nb_required += PES_private_data_flag_ ? 16 : 0;
        nb_required += pack_header_field_flag_ ? 1 + pack_field_.size() : 0; // 1+x bytes.
        nb_required += program_packet_sequence_counter_flag_ ? 2 : 0;
        nb_required += P_STD_buffer_flag_ ? 2 : 0;
        nb_required += PES_extension_flag_2_ ? 1 + PES_extension_field_.size() : 0; // 1+x bytes.
        if (!stream->require(nb_required)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE ext payload");
        }
        stream->skip(nb_required);
        srs_warn("ts: demux PES, ignore the PES_extension.");
    }

    if (nb_stuffings_) {
        stream->skip(nb_stuffings_);
        srs_warn("ts: demux PES, ignore the stuffings.");
    }

    return err;
}

srs_error_t SrsMpegPES::decode_33bits_dts_pts(SrsBuffer *stream, int64_t *pv)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE dts/pts");
    }

    // --------------1B
    // 4bits const maybe '0001', '0010' or '0011'.
    // 3bits DTS/PTS [32..30]
    // 1bit const '1'
    int64_t dts_pts_30_32 = stream->read_1bytes();
    if ((dts_pts_30_32 & 0x01) != 0x01) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE dts/pts 30-32");
    }
    if (((dts_pts_30_32 >> 4) & 0x0f) == 0x00) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE dts/pts 30-32");
    }
    dts_pts_30_32 = (dts_pts_30_32 >> 1) & 0x07;

    // --------------2B
    // 15bits DTS/PTS [29..15]
    // 1bit const '1'
    int64_t dts_pts_15_29 = stream->read_2bytes();
    if ((dts_pts_15_29 & 0x01) != 0x01) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE dts/pts 15-29");
    }
    dts_pts_15_29 = (dts_pts_15_29 >> 1) & 0x7fff;

    // --------------2B
    // 15bits DTS/PTS [14..0]
    // 1bit const '1'
    int64_t dts_pts_0_14 = stream->read_2bytes();
    if ((dts_pts_0_14 & 0x01) != 0x01) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PSE dts/pts 0-14");
    }
    dts_pts_0_14 = (dts_pts_0_14 >> 1) & 0x7fff;

    int64_t v = 0x00;
    v |= (dts_pts_30_32 << 30) & 0x1c0000000LL;
    v |= (dts_pts_15_29 << 15) & 0x3fff8000LL;
    v |= dts_pts_0_14 & 0x7fff;
    *pv = v;

    return err;
}

srs_error_t SrsMpegPES::encode_33bits_dts_pts(SrsBuffer *stream, uint8_t fb, int64_t v)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: mux PSE dts/pts");
    }

    char *p = stream->data() + stream->pos();
    stream->skip(5);

    int32_t val = 0;

    val = int32_t(fb << 4 | (((v >> 30) & 0x07) << 1) | 1);
    *p++ = val;

    val = int32_t((((v >> 15) & 0x7fff) << 1) | 1);
    *p++ = (val >> 8);
    *p++ = val;

    val = int32_t((((v) & 0x7fff) << 1) | 1);
    *p++ = (val >> 8);
    *p++ = val;

    return err;
}

SrsTsPayloadPES::SrsTsPayloadPES(SrsTsPacket *p) : SrsTsPayload(p)
{
}

SrsTsPayloadPES::~SrsTsPayloadPES()
{
}

srs_error_t SrsTsPayloadPES::decode(SrsBuffer *stream, SrsTsMessage **ppmsg)
{
    srs_error_t err = srs_success;

    SrsTsChannel *channel = packet_->context_->get(packet_->pid_);
    if (!channel) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSE, "ts: demux PES no channel for pid=%#x", packet_->pid_);
    }

    SrsTsMessage *msg = channel->msg_;
    if (!msg) {
        msg = new SrsTsMessage(channel, packet_);
        channel->msg_ = msg;
    }

    // Kept before dumping: with PES_packet_length 0, the unit start of the first packet would
    // otherwise complete the fresh message.
    bool is_fresh_msg = msg->fresh();

    // A message must start with payload_unit_start_indicator 1.
    if (is_fresh_msg && !packet_->payload_unit_start_indicator_) {
        srs_warn("ts: PES fresh packet length=%d, us=%d, cc=%d",
                 msg->PES_packet_length_, packet_->payload_unit_start_indicator_, packet_->continuity_counter_);

        stream->skip(stream->size() - stream->pos());
        srs_freep(msg);
        channel->msg_ = NULL;
        return err;
    }

    if (!is_fresh_msg && msg->PES_packet_length_ > 0 && !msg->completed(packet_->payload_unit_start_indicator_) && packet_->payload_unit_start_indicator_) {
        srs_warn("ts: ignore PES packet length=%d, payload=%d, us=%d, cc=%d",
                 msg->PES_packet_length_, msg->payload_->length(), packet_->payload_unit_start_indicator_, packet_->continuity_counter_);

        // Parse this packet again, as a new message.
        stream->skip(stream->pos() * -1);
        srs_freep(msg);
        channel->msg_ = NULL;
        return err;
    }

    if (!is_fresh_msg) {
        // A late or duplicate packet, which is dropped. The 4-bit counter wraps, hence the + 1.
        if (msg->continuity_counter_ >= packet_->continuity_counter_ && ((msg->continuity_counter_ + 1) & 0x0f) > packet_->continuity_counter_) {
            srs_warn("ts: drop PES %dB for duplicated cc=%#x", msg->continuity_counter_);
            stream->skip(stream->size() - stream->pos());
            return err;
        }

        // A packet is lost, so the partial message is dropped.
        if (((msg->continuity_counter_ + 1) & 0x0f) != packet_->continuity_counter_) {
            srs_warn("ts: ignore continuity must be continous, msg=%#x, packet=%#x", msg->continuity_counter_, packet_->continuity_counter_);

            // Parse this packet again, as a new message.
            stream->skip(stream->pos() * -1);
            srs_freep(msg);
            channel->msg_ = NULL;
            return err;
        }
    }
    msg->continuity_counter_ = packet_->continuity_counter_;

    // With PES_packet_length 0, the next unit start completes the message.
    if (!is_fresh_msg && msg->completed(packet_->payload_unit_start_indicator_)) {
        // The packet that started the message is freed by now, so reference this one, which lives while the
        // caller handles the message.
        msg->packet_ = packet_;
        *ppmsg = msg;
        channel->msg_ = NULL;

        // Parse this packet again, as the next message.
        stream->skip(stream->pos() * -1);
        return err;
    }

    if (!packet_->payload_unit_start_indicator_) {
        if ((err = msg->dump(stream, &pes_.nb_bytes_)) != srs_success) {
            return srs_error_wrap(err, "ts: pes dump");
        }
    }

    if (packet_->payload_unit_start_indicator_) {
        if ((err = pes_.decode(stream)) != srs_success) {
            return srs_error_wrap(err, "header");
        }

        msg->sid_ = (SrsTsPESStreamId)pes_.stream_id_;
        if (pes_.PTS_DTS_flags_ == 0x02 || pes_.PTS_DTS_flags_ == 0x03) {
            msg->dts_ = pes_.dts_;
            msg->pts_ = pes_.pts_;
        }
        if (pes_.has_payload_) {
            msg->PES_packet_length_ = pes_.nb_payload_;

            if ((err = msg->dump(stream, &pes_.nb_bytes_)) != srs_success) {
                return srs_error_wrap(err, "dump pes");
            }
        }
    }

    // With PES_packet_length 0, the unit start of the first packet does not complete the message.
    if (is_fresh_msg && msg->PES_packet_length_ == 0) {
        return err;
    }

    if (msg->completed(packet_->payload_unit_start_indicator_)) {
        msg->packet_ = packet_;
        *ppmsg = msg;
        channel->msg_ = NULL;
        srs_info("ts: reap msg for completed.");
    }

    return err;
}

int SrsTsPayloadPES::size()
{
    return pes_.size();
}

srs_error_t SrsTsPayloadPES::encode(SrsBuffer *stream)
{
    return pes_.encode(stream);
}

SrsTsPayloadPSI::SrsTsPayloadPSI(SrsTsPacket *p) : SrsTsPayload(p)
{
    pointer_field = 0;
    const0_value = 0;
    const1_value = 3;
    CRC_32 = 0;
    section_length = 0;
    section_syntax_indicator = 0;
    table_id = SrsTsPsiIdPas;
}

SrsTsPayloadPSI::~SrsTsPayloadPSI()
{
}

srs_error_t SrsTsPayloadPSI::decode(SrsBuffer *stream, SrsTsMessage ** /*ppmsg*/)
{
    srs_error_t err = srs_success;

    if (packet_->payload_unit_start_indicator_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: demux PSI");
        }
        pointer_field = stream->read_1bytes();
    }

    // For the CRC32.
    char *ppat = stream->data() + stream->pos();
    int pat_pos = stream->pos();

    if (!stream->require(3)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: demux PSI");
    }
    table_id = (SrsTsPsiId)stream->read_1bytes();

    int16_t slv = stream->read_2bytes();

    section_syntax_indicator = (slv >> 15) & 0x01;
    const0_value = (slv >> 14) & 0x01;
    const1_value = (slv >> 12) & 0x03;
    section_length = slv & 0x0FFF;

    if (section_length == 0) {
        srs_warn("ts: demux PAT ignore empty section");
        return err;
    }

    if (!stream->require(section_length)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: demux PSI section");
    }

    if ((err = psi_decode(stream)) != srs_success) {
        return srs_error_wrap(err, "demux PSI");
    }

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: demux PSI crc32");
    }
    CRC_32 = stream->read_4bytes();

    int32_t crc32 = srs_crc32_mpegts(ppat, stream->pos() - pat_pos - 4);
    if (crc32 != CRC_32) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: verify PSI crc32");
    }

    if (!stream->empty()) {
        int nb_stuffings = stream->size() - stream->pos();
        char *stuffing = stream->data() + stream->pos();

        // Stuffing bytes should be 0xff.
        // TODO: FIXME: maybe need to remove the following.
        for (int i = 0; i < nb_stuffings; i++) {
            if ((uint8_t)stuffing[i] != 0xff) {
                srs_warn("ts: stuff is not 0xff, actual=%#x", stuffing[i]);
                break;
            }
        }

        stream->skip(nb_stuffings);
    }

    return err;
}

int SrsTsPayloadPSI::size()
{
    int sz = 0;

    section_length = psi_size() + 4;

    sz += packet_->payload_unit_start_indicator_ ? 1 : 0;
    sz += 3;
    sz += section_length;

    return sz;
}

srs_error_t SrsTsPayloadPSI::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (packet_->payload_unit_start_indicator_) {
        if (!stream->require(1)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: mux PSI");
        }
        stream->write_1bytes(pointer_field);
    }

    // For the CRC32.
    char *ppat = stream->data() + stream->pos();
    int pat_pos = stream->pos();

    if (!stream->require(3)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: mux PSI");
    }
    stream->write_1bytes(table_id);

    int16_t slv = section_length & 0x0FFF;
    slv |= (section_syntax_indicator << 15) & 0x8000;
    slv |= (const0_value << 14) & 0x4000;
    slv |= (const1_value << 12) & 0x3000;
    stream->write_2bytes(slv);

    if (section_length == 0) {
        srs_warn("ts: mux PAT ignore empty section");
        return err;
    }

    if (!stream->require(section_length)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: mux PSI section");
    }

    if ((err = psi_encode(stream)) != srs_success) {
        return srs_error_wrap(err, "mux PSI");
    }

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PSI, "ts: mux PSI crc32");
    }
    CRC_32 = srs_crc32_mpegts(ppat, stream->pos() - pat_pos);
    stream->write_4bytes(CRC_32);

    return err;
}

SrsTsPayloadPATProgram::SrsTsPayloadPATProgram(int16_t n, int16_t p)
{
    number = n;
    pid = p;
    const1_value = 0x07;
}

SrsTsPayloadPATProgram::~SrsTsPayloadPATProgram()
{
}

srs_error_t SrsTsPayloadPATProgram::decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PAT, "ts: demux PAT");
    }

    int tmpv = stream->read_4bytes();
    number = (int16_t)((tmpv >> 16) & 0xFFFF);
    const1_value = (int16_t)((tmpv >> 13) & 0x07);
    pid = (int16_t)(tmpv & 0x1FFF);

    return err;
}

int SrsTsPayloadPATProgram::size()
{
    return 4;
}

srs_error_t SrsTsPayloadPATProgram::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(4)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PAT, "ts: mux PAT");
    }

    int tmpv = pid & 0x1FFF;
    tmpv |= (number << 16) & 0xFFFF0000;
    tmpv |= (const1_value << 13) & 0xE000;
    stream->write_4bytes(tmpv);

    return err;
}

SrsTsPayloadPAT::SrsTsPayloadPAT(SrsTsPacket *p) : SrsTsPayloadPSI(p)
{
    transport_stream_id = 0;
    const3_value = 3;
    version_number = 0;
    current_next_indicator = 0;
    section_number = 0;
    last_section_number = 0;
}

SrsTsPayloadPAT::~SrsTsPayloadPAT()
{
    std::vector<SrsTsPayloadPATProgram *>::iterator it;
    for (it = programs.begin(); it != programs.end(); ++it) {
        SrsTsPayloadPATProgram *program = *it;
        srs_freep(program);
    }
    programs.clear();
}

srs_error_t SrsTsPayloadPAT::psi_decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PAT, "ts: demux PAT");
    }

    int pos = stream->pos();

    transport_stream_id = stream->read_2bytes();

    int8_t cniv = stream->read_1bytes();

    const3_value = (cniv >> 6) & 0x03;
    version_number = (cniv >> 1) & 0x1F;
    current_next_indicator = cniv & 0x01;

    // TODO: FIXME: check the indicator.

    section_number = stream->read_1bytes();
    last_section_number = stream->read_1bytes();

    int program_bytes = section_length - 4 - (stream->pos() - pos);
    for (int i = 0; i < program_bytes; i += 4) {
        SrsTsPayloadPATProgram *program = new SrsTsPayloadPATProgram();

        if ((err = program->decode(stream)) != srs_success) {
            return srs_error_wrap(err, "demux PAT program");
        }

        packet_->context_->set(program->pid, SrsTsPidApplyPMT);

        programs.push_back(program);
    }

    packet_->context_->set(packet_->pid_, SrsTsPidApplyPAT);
    packet_->context_->on_pmt_parsed();

    return err;
}

int SrsTsPayloadPAT::psi_size()
{
    int sz = 5;
    for (int i = 0; i < (int)programs.size(); i++) {
        SrsTsPayloadPATProgram *program = programs.at(i);
        sz += program->size();
    }
    return sz;
}

srs_error_t SrsTsPayloadPAT::psi_encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PAT, "ts: mux PAT");
    }

    stream->write_2bytes(transport_stream_id);

    int8_t cniv = current_next_indicator & 0x01;
    cniv |= (version_number << 1) & 0x3E;
    cniv |= (const1_value << 6) & 0xC0;
    stream->write_1bytes(cniv);

    stream->write_1bytes(section_number);
    stream->write_1bytes(last_section_number);

    for (int i = 0; i < (int)programs.size(); i++) {
        SrsTsPayloadPATProgram *program = programs.at(i);
        if ((err = program->encode(stream)) != srs_success) {
            return srs_error_wrap(err, "mux PAT program");
        }

        packet_->context_->set(program->pid, SrsTsPidApplyPMT);
    }

    packet_->context_->set(packet_->pid_, SrsTsPidApplyPAT);

    return err;
}

SrsTsPayloadPMTESInfo::SrsTsPayloadPMTESInfo(SrsTsStream st, int16_t epid)
{
    stream_type = st;
    elementary_PID = epid;

    const1_value0 = 7;
    const1_value1 = 0x0f;
}

SrsTsPayloadPMTESInfo::~SrsTsPayloadPMTESInfo()
{
}

srs_error_t SrsTsPayloadPMTESInfo::decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: demux PMT");
    }

    stream_type = (SrsTsStream)stream->read_1bytes();

    int16_t epv = stream->read_2bytes();
    const1_value0 = (epv >> 13) & 0x07;
    elementary_PID = epv & 0x1FFF;

    int16_t eilv = stream->read_2bytes();
    const1_value1 = (eilv >> 12) & 0x0f;
    // The first 2 bits are '00'.
    int16_t ES_info_length = eilv & 0x0FFF;

    if (ES_info_length > 0) {
        if (!stream->require(ES_info_length)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: demux PMT ES_info");
        }
        ES_info.resize(ES_info_length);
        stream->read_bytes(&ES_info[0], ES_info_length);
    }

    return err;
}

int SrsTsPayloadPMTESInfo::size()
{
    return 5 + (int)ES_info.size();
}

srs_error_t SrsTsPayloadPMTESInfo::encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(5)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: mux PMT");
    }

    stream->write_1bytes(stream_type);

    int16_t epv = elementary_PID & 0x1FFF;
    epv |= (const1_value0 << 13) & 0xE000;
    stream->write_2bytes(epv);

    int16_t eilv = ES_info.size() & 0x0FFF;
    eilv |= (const1_value1 << 12) & 0xF000;
    stream->write_2bytes(eilv);

    if (!ES_info.empty()) {
        if (!stream->require((int)ES_info.size())) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: mux PMT ES_info");
        }
        stream->write_bytes(&ES_info[0], (int)ES_info.size());
    }

    return err;
}

SrsTsPayloadPMT::SrsTsPayloadPMT(SrsTsPacket *p) : SrsTsPayloadPSI(p)
{
    const1_value0 = 3;
    const1_value1 = 7;
    const1_value2 = 0x0f;
    PCR_PID = 0;
    last_section_number = 0;
    program_number = 0;
    version_number = 0;
    current_next_indicator = 0;
    section_number = 0;
}

SrsTsPayloadPMT::~SrsTsPayloadPMT()
{
    std::vector<SrsTsPayloadPMTESInfo *>::iterator it;
    for (it = infos.begin(); it != infos.end(); ++it) {
        SrsTsPayloadPMTESInfo *info = *it;
        srs_freep(info);
    }
    infos.clear();
}

srs_error_t SrsTsPayloadPMT::psi_decode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(9)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: demux PMT");
    }

    program_number = stream->read_2bytes();

    int8_t cniv = stream->read_1bytes();

    const1_value0 = (cniv >> 6) & 0x03;
    version_number = (cniv >> 1) & 0x1F;
    current_next_indicator = cniv & 0x01;

    section_number = stream->read_1bytes();

    last_section_number = stream->read_1bytes();

    int16_t ppv = stream->read_2bytes();
    const1_value1 = (ppv >> 13) & 0x07;
    PCR_PID = ppv & 0x1FFF;

    int16_t pilv = stream->read_2bytes();
    const1_value2 = (pilv >> 12) & 0x0F;
    // The first 2 bits are '00'.
    uint16_t program_info_length = pilv & 0xFFF;

    if (program_info_length > 0) {
        if (!stream->require(program_info_length)) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: demux PMT program info");
        }

        program_info_desc.resize(program_info_length);
        stream->read_bytes(&program_info_desc[0], program_info_length);
    }

    // [section_length] - 4(CRC) - 9B - [program_info_length]
    int ES_EOF_pos = stream->pos() + section_length - 4 - 9 - program_info_length;
    while (stream->pos() < ES_EOF_pos) {
        SrsTsPayloadPMTESInfo *info = new SrsTsPayloadPMTESInfo();
        infos.push_back(info);

        if ((err = info->decode(stream)) != srs_success) {
            return srs_error_wrap(err, "demux PMT program info");
        }

        switch (info->stream_type) {
        case SrsTsStreamVideoH264:
        case SrsTsStreamVideoHEVC:
        case SrsTsStreamVideoMpeg4:
            packet_->context_->set(info->elementary_PID, SrsTsPidApplyVideo, info->stream_type);
            break;
        case SrsTsStreamAudioAAC:
        case SrsTsStreamAudioAC3:
        case SrsTsStreamAudioDTS:
        case SrsTsStreamAudioMp3:
            packet_->context_->set(info->elementary_PID, SrsTsPidApplyAudio, info->stream_type);
            break;
        default:
            srs_warn("ts: drop pid=%#x, stream=%#x", info->elementary_PID, info->stream_type);
            break;
        }
    }

    packet_->context_->set(packet_->pid_, SrsTsPidApplyPMT);

    return err;
}

int SrsTsPayloadPMT::psi_size()
{
    int sz = 9;
    sz += program_info_desc.size();
    for (int i = 0; i < (int)infos.size(); i++) {
        SrsTsPayloadPMTESInfo *info = infos.at(i);
        sz += info->size();
    }
    return sz;
}

srs_error_t SrsTsPayloadPMT::psi_encode(SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    if (!stream->require(9)) {
        return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: mux PMT");
    }

    stream->write_2bytes(program_number);

    int8_t cniv = current_next_indicator & 0x01;
    cniv |= (const1_value0 << 6) & 0xC0;
    cniv |= (version_number << 1) & 0xFE;
    stream->write_1bytes(cniv);

    stream->write_1bytes(section_number);

    stream->write_1bytes(last_section_number);

    int16_t ppv = PCR_PID & 0x1FFF;
    ppv |= (const1_value1 << 13) & 0xE000;
    stream->write_2bytes(ppv);

    int16_t pilv = program_info_desc.size() & 0xFFF;
    pilv |= (const1_value2 << 12) & 0xF000;
    stream->write_2bytes(pilv);

    if (!program_info_desc.empty()) {
        if (!stream->require((int)program_info_desc.size())) {
            return srs_error_new(ERROR_STREAM_CASTER_TS_PMT, "ts: mux PMT program info");
        }

        stream->write_bytes(&program_info_desc[0], (int)program_info_desc.size());
    }

    for (int i = 0; i < (int)infos.size(); i++) {
        SrsTsPayloadPMTESInfo *info = infos.at(i);
        if ((err = info->encode(stream)) != srs_success) {
            return srs_error_wrap(err, "mux PMT program info");
        }

        switch (info->stream_type) {
        case SrsTsStreamVideoH264:
        case SrsTsStreamVideoHEVC:
        case SrsTsStreamVideoMpeg4:
            packet_->context_->set(info->elementary_PID, SrsTsPidApplyVideo, info->stream_type);
            break;
        case SrsTsStreamAudioAAC:
        case SrsTsStreamAudioAC3:
        case SrsTsStreamAudioDTS:
        case SrsTsStreamAudioMp3:
            packet_->context_->set(info->elementary_PID, SrsTsPidApplyAudio, info->stream_type);
            break;
        default:
            srs_warn("ts: drop pid=%#x, stream=%#x", info->elementary_PID, info->stream_type);
            break;
        }
    }

    packet_->context_->set(packet_->pid_, SrsTsPidApplyPMT);

    return err;
}

ISrsTsContextWriter::ISrsTsContextWriter()
{
}

ISrsTsContextWriter::~ISrsTsContextWriter()
{
}

SrsTsContextWriter::SrsTsContextWriter(ISrsStreamWriter *w, ISrsTsContext *c, SrsAudioCodecId ac, SrsVideoCodecId vc)
{
    writer_ = w;
    context_ = c;

    acodec_ = ac;
    vcodec_ = vc;
}

SrsTsContextWriter::~SrsTsContextWriter()
{
}

srs_error_t SrsTsContextWriter::write_audio(SrsTsMessage *audio)
{
    srs_error_t err = srs_success;

    srs_info("hls: write audio codec=%d/%d, pts=%" PRId64 ", dts=%" PRId64 ", size=%d",
             acodec_, vcodec_, audio->pts, audio->dts, audio->PES_packet_length);

    if ((err = context_->encode(writer_, audio, vcodec_, acodec_)) != srs_success) {
        return srs_error_wrap(err, "ts: write audio");
    }
    srs_info("hls encode audio ok");

    return err;
}

srs_error_t SrsTsContextWriter::write_video(SrsTsMessage *video)
{
    srs_error_t err = srs_success;

    srs_info("hls: write video codec=%d/%d, pts=%" PRId64 ", dts=%" PRId64 ", size=%d",
             acodec_, vcodec_, video->pts, video->dts, video->PES_packet_length);

    if ((err = context_->encode(writer_, video, vcodec_, acodec_)) != srs_success) {
        return srs_error_wrap(err, "ts: write video");
    }
    srs_info("hls encode video ok");

    return err;
}

SrsVideoCodecId SrsTsContextWriter::vcodec()
{
    return vcodec_;
}

void SrsTsContextWriter::set_vcodec(SrsVideoCodecId v)
{
    vcodec_ = v;
}

SrsAudioCodecId SrsTsContextWriter::acodec()
{
    return acodec_;
}

void SrsTsContextWriter::set_acodec(SrsAudioCodecId v)
{
    acodec_ = v;
}

SrsEncFileWriter::SrsEncFileWriter()
{
    memset(iv, 0, 16);

    buf = new char[HLS_AES_ENCRYPT_BLOCK_LENGTH];
    memset(buf, 0, HLS_AES_ENCRYPT_BLOCK_LENGTH);

    nb_buf = 0;
    key = (unsigned char *)new AES_KEY();
}

SrsEncFileWriter::~SrsEncFileWriter()
{
    srs_freepa(buf);

    AES_KEY *k = (AES_KEY *)key;
    srs_freep(k);
}

srs_error_t SrsEncFileWriter::write(void *data, size_t count, ssize_t *pnwrite)
{
    srs_error_t err = srs_success;

    srs_assert(count == SRS_TS_PACKET_SIZE);

    if (nb_buf < HLS_AES_ENCRYPT_BLOCK_LENGTH) {
        memcpy(buf + nb_buf, (char *)data, SRS_TS_PACKET_SIZE);
        nb_buf += SRS_TS_PACKET_SIZE;
    }

    if (nb_buf == HLS_AES_ENCRYPT_BLOCK_LENGTH) {
        nb_buf = 0;

        SrsUniquePtr<char[]> cipher(new char[HLS_AES_ENCRYPT_BLOCK_LENGTH]);

        AES_KEY *k = (AES_KEY *)key;
        AES_cbc_encrypt((unsigned char *)buf, (unsigned char *)cipher.get(), HLS_AES_ENCRYPT_BLOCK_LENGTH, k, iv, AES_ENCRYPT);

        if ((err = SrsFileWriter::write(cipher.get(), HLS_AES_ENCRYPT_BLOCK_LENGTH, pnwrite)) != srs_success) {
            return srs_error_wrap(err, "write cipher");
        }
    }

    return err;
}

srs_error_t SrsEncFileWriter::config_cipher(unsigned char *key, unsigned char *iv)
{
    srs_error_t err = srs_success;

    memcpy(this->iv, iv, 16);

    AES_KEY *k = (AES_KEY *)this->key;
    if (AES_set_encrypt_key(key, 16 * 8, k)) {
        return srs_error_new(ERROR_SYSTEM_FILE_WRITE, "set aes key failed");
    }

    return err;
}

void SrsEncFileWriter::close()
{
    // PKCS#7 pads every segment, with 1 to 16 bytes: a segment whose data is
    // whole AES blocks, as when write() has just flushed its 4 packets, or
    // has no data, gets a block of 16 padding bytes.
    if (is_open()) {
        int nb_padding = 16 - (nb_buf % 16);
        memset(buf + nb_buf, nb_padding, nb_padding);

        SrsUniquePtr<char[]> cipher(new char[nb_buf + nb_padding]);

        AES_KEY *k = (AES_KEY *)key;
        AES_cbc_encrypt((unsigned char *)buf, (unsigned char *)cipher.get(), nb_buf + nb_padding, k, iv, AES_ENCRYPT);

        srs_error_t err = srs_success;
        if ((err = SrsFileWriter::write(cipher.get(), nb_buf + nb_padding, NULL)) != srs_success) {
            srs_warn("ignore err %s", srs_error_desc(err).c_str());
            srs_freep(err);
        }

        nb_buf = 0;
    }

    SrsFileWriter::close();
}

ISrsTsMessageCache::ISrsTsMessageCache()
{
}

ISrsTsMessageCache::~ISrsTsMessageCache()
{
}

SrsTsMessageCache::SrsTsMessageCache()
{
    audio_ = NULL;
    video_ = NULL;
}

SrsTsMessageCache::~SrsTsMessageCache()
{
    srs_freep(audio_);
    srs_freep(video_);
}

srs_error_t SrsTsMessageCache::cache_audio(SrsParsedAudioPacket *frame, int64_t dts)
{
    srs_error_t err = srs_success;

    if (!audio_) {
        audio_ = new SrsTsMessage();
        audio_->write_pcr_ = false;
        audio_->dts_ = audio_->pts_ = audio_->start_pts_ = dts;
    }

    // TODO: FIXME: refine code.
    // audio->dts = dts;
    // audio->pts = audio->dts;
    audio_->sid_ = SrsTsPESStreamIdAudioCommon;

    SrsAudioCodecConfig *acodec = frame->acodec();
    srs_assert(acodec->id_ == SrsAudioCodecIdAAC || acodec->id_ == SrsAudioCodecIdMP3);

    if (acodec->id_ == SrsAudioCodecIdAAC) {
        if ((err = do_cache_aac(frame)) != srs_success) {
            return srs_error_wrap(err, "ts: cache aac");
        }
    } else {
        if ((err = do_cache_mp3(frame)) != srs_success) {
            return srs_error_wrap(err, "ts: cache mp3");
        }
    }

    return err;
}

srs_error_t SrsTsMessageCache::cache_video(SrsParsedVideoPacket *frame, int64_t dts)
{
    srs_error_t err = srs_success;

    if (!video_) {
        video_ = new SrsTsMessage();
        video_->write_pcr_ = (frame->frame_type_ == SrsVideoAvcFrameTypeKeyFrame);
        video_->start_pts_ = dts;
    }

    video_->dts_ = dts;
    video_->pts_ = video_->dts_ + frame->cts_ * 90;
    video_->sid_ = SrsTsPESStreamIdVideoCommon;

    if (frame && frame->vcodec()->id_ == SrsVideoCodecIdHEVC) {
        return do_cache_hevc(frame);
    }

    if ((err = do_cache_avc(frame)) != srs_success) {
        return srs_error_wrap(err, "ts: cache avc");
    }

    return err;
}

SrsTsMessage *SrsTsMessageCache::audio()
{
    return audio_;
}

void SrsTsMessageCache::set_audio(SrsTsMessage *msg)
{
    audio_ = msg;
}

SrsTsMessage *SrsTsMessageCache::video()
{
    return video_;
}

void SrsTsMessageCache::set_video(SrsTsMessage *msg)
{
    video_ = msg;
}

srs_error_t SrsTsMessageCache::do_cache_mp3(SrsParsedAudioPacket *frame)
{
    srs_error_t err = srs_success;

    // TODO: FIXME: implements the ts jitter.
    for (int i = 0; i < frame->nb_samples_; i++) {
        SrsNaluSample *sample = &frame->samples_[i];
        audio_->payload_->append(sample->bytes_, sample->size_);
    }

    return err;
}

srs_error_t SrsTsMessageCache::do_cache_aac(SrsParsedAudioPacket *frame)
{
    srs_error_t err = srs_success;

    SrsAudioCodecConfig *codec = frame->acodec();
    srs_assert(codec);

    for (int i = 0; i < frame->nb_samples_; i++) {
        SrsNaluSample *sample = &frame->samples_[i];
        int32_t size = sample->size_;

        if (!sample->bytes_ || size <= 0 || size > 0x1fff) {
            return srs_error_new(ERROR_HLS_AAC_FRAME_LENGTH, "ts: invalid aac frame length=%d", size);
        }

        int32_t frame_length = size + 7;

        // 6.2 Audio Data Transport Stream, ADTS
        // in ISO_IEC_13818-7-AAC-2004.pdf, page 26.
        // A fixed 7-byte header, without CRC.
        uint8_t adts_header[7] = {0xff, 0xf9, 0x00, 0x00, 0x00, 0x0f, 0xfc};
        /*
         // adts_fixed_header
         // 2B, 16bits
         int16_t syncword; //12bits, '1111 1111 1111'
         int8_t ID; //1bit, '1'
         int8_t layer; //2bits, '00'
         int8_t protection_absent; //1bit, can be '1'
         // 12bits
         int8_t profile; //2bit, 7.1 Profiles, page 40
         TSAacSampleFrequency sampling_frequency_index; //4bits, Table 35, page 46
         int8_t private_bit; //1bit, can be '0'
         int8_t channel_configuration; //3bits, Table 8
         int8_t original_or_copy; //1bit, can be '0'
         int8_t home; //1bit, can be '0'

         // adts_variable_header
         // 28bits
         int8_t copyright_identification_bit; //1bit, can be '0'
         int8_t copyright_identification_start; //1bit, can be '0'
         int16_t frame_length; //13bits
         int16_t adts_buffer_fullness; //11bits, 7FF signals that the bitstream is a variable rate bitstream.
         int8_t number_of_raw_data_blocks_in_frame; //2bits, 0 indicating 1 raw_data_block()
         */
        // profile, 2bits
        SrsAacProfile aac_profile = srs_aac_rtmp2ts(codec->aac_object_);
        adts_header[2] = (aac_profile << 6) & 0xc0;
        // sampling_frequency_index 4bits
        adts_header[2] |= (codec->aac_sample_rate_ << 2) & 0x3c;
        // channel_configuration 3bits
        adts_header[2] |= (codec->aac_channels_ >> 2) & 0x01;
        adts_header[3] = (codec->aac_channels_ << 6) & 0xc0;
        // frame_length 13bits
        adts_header[3] |= (frame_length >> 11) & 0x03;
        adts_header[4] = (frame_length >> 3) & 0xff;
        adts_header[5] = ((frame_length << 5) & 0xe0);
        // adts_buffer_fullness; //11bits
        adts_header[5] |= 0x1f;

        audio_->payload_->append((const char *)adts_header, sizeof(adts_header));
        audio_->payload_->append(sample->bytes_, sample->size_);
    }

    return err;
}

void srs_avc_insert_aud(SrsSimpleStream *payload, bool aud_inserted)
{
    // AnnexB, ISO_IEC_14496-10-AVC-2012.pdf, page 324: each NALU follows a 4-byte start code
    // 00 00 00 01 or a 3-byte one 00 00 01.
    /**
     * The first ts message of the Apple sample:
     *      annexb 4B header, 2B aud(nal_unit_type:9)(0x09 0xf0)(AUD)
     *      annexb 4B header, 19B sps(nal_unit_type:7)(SPS)
     *      annexb 3B header, 4B pps(nal_unit_type:8)(PPS)
     *      annexb 3B header, 12B nalu(nal_unit_type:6)(SEI)
     *      annexb 3B header, 21B nalu(nal_unit_type:6)(SEI)
     *      annexb 3B header, 2762B nalu(nal_unit_type:5)(IDR)
     *      annexb 3B header, 3535B nalu(nal_unit_type:5)(IDR)
     * The second ts message of the Apple sample:
     *      annexb 4B header, 2B aud(nal_unit_type:9)(0x09 0xf0)(AUD)
     *      annexb 3B header, 21B nalu(nal_unit_type:6)(SEI)
     *      annexb 3B header, 379B nalu(nal_unit_type:1)(non-IDR,P/B)
     *      annexb 3B header, 406B nalu(nal_unit_type:1)(non-IDR,P/B)
     * @remark The order follows the Apple sample http://ossrs.net/apple-sample/bipbopall.m3u8
     */
    static uint8_t fresh_nalu_header[] = {0x00, 0x00, 0x00, 0x01};
    static uint8_t cont_nalu_header[] = {0x00, 0x00, 0x01};

    if (!aud_inserted) {
        aud_inserted = true;
        payload->append((const char *)fresh_nalu_header, 4);
    } else {
        payload->append((const char *)cont_nalu_header, 3);
    }
}

srs_error_t SrsTsMessageCache::do_cache_avc(SrsParsedVideoPacket *frame)
{
    srs_error_t err = srs_success;

    bool aud_inserted = false;

    if (!frame->has_aud_) {
        // 7.3.2.4 Access unit delimiter RBSP syntax
        // ISO_IEC_14496-10-AVC-2012.pdf, page 66.
        // 7.4.2.4 Access unit delimiter RBSP semantics
        // ISO_IEC_14496-10-AVC-2012.pdf, page 102.
        // Table 7-6 slice_type, ISO_IEC_14496-10-AVC-2012.pdf, page 105.
        // 0xf0 sets primary_pic_type u(3) to 7, which allows every slice_type, 0 to 9.
        static uint8_t default_aud_nalu[] = {0x09, 0xf0};
        srs_avc_insert_aud(video_->payload_, aud_inserted);
        video_->payload_->append((const char *)default_aud_nalu, 2);
    }

    SrsVideoCodecConfig *codec = frame->vcodec();
    srs_assert(codec);

    bool is_sps_pps_appended = false;

    for (int i = 0; i < frame->nb_samples_; i++) {
        SrsNaluSample *sample = &frame->samples_[i];
        int32_t size = sample->size_;

        if (!sample->bytes_ || size <= 0) {
            return srs_error_new(ERROR_HLS_AVC_SAMPLE_SIZE, "ts: invalid avc sample length=%d", size);
        }

        // 5bits, 7.3.1 NAL unit syntax,
        // ISO_IEC_14496-10-AVC-2012.pdf, page 83.
        SrsAvcNaluType nal_unit_type = (SrsAvcNaluType)(sample->bytes_[0] & 0x1f);

        // The SPS and PPS come from the sequence header, usually the first FLV packet.
        if (nal_unit_type == SrsAvcNaluTypeIDR && !frame->has_sps_pps_ && !is_sps_pps_appended) {
            if (!codec->sequenceParameterSetNALUnit_.empty()) {
                srs_avc_insert_aud(video_->payload_, aud_inserted);
                video_->payload_->append(&codec->sequenceParameterSetNALUnit_[0], (int)codec->sequenceParameterSetNALUnit_.size());
            }
            if (!codec->pictureParameterSetNALUnit_.empty()) {
                srs_avc_insert_aud(video_->payload_, aud_inserted);
                video_->payload_->append(&codec->pictureParameterSetNALUnit_[0], (int)codec->pictureParameterSetNALUnit_.size());
            }
            is_sps_pps_appended = true;
        }

        srs_avc_insert_aud(video_->payload_, aud_inserted);
        video_->payload_->append(sample->bytes_, sample->size_);
    }

    return err;
}

srs_error_t SrsTsMessageCache::do_cache_hevc(SrsParsedVideoPacket *frame)
{
    srs_error_t err = srs_success;

    bool aud_inserted = false;

    SrsVideoCodecConfig *codec = frame->vcodec();
    srs_assert(codec);

    bool is_sps_pps_appended = false;

    for (int i = 0; i < frame->nb_samples_; i++) {
        SrsNaluSample *sample = &frame->samples_[i];
        int32_t size = sample->size_;

        if (!sample->bytes_ || size <= 0) {
            return srs_error_new(ERROR_HLS_AVC_SAMPLE_SIZE, "ts: invalid avc sample length=%d", size);
        }

        SrsHevcNaluType nalu_type = (SrsHevcNaluType)SrsHevcNaluTypeParse(sample->bytes_[0]);
        if (SrsIsIRAP(nalu_type) && !frame->has_sps_pps_ && !is_sps_pps_appended) {
            for (size_t i = 0; i < codec->hevc_dec_conf_record_.nalu_vec_.size(); i++) {
                const SrsHevcHvccNalu &nalu = codec->hevc_dec_conf_record_.nalu_vec_[i];
                if (nalu.num_nalus_ <= 0 || nalu.nal_data_vec_.empty() || nalu.nal_data_vec_[0].nal_unit_data_.empty())
                    continue;

                srs_avc_insert_aud(video_->payload_, aud_inserted);
                const SrsHevcNalData &data = nalu.nal_data_vec_.at(0);
                video_->payload_->append((char *)&data.nal_unit_data_[0], (int)data.nal_unit_data_.size());
                is_sps_pps_appended = true;
            }
        }

        srs_avc_insert_aud(video_->payload_, aud_inserted);
        video_->payload_->append(sample->bytes_, sample->size_);
    }

    return err;
}

ISrsTsTransmuxer::ISrsTsTransmuxer()
{
}

ISrsTsTransmuxer::~ISrsTsTransmuxer()
{
}

SrsTsTransmuxer::SrsTsTransmuxer()
{
    writer_ = NULL;
    SrsFormat *format = new SrsFormat();
    // The TS muxer needs no SPS details, and the source already parsed the SPS as its vhost's parse_sps says, so a
    // stream the source took with parse_sps off is not refused here.
    format->avc_parse_sps_ = false;
    format_ = format;
    tsmc_ = new SrsTsMessageCache();
    context_ = new SrsTsContext();
    tscw_ = NULL;
    has_audio_ = has_video_ = true;
    guess_has_av_ = true;
}

SrsTsTransmuxer::~SrsTsTransmuxer()
{
    srs_freep(format_);
    srs_freep(tsmc_);
    srs_freep(tscw_);
    srs_freep(context_);
}

void SrsTsTransmuxer::set_has_audio(bool v)
{
    has_audio_ = v;

    if (tscw_ != NULL && !v) {
        tscw_->set_acodec(SrsAudioCodecIdForbidden);
    }
}

void SrsTsTransmuxer::set_has_video(bool v)
{
    has_video_ = v;

    if (tscw_ != NULL && !v) {
        tscw_->set_vcodec(SrsVideoCodecIdForbidden);
    }
}

void SrsTsTransmuxer::set_guess_has_av(bool v)
{
    guess_has_av_ = v;
    if (tscw_ != NULL && v) {
        tscw_->set_acodec(SrsAudioCodecIdForbidden);
        tscw_->set_vcodec(SrsVideoCodecIdForbidden);
    }
}

srs_error_t SrsTsTransmuxer::initialize(ISrsStreamWriter *fw)
{
    srs_error_t err = srs_success;

    if ((err = format_->initialize()) != srs_success) {
        return srs_error_wrap(err, "ts: init format");
    }

    srs_assert(fw);

    writer_ = fw;

    SrsAudioCodecId acodec = has_audio_ ? SrsAudioCodecIdAAC : SrsAudioCodecIdForbidden;
    SrsVideoCodecId vcodec = has_video_ ? SrsVideoCodecIdAVC : SrsVideoCodecIdForbidden;

    if (guess_has_av_) {
        acodec = SrsAudioCodecIdForbidden;
        vcodec = SrsVideoCodecIdForbidden;
    }

    srs_freep(tscw_);
    tscw_ = new SrsTsContextWriter(fw, context_, acodec, vcodec);

    return err;
}

srs_error_t SrsTsTransmuxer::write_audio(int64_t timestamp, char *data, int size)
{
    srs_error_t err = srs_success;

    if ((err = format_->on_audio(timestamp, data, size)) != srs_success) {
        return srs_error_wrap(err, "ts: format on audio");
    }

    if (!format_->acodec()) {
        return err;
    }

    srs_assert(format_->acodec() && format_->audio());
    if (format_->acodec()->id_ != SrsAudioCodecIdAAC && format_->acodec()->id_ != SrsAudioCodecIdMP3) {
        return err;
    }

    if (format_->acodec()->id_ == SrsAudioCodecIdAAC && format_->audio()->aac_packet_type_ == SrsAudioAacFrameTraitSequenceHeader) {
        return err;
    }

    if (tscw_->acodec() != format_->acodec()->id_) {
        srs_trace("TS: Switch audio codec %d(%s) to %d(%s)", tscw_->acodec(), srs_audio_codec_id2str(tscw_->acodec()).c_str(),
                  format_->acodec()->id_, srs_audio_codec_id2str(format_->acodec()->id_).c_str());
        tscw_->set_acodec(format_->acodec()->id_);
    }

    // For HTTP-TS, the timestamps always increase, since the consumer filters the packets.
    int64_t dts = timestamp * 90;

    if ((err = tsmc_->cache_audio(format_->audio(), dts)) != srs_success) {
        return srs_error_wrap(err, "ts: cache audio");
    }

    // TODO: FIXME: for pure audio, aggregate some frame to one.

    // Each audio frame is flushed alone.
    // @see https://github.com/ossrs/srs/issues/512
    return flush_audio();
}

srs_error_t SrsTsTransmuxer::write_video(int64_t timestamp, char *data, int size)
{
    srs_error_t err = srs_success;

    if ((err = format_->on_video(timestamp, data, size)) != srs_success) {
        return srs_error_wrap(err, "ts: on video");
    }

    if (!format_->vcodec()) {
        return err;
    }

    // Ignore the video info frame.
    // @see https://github.com/ossrs/srs/issues/288#issuecomment-69863909
    srs_assert(format_->video() && format_->vcodec());
    if (format_->video()->frame_type_ == SrsVideoAvcFrameTypeVideoInfoFrame) {
        return err;
    }

    bool codec_ok = (format_->vcodec()->id_ == SrsVideoCodecIdAVC);
    codec_ok = codec_ok ? true : (format_->vcodec()->id_ == SrsVideoCodecIdHEVC);
    if (!codec_ok) {
        return err;
    }

    // The video codec might change during streaming.
    tscw_->set_vcodec(format_->vcodec()->id_);

    if (format_->video()->frame_type_ == SrsVideoAvcFrameTypeKeyFrame && format_->video()->avc_packet_type_ == SrsVideoAvcFrameTraitSequenceHeader) {
        return err;
    }

    int64_t dts = timestamp * 90;

    if ((err = tsmc_->cache_video(format_->video(), dts)) != srs_success) {
        return srs_error_wrap(err, "ts: cache video");
    }

    return flush_video();
}

srs_error_t SrsTsTransmuxer::flush_audio()
{
    srs_error_t err = srs_success;

    if ((err = tscw_->write_audio(tsmc_->audio())) != srs_success) {
        return srs_error_wrap(err, "ts: write audio");
    }

    SrsTsMessage *audio_msg = tsmc_->audio();
    srs_freep(audio_msg);
    tsmc_->set_audio(NULL);

    return err;
}

srs_error_t SrsTsTransmuxer::flush_video()
{
    srs_error_t err = srs_success;

    if ((err = tscw_->write_video(tsmc_->video())) != srs_success) {
        return srs_error_wrap(err, "ts: write video");
    }

    SrsTsMessage *video_msg = tsmc_->video();
    srs_freep(video_msg);
    tsmc_->set_video(NULL);

    return err;
}
