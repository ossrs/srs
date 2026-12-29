//
// Copyright (c) 2013-2026 The SRS Authors
//
// SPDX-License-Identifier: MIT
//

#include <srs_protocol_rtc_stun.hpp>

using namespace std;

#include <openssl/dh.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/ssl.h>

#include <srs_core_autofree.hpp>
#include <srs_kernel_buffer.hpp>
#include <srs_kernel_log.hpp>
#include <srs_kernel_utility.hpp>
#include <srs_protocol_rtmp_stack.hpp>

// Precomputed CRC-32/IEEE lookup table (reflected poly 0xEDB88320, LSB-first, reflect_in=true).
// Each entry i is the reflected 8-bit remainder of i modulo 0xEDB88320, matching __crc32_make_table(t, 0x04C11DB7, true).
static const uint32_t __crc32_IEEE_table[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau, 0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
    0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u, 0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u,
    0x1db71064u, 0x6ab020f2u, 0xf3b97148u, 0x84be41deu, 0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu, 0x14015c4fu, 0x63066cd9u, 0xfa0f3d63u, 0x8d080df5u,
    0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u, 0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu,
    0x35b5a8fau, 0x42b2986cu, 0xdbbbc9d6u, 0xacbcf940u, 0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u, 0x21b4f4b5u, 0x56b3c423u, 0xcfba9599u, 0xb8bda50fu,
    0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u, 0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du,
    0x76dc4190u, 0x01db7106u, 0x98d220bcu, 0xefd5102au, 0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u, 0x7f6a0dbbu, 0x086d3d2du, 0x91646c97u, 0xe6635c01u,
    0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu, 0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u,
    0x65b0d9c6u, 0x12b7e950u, 0x8bbeb8eau, 0xfcb9887cu, 0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u, 0x4adfa541u, 0x3dd895d7u, 0xa4d1c46du, 0xd3d6f4fbu,
    0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u, 0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u,
    0x5005713cu, 0x270241aau, 0xbe0b1010u, 0xc90c2086u, 0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u, 0x59b33d17u, 0x2eb40d81u, 0xb7bd5c3bu, 0xc0ba6cadu,
    0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au, 0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u,
    0xe3630b12u, 0x94643b84u, 0x0d6d6a3eu, 0x7a6a5aa8u, 0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu, 0xf762575du, 0x806567cbu, 0x196c3671u, 0x6e6b06e7u,
    0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu, 0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u,
    0xd6d6a3e8u, 0xa1d1937eu, 0x38d8c2c4u, 0x4fdff252u, 0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u, 0xdf60efc3u, 0xa867df55u, 0x316e8eefu, 0x4669be79u,
    0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u, 0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu,
    0xc5ba3bbeu, 0xb2bd0b28u, 0x2bb45a92u, 0x5cb36a04u, 0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au, 0x9c0906a9u, 0xeb0e363fu, 0x72076785u, 0x05005713u,
    0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u, 0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u,
    0x86d3d2d4u, 0xf1d4e242u, 0x68ddb3f8u, 0x1fda836eu, 0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu, 0x8f659effu, 0xf862ae69u, 0x616bffd3u, 0x166ccf45u,
    0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u, 0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu,
    0xaed16a4au, 0xd9d65adcu, 0x40df0b66u, 0x37d83bf0u, 0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u, 0xbad03605u, 0xcdd70693u, 0x54de5729u, 0x23d967bfu,
    0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u, 0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du};

extern uint32_t __crc32_table_driven(const uint32_t *t, const void *buf, int size, uint32_t previous, bool reflect_in, uint32_t xor_in, bool reflect_out, uint32_t xor_out);

// @see pycrc https://github.com/winlinvip/pycrc/blob/master/pycrc/models.py#L220
// The check value of the crc-32 model is crc32('123456789') = 0xcbf43926.
uint32_t srs_crc32_ieee(const void *buf, int size, uint32_t previous)
{
    bool reflect_in = true;
    uint32_t xor_in = 0xffffffff;
    bool reflect_out = true;
    uint32_t xor_out = 0xffffffff;

    return __crc32_table_driven(__crc32_IEEE_table, buf, size, previous, reflect_in, xor_in, reflect_out, xor_out);
}

static srs_error_t hmac_encode(const std::string &algo, const char *key, const int &key_length,
                               const char *input, const int input_length, char *output, unsigned int &output_length)
{
    srs_error_t err = srs_success;

    const EVP_MD *engine = NULL;
    if (algo == "sha512") {
        engine = EVP_sha512();
    } else if (algo == "sha256") {
        engine = EVP_sha256();
    } else if (algo == "sha1") {
        engine = EVP_sha1();
    } else if (algo == "md5") {
        engine = EVP_md5();
    } else if (algo == "sha224") {
        engine = EVP_sha224();
    } else if (algo == "sha384") {
        engine = EVP_sha384();
    } else {
        return srs_error_new(ERROR_RTC_STUN, "unknown algo=%s", algo.c_str());
    }

    HMAC_CTX *ctx = HMAC_CTX_new();
    if (ctx == NULL) {
        return srs_error_new(ERROR_RTC_STUN, "hmac init faied");
    }

    if (HMAC_Init_ex(ctx, key, key_length, engine, NULL) < 0) {
        HMAC_CTX_free(ctx);
        return srs_error_new(ERROR_RTC_STUN, "hmac init faied");
    }

    if (HMAC_Update(ctx, (const unsigned char *)input, input_length) < 0) {
        HMAC_CTX_free(ctx);
        return srs_error_new(ERROR_RTC_STUN, "hmac update faied");
    }

    if (HMAC_Final(ctx, (unsigned char *)output, &output_length) < 0) {
        HMAC_CTX_free(ctx);
        return srs_error_new(ERROR_RTC_STUN, "hmac final faied");
    }

    HMAC_CTX_free(ctx);

    return err;
}

SrsStunPacket::SrsStunPacket()
{
    message_type_ = 0;
    local_ufrag_ = "";
    remote_ufrag_ = "";
    use_candidate_ = false;
    ice_controlled_ = false;
    ice_controlling_ = false;
    mapped_port_ = 0;
    mapped_address_ = 0;
}

SrsStunPacket::~SrsStunPacket()
{
}

bool SrsStunPacket::is_binding_request() const
{
    return message_type_ == BindingRequest;
}

bool SrsStunPacket::is_binding_response() const
{
    return message_type_ == BindingResponse;
}

uint16_t SrsStunPacket::get_message_type() const
{
    return message_type_;
}

std::string SrsStunPacket::get_username() const
{
    return username_;
}

std::string SrsStunPacket::get_local_ufrag() const
{
    return local_ufrag_;
}

std::string SrsStunPacket::get_remote_ufrag() const
{
    return remote_ufrag_;
}

std::string SrsStunPacket::get_transcation_id() const
{
    return transcation_id_;
}

uint32_t SrsStunPacket::get_mapped_address() const
{
    return mapped_address_;
}

uint16_t SrsStunPacket::get_mapped_port() const
{
    return mapped_port_;
}

bool SrsStunPacket::get_ice_controlled() const
{
    return ice_controlled_;
}

bool SrsStunPacket::get_ice_controlling() const
{
    return ice_controlling_;
}

bool SrsStunPacket::get_use_candidate() const
{
    return use_candidate_;
}

void SrsStunPacket::set_message_type(const uint16_t &m)
{
    message_type_ = m;
}

void SrsStunPacket::set_local_ufrag(const std::string &u)
{
    local_ufrag_ = u;
}

void SrsStunPacket::set_remote_ufrag(const std::string &u)
{
    remote_ufrag_ = u;
}

void SrsStunPacket::set_transcation_id(const std::string &t)
{
    transcation_id_ = t;
}

void SrsStunPacket::set_mapped_address(const uint32_t &addr)
{
    mapped_address_ = addr;
}

void SrsStunPacket::set_mapped_port(const uint32_t &port)
{
    mapped_port_ = port;
}

srs_error_t SrsStunPacket::decode(const char *buf, const int nb_buf)
{
    srs_error_t err = srs_success;

    SrsUniquePtr<SrsBuffer> stream(new SrsBuffer(const_cast<char *>(buf), nb_buf));

    if (stream->left() < 20) {
        return srs_error_new(ERROR_RTC_STUN, "invalid stun packet, size=%d", stream->size());
    }

    message_type_ = stream->read_2bytes();
    uint16_t message_len = stream->read_2bytes();
    string magic_cookie = stream->read_string(4);
    transcation_id_ = stream->read_string(12);

    if (nb_buf != 20 + message_len) {
        return srs_error_new(ERROR_RTC_STUN, "invalid stun packet, message_len=%d, nb_buf=%d", message_len, nb_buf);
    }

    while (stream->left() >= 4) {
        int attr_pos = stream->pos();
        uint16_t type = stream->read_2bytes();
        uint16_t len = stream->read_2bytes();

        int padding = (len % 4 != 0) ? 4 - (len % 4) : 0;
        if (stream->left() < len + padding) {
            return srs_error_new(ERROR_RTC_STUN, "invalid stun packet, attr len=%d, padding=%d, left=%d", len, padding, stream->left());
        }

        string val = stream->read_string(len);
        stream->skip(padding);

        // Only FINGERPRINT may follow MESSAGE-INTEGRITY, and the other attributes after it are ignored, see RFC 5389
        // section 15.4, because the signature does not cover them.
        if (!message_integrity_.empty()) {
            continue;
        }

        switch (type) {
        case Username: {
            username_ = val;
            size_t p = val.find(":");
            if (p != string::npos) {
                local_ufrag_ = val.substr(0, p);
                remote_ufrag_ = val.substr(p + 1);
                srs_verbose("stun packet local_ufrag=%s, remote_ufrag=%s", local_ufrag_.c_str(), remote_ufrag_.c_str());
            }
            break;
        }

        case MessageIntegrity: {
            // The signature covers the message before this attribute, with the length in the header counting up to the
            // end of this attribute.
            message_integrity_ = val;
            integrity_input_ = string(buf, attr_pos);
            uint16_t signed_len = attr_pos + 4 + len - 20;
            integrity_input_[2] = (char)((signed_len >> 8) & 0xFF);
            integrity_input_[3] = (char)(signed_len & 0xFF);
            break;
        }

        case UseCandidate: {
            use_candidate_ = true;
            srs_verbose("stun use-candidate");
            break;
        }

        // @see: https://tools.ietf.org/html/draft-ietf-ice-rfc5245bis-00#section-5.1.2
        // When one agent is full and one is lite, the full agent takes the controlling role and the lite agent the
        // controlled role.
        case IceControlled: {
            ice_controlled_ = true;
            srs_verbose("stun ice-controlled");
            break;
        }

        case IceControlling: {
            ice_controlling_ = true;
            srs_verbose("stun ice-controlling");
            break;
        }

        default: {
            srs_verbose("stun type=%u, no process", type);
            break;
        }
        }
    }

    return err;
}

srs_error_t SrsStunPacket::check_message_integrity(const std::string &pwd) const
{
    srs_error_t err = srs_success;

    if (message_integrity_.size() != 20) {
        return srs_error_new(ERROR_RTC_STUN, "no message integrity, size=%d", (int)message_integrity_.size());
    }

    char hmac_buf[20] = {0};
    unsigned int hmac_buf_len = 0;
    if ((err = hmac_encode("sha1", pwd.c_str(), pwd.size(), integrity_input_.data(), integrity_input_.size(), hmac_buf, hmac_buf_len)) != srs_success) {
        return srs_error_wrap(err, "hmac encode failed");
    }

    // Compare every byte, so the time taken does not tell how many bytes match.
    uint8_t diff = (hmac_buf_len == 20) ? 0 : 1;
    for (int i = 0; i < 20; i++) {
        diff |= (uint8_t)(hmac_buf[i] ^ message_integrity_[i]);
    }
    if (diff) {
        return srs_error_new(ERROR_RTC_STUN, "message integrity mismatch");
    }

    return err;
}

srs_error_t SrsStunPacket::encode(const string &pwd, SrsBuffer *stream)
{
    if (is_binding_response()) {
        return encode_binding_response(pwd, stream);
    }

    return srs_error_new(ERROR_RTC_STUN, "unknown stun type=%d", get_message_type());
}

// FIXME: make this function easy to read
srs_error_t SrsStunPacket::encode_binding_response(const string &pwd, SrsBuffer *stream)
{
    srs_error_t err = srs_success;

    string property_username = encode_username();
    string mapped_address = encode_mapped_address();

    // The header, the username and mapped address, then the 24 bytes integrity and 8 bytes fingerprint. The username
    // comes from the client, so a long one does not fit the caller's buffer.
    int nb_response = 20 + (int)property_username.size() + (int)mapped_address.size() + 24 + 8;
    if (!stream->require(nb_response)) {
        return srs_error_new(ERROR_RTC_STUN, "stun response requires %d only %d bytes", nb_response, stream->left());
    }

    stream->write_2bytes(BindingResponse);
    stream->write_2bytes(property_username.size() + mapped_address.size());
    stream->write_4bytes(kStunMagicCookie);
    stream->write_string(transcation_id_);
    stream->write_string(property_username);
    stream->write_string(mapped_address);

    stream->data()[2] = ((stream->pos() - 20 + 20 + 4) & 0x0000FF00) >> 8;
    stream->data()[3] = ((stream->pos() - 20 + 20 + 4) & 0x000000FF);

    char hmac_buf[20] = {0};
    unsigned int hmac_buf_len = 0;
    if ((err = hmac_encode("sha1", pwd.c_str(), pwd.size(), stream->data(), stream->pos(), hmac_buf, hmac_buf_len)) != srs_success) {
        return srs_error_wrap(err, "hmac encode failed");
    }

    string hmac = encode_hmac(hmac_buf, hmac_buf_len);

    stream->write_string(hmac);
    stream->data()[2] = ((stream->pos() - 20 + 8) & 0x0000FF00) >> 8;
    stream->data()[3] = ((stream->pos() - 20 + 8) & 0x000000FF);

    uint32_t crc32 = srs_crc32_ieee(stream->data(), stream->pos(), 0) ^ 0x5354554E;

    string fingerprint = encode_fingerprint(crc32);

    stream->write_string(fingerprint);

    stream->data()[2] = ((stream->pos() - 20) & 0x0000FF00) >> 8;
    stream->data()[3] = ((stream->pos() - 20) & 0x000000FF);

    return err;
}

string SrsStunPacket::encode_username()
{
    string username = remote_ufrag_ + ":" + local_ufrag_;

    // The type, length, username and padding, sized for a username of any length.
    vector<char> buf(4 + username.size() + 4);
    SrsUniquePtr<SrsBuffer> stream(new SrsBuffer(&buf[0], (int)buf.size()));

    stream->write_2bytes(Username);
    stream->write_2bytes(username.size());
    stream->write_string(username);

    if (stream->pos() % 4 != 0) {
        static char padding[4] = {0};
        stream->write_bytes(padding, 4 - (stream->pos() % 4));
    }

    return string(stream->data(), stream->pos());
}

string SrsStunPacket::encode_mapped_address()
{
    char buf[1460];
    SrsUniquePtr<SrsBuffer> stream(new SrsBuffer(buf, sizeof(buf)));

    stream->write_2bytes(XorMappedAddress);
    stream->write_2bytes(8);
    stream->write_1bytes(0); // ignored by receivers
    stream->write_1bytes(1); // IPv4 family
    stream->write_2bytes(mapped_port_ ^ (kStunMagicCookie >> 16));
    stream->write_4bytes(mapped_address_ ^ kStunMagicCookie);

    return string(stream->data(), stream->pos());
}

string SrsStunPacket::encode_hmac(char *hmac_buf, const int hmac_buf_len)
{
    char buf[1460];
    SrsUniquePtr<SrsBuffer> stream(new SrsBuffer(buf, sizeof(buf)));

    stream->write_2bytes(MessageIntegrity);
    stream->write_2bytes(hmac_buf_len);
    stream->write_bytes(hmac_buf, hmac_buf_len);

    return string(stream->data(), stream->pos());
}

string SrsStunPacket::encode_fingerprint(uint32_t crc32)
{
    char buf[1460];
    SrsUniquePtr<SrsBuffer> stream(new SrsBuffer(buf, sizeof(buf)));

    stream->write_2bytes(Fingerprint);
    stream->write_2bytes(4);
    stream->write_4bytes(crc32);

    return string(stream->data(), stream->pos());
}
