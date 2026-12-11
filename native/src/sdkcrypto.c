// nn::crypto's hardware routines, done on the host.
//
// The SDK of the game's update 2.0.0 does AES, SHA-1, SHA-256 and GHASH with the AArch64 crypto instructions (AESE/AESD/AESMC/
// AESIMC, SHA1*, SHA256*, PMULL), which SpaceAnimalsRecomp does not translate: a function that holds one traps when it
// runs. Every such function (28, all in the sdk module, nn::crypto::detail; main, its OpenSSL included, has none) is
// replaced whole here by portable C with the same arguments and the same effect on the caller's objects, so the
// body never runs. Their callers are inside the sdk and call them directly: each one is in the mod's hooks.txt.
//
// Object layouts (read from the functions themselves, sdk of game 2.0.0):
//   AesImpl<N>       round keys from byte 0, 16 bytes each, in FIPS-197 byte order; a decryptor holds InvMixColumns of
//                    the middle ones (the "equivalent inverse cipher" AESD/AESIMC want)
//   Sha1Impl         h[5] u32 at 0, block at 0x14, bytes buffered at 0x58, bits hashed at 0x60, state at 0x68
//   Sha256Impl       h[8] u32 at 0, block at 0x20, bytes buffered at 0x60, bits hashed at 0x68, state at 0x70
//                    (state 1: taking data, 2: finished, h then holds the digest bytes)
//   CbcMacImpl       mac at 0, last block held back at 0x10, its bytes at 0x20, cipher at 0x28, block function at 0x30
//   CtrModeImpl      cipher at 0, counter (big-endian) at 8
//   XtsModeImpl      tweak at 0x10, last block held back at 0x20, cipher at 0x38, block function at 0x40, state at 0x48
//   GhashImpl        the hash at 0 and H at 0x20, both with their 16 bytes reversed; bytes of a partial block at 0x130
// A block function is fn(dst, src, cipher).
#include "sfmp.h"

#include <string.h>

// ---- AES: the four instructions ---------------------------------------------------------------------------------------
static uint8_t g_sbox[256], g_inv[256];
static int g_tables;

static uint8_t rotl8(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }
static void tables(void) {
    if (g_tables) return;
    uint8_t p = 1, q = 1;
    do {   // p runs over the field by the generator 3; q is its inverse
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0));
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        g_sbox[p] = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    g_sbox[0] = 0x63;
    for (int i = 0; i < 256; i++) g_inv[g_sbox[i]] = (uint8_t)i;
    g_tables = 1;
}
static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

// AESE: AddRoundKey, ShiftRows, SubBytes. AESD: AddRoundKey, InvShiftRows, InvSubBytes.
static void aese(uint8_t s[16], const uint8_t *k) {
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = s[i] ^ k[i];
    for (int i = 0; i < 16; i++) s[i] = g_sbox[t[(i + 4 * (i & 3)) & 15]];
}
static void aesd(uint8_t s[16], const uint8_t *k) {
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = s[i] ^ k[i];
    for (int i = 0; i < 16; i++) s[i] = g_inv[t[(i - 4 * (i & 3)) & 15]];
}
static void aesmc(uint8_t s[16]) {
    for (int c = 0; c < 16; c += 4) {
        uint8_t a0 = s[c], a1 = s[c + 1], a2 = s[c + 2], a3 = s[c + 3], all = a0 ^ a1 ^ a2 ^ a3;
        s[c] = (uint8_t)(a0 ^ all ^ xt(a0 ^ a1));
        s[c + 1] = (uint8_t)(a1 ^ all ^ xt(a1 ^ a2));
        s[c + 2] = (uint8_t)(a2 ^ all ^ xt(a2 ^ a3));
        s[c + 3] = (uint8_t)(a3 ^ all ^ xt(a3 ^ a0));
    }
}
static void aesimc(uint8_t s[16]) {
    for (int c = 0; c < 16; c += 4) {   // InvMixColumns = MixColumns after a correction of each column
        uint8_t u = xt(xt(s[c] ^ s[c + 2])), v = xt(xt(s[c + 1] ^ s[c + 3]));
        s[c] ^= u; s[c + 1] ^= v; s[c + 2] ^= u; s[c + 3] ^= v;
    }
    aesmc(s);
}
static void xor16(uint8_t *d, const uint8_t *a, const uint8_t *b) { for (int i = 0; i < 16; i++) d[i] = a[i] ^ b[i]; }

// One block with the round keys at rk (nr rounds); out may be in.
static void aes_enc(const uint8_t *rk, int nr, const uint8_t *in, uint8_t *out) {
    uint8_t s[16];
    memcpy(s, in, 16);
    for (int r = 0; r < nr - 1; r++) { aese(s, rk + 16 * r); aesmc(s); }
    aese(s, rk + 16 * (nr - 1));
    xor16(out, s, rk + 16 * nr);
}
static void aes_dec(const uint8_t *dk, int nr, const uint8_t *in, uint8_t *out) {   // dk: a decryptor's keys
    uint8_t s[16];
    memcpy(s, in, 16);
    for (int r = nr; r > 1; r--) { aesd(s, dk + 16 * r); aesimc(s); }
    aesd(s, dk + 16);
    xor16(out, s, dk);
}

static uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void st64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void put_be64(uint8_t *p, uint64_t v) { put_be32(p, (uint32_t)(v >> 32)); put_be32(p + 4, (uint32_t)v); }

static uint32_t subword(uint32_t w) {
    return (uint32_t)g_sbox[w & 0xff] | (uint32_t)g_sbox[w >> 8 & 0xff] << 8 | (uint32_t)g_sbox[w >> 16 & 0xff] << 16 |
           (uint32_t)g_sbox[w >> 24] << 24;
}
// AesImpl<N>::Initialize(this, key, keySize, isEncryptor): FIPS-197's key expansion over `words` words
static void aes_init(SarCpu *c, int words, int nr) {
    uint8_t *self = arg_p(c, 0);
    const uint8_t *key = arg_p(c, 1);
    uint64_t size = arg_x(c, 2);
    int enc = (int)(arg_x(c, 3) & 1), n = (int)(uint32_t)(size >> 2);
    static const uint8_t kRcon[16] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36, 0x6c, 0xd8, 0xab, 0x4d, 0x9a, 0x2f};
    if (!self || !key || size > (uint64_t)words * 4) return;
    memcpy(self, key, (size_t)size);
    if (n > 0 && n < words) {
        uint32_t t = ld32(self + 4 * (n - 1));
        for (int i = n; i < words; i++) {
            if (i % n == 0) t = subword(t >> 8 | t << 24) ^ kRcon[(i / n - 1) & 15];
            else if (n > 6 && i % n == 4) t = subword(t);
            t ^= ld32(self + 4 * (i - n));
            st32(self + 4 * i, t);
        }
    }
    if (!enc)
        for (int r = 1; r < nr; r++) aesimc(self + 16 * r);
}
static void ov_aes128_init(SarCpu *c) { aes_init(c, 44, 10); }
static void ov_aes192_init(SarCpu *c) { aes_init(c, 52, 12); }
static void ov_aes256_init(SarCpu *c) { aes_init(c, 60, 14); }
// AesImpl<N>::EncryptBlock / DecryptBlock(this, dst, dstSize, src, srcSize) const
static void ov_aes128_enc(SarCpu *c) { aes_enc(arg_p(c, 0), 10, arg_p(c, 3), arg_p(c, 1)); }
static void ov_aes192_enc(SarCpu *c) { aes_enc(arg_p(c, 0), 12, arg_p(c, 3), arg_p(c, 1)); }
static void ov_aes256_enc(SarCpu *c) { aes_enc(arg_p(c, 0), 14, arg_p(c, 3), arg_p(c, 1)); }
static void ov_aes128_dec(SarCpu *c) { aes_dec(arg_p(c, 0), 10, arg_p(c, 3), arg_p(c, 1)); }
static void ov_aes192_dec(SarCpu *c) { aes_dec(arg_p(c, 0), 12, arg_p(c, 3), arg_p(c, 1)); }
static void ov_aes256_dec(SarCpu *c) { aes_dec(arg_p(c, 0), 14, arg_p(c, 3), arg_p(c, 1)); }

// ---- the AES-128 modes the SDK inlines --------------------------------------------------------------------------------
// a block function of the object: fn(dst, src, cipher), guest code
static void block_fn(SarCpu *c, uint64_t fn, uint8_t *dst, const uint8_t *src, uint64_t cipher) {
    if (fn) g_api->call(c, fn, 3, (uint64_t)(uintptr_t)dst, (uint64_t)(uintptr_t)src, cipher);
}
// CbcMacImpl::ProcessBlock(data): mac = E(mac ^ data), through the object's block function
static void cbcmac_block(SarCpu *c, uint8_t *self, const uint8_t *data) {
    uint8_t t[16];
    xor16(t, self, data);
    block_fn(c, ld64(self + 0x30), self, t, ld64(self + 0x28));
}
// the blocks at data but the last, which is held back (the mode that ends the MAC decides what becomes of it)
static void cbcmac_blocks(SarCpu *c, uint8_t *self, const uint8_t *data, int n) {
    if (ld64(self + 0x20) == 16) {
        cbcmac_block(c, self, self + 0x10);
        st64(self + 0x20, 0);
    }
    const uint8_t *rk = sar_guest_ptr(ld64(self + 0x28));
    uint8_t mac[16];
    memcpy(mac, self, 16);
    for (int i = 0; i + 1 < n; i++) {
        xor16(mac, mac, data + 16 * (size_t)i);
        aes_enc(rk, 10, mac, mac);
    }
    memcpy(self, mac, 16);
    memcpy(self + 0x10, n >= 2 ? data + 16 * (size_t)(n - 1) : data, 16);
    st64(self + 0x20, 16);
}
// CbcMacImpl::ProcessBlocks<AesEncryptor<16>>(this, data, int blocks)
static void ov_cbcmac_blocks(SarCpu *c) { cbcmac_blocks(c, arg_p(c, 0), arg_p(c, 1), (int)arg_x(c, 2)); }
// CbcMacImpl::Update<AesEncryptor<16>>(this, data, size)
static void ov_cbcmac_update(SarCpu *c) {
    uint8_t *self = arg_p(c, 0);
    const uint8_t *data = arg_p(c, 1);
    uint64_t size = arg_x(c, 2), held = ld64(self + 0x20);
    if (held) {   // fill the held block first
        uint64_t n = held < 16 ? 16 - held : 0;
        if (n > size) n = size;
        memcpy(self + 0x10 + held, data, (size_t)n);
        st64(self + 0x20, held + n);
        data += n;
        size -= n;
    }
    if (size >= 16) {
        int n = (int)(uint32_t)(size >> 4);
        cbcmac_blocks(c, self, data, n);
        data += (int64_t)n * 16;
        size -= (uint64_t)((int64_t)n * 16);
    }
    if (!size) return;
    if (ld64(self + 0x20) == 16) {   // ProcessRemainingData: the held block goes in, the tail is held
        cbcmac_block(c, self, self + 0x10);
        st64(self + 0x20, 0);
    }
    memcpy(self + 0x10, data, (size_t)size);
    st64(self + 0x20, size);
}
// CbcModeImpl<AesEncryptor<16>>::EncryptBlocks(dst, iv, src, int blocks, const AesEncryptor *)
static void ov_cbc_encrypt(SarCpu *c) {
    uint8_t *dst = arg_p(c, 0), *iv = arg_p(c, 1), v[16];
    const uint8_t *src = arg_p(c, 2), *rk = arg_p(c, 4);
    int n = (int)arg_x(c, 3);
    memcpy(v, iv, 16);
    for (int i = 0; i < n; i++, src += 16, dst += 16) {
        xor16(v, v, src);
        aes_enc(rk, 10, v, v);
        memcpy(dst, v, 16);
    }
    memcpy(iv, v, 16);
}
// CbcModeImpl<AesDecryptor<16>>::DecryptBlocks(dst, iv, src, int blocks, const AesDecryptor *)
static void ov_cbc_decrypt(SarCpu *c) {
    uint8_t *dst = arg_p(c, 0), *iv = arg_p(c, 1), v[16], in[16], out[16];
    const uint8_t *src = arg_p(c, 2), *dk = arg_p(c, 4);
    int n = (int)arg_x(c, 3);
    memcpy(v, iv, 16);
    for (int i = 0; i < n; i++, src += 16, dst += 16) {
        memcpy(in, src, 16);   // dst may be src
        aes_dec(dk, 10, in, out);
        xor16(dst, out, v);
        memcpy(v, in, 16);
    }
    memcpy(iv, v, 16);
}
// CtrModeImpl<AesEncryptor<16>>::ProcessBlocks(this, dst, src, int blocks)
static void ov_ctr_blocks(SarCpu *c) {
    uint8_t *self = arg_p(c, 0), *dst = arg_p(c, 1), ctr[16], ks[16];
    const uint8_t *src = arg_p(c, 2), *rk = sar_guest_ptr(ld64(self));
    int n = (int)arg_x(c, 3);
    memcpy(ctr, self + 8, 16);
    for (int i = 0; i < n; i++, src += 16, dst += 16) {
        aes_enc(rk, 10, ctr, ks);
        xor16(dst, src, ks);
        for (int k = 15; k >= 0 && ++ctr[k] == 0; k--) {}
    }
    memcpy(self + 8, ctr, 16);
}
static void xts_double(uint8_t t[16]) {   // the tweak times x in GF(2^128), little-endian
    uint64_t lo = ld64(t), hi = ld64(t + 8);
    st64(t, lo << 1 ^ ((int64_t)hi < 0 ? 0x87 : 0));
    st64(t + 8, hi << 1 | lo >> 63);
}
// XtsModeImpl::ProcessBlocks<AesEncryptor<16> | AesDecryptor<16>>(this, dst, src, int blocks): the last block is held
// back (it may need ciphertext stealing); returns the bytes written
static void xts_blocks(SarCpu *c, int decrypt) {
    uint8_t *self = arg_p(c, 0), *dst = arg_p(c, 1), t[16], b[16];
    const uint8_t *src = arg_p(c, 2);
    int n = (int)arg_x(c, 3);
    uint64_t written = (uint64_t)((int64_t)n * 16 - 16);
    if (ld32(self + 0x48) == 2) {   // XtsModeImpl::ProcessBlock on the block held from the call before
        xor16(b, self + 0x20, self + 0x10);
        block_fn(c, ld64(self + 0x40), b, b, ld64(self + 0x38));
        xor16(dst, b, self + 0x10);
        xts_double(self + 0x10);
        dst += 16;
        written += 16;
    }
    const uint8_t *rk = sar_guest_ptr(ld64(self + 0x38));
    memcpy(t, self + 0x10, 16);
    for (int i = 0; i + 1 < n; i++, src += 16, dst += 16) {
        xor16(b, src, t);
        if (decrypt) aes_dec(rk, 10, b, b);
        else aes_enc(rk, 10, b, b);
        xor16(dst, b, t);
        xts_double(t);
    }
    memcpy(self + 0x10, t, 16);
    memcpy(self + 0x20, src, 16);
    st32(self + 0x48, 2);
    ret_x(c, written);
}
static void ov_xts_encrypt(SarCpu *c) { xts_blocks(c, 0); }
static void ov_xts_decrypt(SarCpu *c) { xts_blocks(c, 1); }

// ---- SHA-1 -----------------------------------------------------------------------------------------------------------
static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }
static uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }
static void sha1_block(uint8_t *self, const uint8_t *p) {
    uint32_t w[80], h[5];
    for (int i = 0; i < 5; i++) h[i] = ld32(self + 4 * i);
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], cc = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & cc) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ cc ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8f1bbcdc; }
        else { f = b ^ cc ^ d; k = 0xca62c1d6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rol(b, 30); b = a; a = t;
    }
    st32(self, h[0] + a); st32(self + 4, h[1] + b); st32(self + 8, h[2] + cc); st32(self + 12, h[3] + d);
    st32(self + 16, h[4] + e);
}
// the padding and the length, as Sha1Impl::ProcessLastBlock and Sha256Impl::ProcessLastBlock do them (buf: the block,
// held: where the object counts its bytes, bits: where it counts the message's bits)
static void sha_last(uint8_t *self, uint8_t *buf, uint8_t *held, const uint8_t *bits, void (*block)(uint8_t *, const uint8_t *)) {
    uint64_t n = ld64(held) & 63;
    buf[n++] = 0x80;
    st64(held, n);
    if (n > 56) {
        memset(buf + n, 0, (size_t)(64 - n));
        block(self, buf);
        memset(buf, 0, 56);
    } else {
        memset(buf + n, 0, (size_t)(56 - n));
    }
    put_be64(buf + 56, ld64(bits));
    block(self, buf);
}
// Update(this, data, size) of both
static void sha_update(SarCpu *c, size_t buf_off, size_t held_off, void (*block)(uint8_t *, const uint8_t *)) {
    uint8_t *self = arg_p(c, 0), *buf = self + buf_off, *held = self + held_off, *bits = held + 8;
    const uint8_t *data = arg_p(c, 1);
    uint64_t size = arg_x(c, 2), n = ld64(held);
    st64(bits, ld64(bits) + (size << 3));
    if (n) {
        uint64_t take = n < 64 ? 64 - n : 0;
        if (take > size) take = size;
        memcpy(buf + n, data, (size_t)take);
        data += take;
        size -= take;
        st64(held, n + take);
        if (n + take != 64) return;   // all of it went into the block
        block(self, buf);
        st64(held, 0);
    }
    for (; size >= 64; size -= 64, data += 64) block(self, data);
    if (!size) return;
    st64(held, size);
    memcpy(buf, data, (size_t)size);
}
static void ov_sha1_block(SarCpu *c) { sha1_block(arg_p(c, 0), arg_p(c, 1)); }                   // ProcessBlock(data)
static void ov_sha1_blocks(SarCpu *c) {                                                          // ProcessBlocks(data, int)
    const uint8_t *p = arg_p(c, 1);
    int n = (int)arg_x(c, 2);
    do { sha1_block(arg_p(c, 0), p); p += 64; } while (--n > 0);
}
static void ov_sha1_update(SarCpu *c) { sha_update(c, 0x14, 0x58, sha1_block); }
static void ov_sha1_last(SarCpu *c) {
    uint8_t *self = arg_p(c, 0);
    sha_last(self, self + 0x14, self + 0x58, self + 0x60, sha1_block);
}
// GetHash(this, out, size): finishes once, leaves the digest bytes in h, copies them out
static void ov_sha1_hash(SarCpu *c) {
    uint8_t *self = arg_p(c, 0), *out = arg_p(c, 1);
    if (ld32(self + 0x68) == 1) {
        sha_last(self, self + 0x14, self + 0x58, self + 0x60, sha1_block);
        for (int i = 0; i < 5; i++) put_be32(self + 4 * i, ld32(self + 4 * i));
        st32(self + 0x68, 2);
    }
    memcpy(out, self, 20);
}

// ---- SHA-256 ---------------------------------------------------------------------------------------------------------
static const uint32_t kK256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static void sha256_block(uint8_t *self, const uint8_t *p) {
    uint32_t w[64], s[8];
    for (int i = 0; i < 8; i++) s[i] = ld32(self + 4 * i);
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25), ch = (s[4] & s[5]) ^ (~s[4] & s[6]);
        uint32_t t1 = s[7] + s1 + ch + kK256[i] + w[i];
        uint32_t s0 = ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22), maj = (s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]);
        s[7] = s[6]; s[6] = s[5]; s[5] = s[4]; s[4] = s[3] + t1;
        s[3] = s[2]; s[2] = s[1]; s[1] = s[0]; s[0] = t1 + s0 + maj;
    }
    for (int i = 0; i < 8; i++) st32(self + 4 * i, ld32(self + 4 * i) + s[i]);
}
static void ov_sha256_blocks(SarCpu *c) {   // ProcessBlocks(data, size_t blocks)
    const uint8_t *p = arg_p(c, 1);
    for (uint64_t n = arg_x(c, 2); n; n--, p += 64) sha256_block(arg_p(c, 0), p);
}
static void ov_sha256_update(SarCpu *c) { sha_update(c, 0x20, 0x60, sha256_block); }
static void ov_sha256_last(SarCpu *c) {
    uint8_t *self = arg_p(c, 0);
    sha_last(self, self + 0x20, self + 0x60, self + 0x68, sha256_block);
}
static void ov_sha256_hash(SarCpu *c) {
    uint8_t *self = arg_p(c, 0), *out = arg_p(c, 1);
    if (ld32(self + 0x70) == 1) {
        sha_last(self, self + 0x20, self + 0x60, self + 0x68, sha256_block);
        for (int i = 0; i < 8; i++) put_be32(self + 4 * i, ld32(self + 4 * i));
        st32(self + 0x70, 2);
    }
    memcpy(out, self, 32);
}

// ---- GHASH -----------------------------------------------------------------------------------------------------------
// The product in GCM's field of two blocks kept with their bytes reversed (the SDK's form: a 128-bit little-endian
// number whose top bit is GCM's first bit). a may be out.
static void gf_mul(uint8_t *out, const uint8_t *a, const uint8_t *b) {
    uint64_t alo = ld64(a), ahi = ld64(a + 8), vlo = ld64(b), vhi = ld64(b + 8), zlo = 0, zhi = 0;
    for (int i = 0; i < 128; i++) {
        uint64_t bit = i < 64 ? ahi >> (63 - i) & 1 : alo >> (127 - i) & 1, m = 0 - bit, carry = 0 - (vlo & 1);
        zlo ^= vlo & m;
        zhi ^= vhi & m;
        vlo = vlo >> 1 | vhi << 63;
        vhi = vhi >> 1 ^ (carry & 0xe100000000000000ull);
    }
    st64(out, zlo);
    st64(out + 8, zhi);
}
// the hash takes one more block: hash = (hash ^ block) * H
static void ghash_blocks(uint8_t *self, const uint8_t *data, int64_t n) {
    uint8_t x[16];
    memcpy(x, self, 16);
    for (; n > 0; n--, data += 16) {
        for (int i = 0; i < 16; i++) x[15 - i] ^= data[i];
        gf_mul(x, x, self + 0x20);
    }
    memcpy(self, x, 16);
}
// GhashImpl::ProcessBlocksGeneric(this, data, int blocks)
static void ov_ghash_blocks(SarCpu *c) { ghash_blocks(arg_p(c, 0), arg_p(c, 1), (int)arg_x(c, 2)); }
// UpdateImpl<void, GhashImpl>(GhashImpl *, data, size): a partial block is XORed into the hash at once and multiplied
// when it is full
static void ov_ghash_update(SarCpu *c) {
    uint8_t *self = arg_p(c, 0);
    const uint8_t *data = arg_p(c, 1);
    uint64_t size = arg_x(c, 2), held = ld64(self + 0x130);
    if (held) {
        uint64_t n = held < 16 ? 16 - held : 0;
        if (n > size) n = size;
        for (uint64_t i = 0; i < n; i++) self[15 - held - i] ^= data[i];
        st64(self + 0x130, held + n);
        if (held + n == 16) {
            gf_mul(self, self, self + 0x20);
            st64(self + 0x130, 0);
        }
        data += n;
        size -= n;
    }
    if (size >= 16) {
        int n = (int)(uint32_t)(size >> 4);
        ghash_blocks(self, data, n);
        data += (int64_t)n * 16;
        size -= (uint64_t)((int64_t)n * 16);
    }
    if (!size) return;
    for (uint64_t i = 0; i < size && i < 16; i++) self[15 - i] ^= data[i];
    st64(self + 0x130, size);
}
// The sdk's own multiply (sdk + 0x17c90, no name): v0 = v0 * v1. Its arguments are vector registers, which SarCpu
// does not show: the runtime's vreg_get / vreg_set read and write them. A runtime without these: where its CPUState
// keeps them (v[32] at byte 352, a layout its cpu.h freezes with a static_assert). GhashImpl's other functions (InitializeHashKey, GfMultH, ProcessPartialData,
// GetGhash) call it and stay the game's code.
enum { CPU_V_OFFSET = 352 };
#define SDK_GF_MUL_OFFSET 0x17c90ull
static void ov_gf_mul(SarCpu *c) {
    if (sfmp_api_has_guest()) {
        uint8_t a[16], b[16];
        if (!g_api->vreg_get(c, 0, a) || !g_api->vreg_get(c, 1, b)) return;
        gf_mul(a, a, b);
        g_api->vreg_set(c, 0, a);
        return;
    }
    uint8_t *v = (uint8_t *)c + CPU_V_OFFSET;
    gf_mul(v, v, v + 16);
}

// ---- install ---------------------------------------------------------------------------------------------------------
#define D "_ZN2nn6crypto6detail"
static const struct { const char *name; SarGuestFn fn; } kCrypto[] = {
    {D "7AesImplILm16EE10InitializeEPKvmb", ov_aes128_init},
    {D "7AesImplILm24EE10InitializeEPKvmb", ov_aes192_init},
    {D "7AesImplILm32EE10InitializeEPKvmb", ov_aes256_init},
    {"_ZNK2nn6crypto6detail7AesImplILm16EE12EncryptBlockEPvmPKvm", ov_aes128_enc},
    {"_ZNK2nn6crypto6detail7AesImplILm16EE12DecryptBlockEPvmPKvm", ov_aes128_dec},
    {"_ZNK2nn6crypto6detail7AesImplILm24EE12EncryptBlockEPvmPKvm", ov_aes192_enc},
    {"_ZNK2nn6crypto6detail7AesImplILm24EE12DecryptBlockEPvmPKvm", ov_aes192_dec},
    {"_ZNK2nn6crypto6detail7AesImplILm32EE12EncryptBlockEPvmPKvm", ov_aes256_enc},
    {"_ZNK2nn6crypto6detail7AesImplILm32EE12DecryptBlockEPvmPKvm", ov_aes256_dec},
    {D "10CbcMacImpl6UpdateINS0_12AesEncryptorILm16EEEEEvPKvm", ov_cbcmac_update},
    {D "10CbcMacImpl13ProcessBlocksINS0_12AesEncryptorILm16EEEEEvPKvi", ov_cbcmac_blocks},
    {D "11CbcModeImplINS0_12AesEncryptorILm16EEEE13EncryptBlocksEPhS6_PKhiPKS4_", ov_cbc_encrypt},
    {D "11CbcModeImplINS0_12AesDecryptorILm16EEEE13DecryptBlocksEPhS6_PKhiPKS4_", ov_cbc_decrypt},
    {D "11CtrModeImplINS0_12AesEncryptorILm16EEEE13ProcessBlocksEPhPKhi", ov_ctr_blocks},
    {D "11XtsModeImpl13ProcessBlocksINS0_12AesEncryptorILm16EEEEEmPhPKhi", ov_xts_encrypt},
    {D "11XtsModeImpl13ProcessBlocksINS0_12AesDecryptorILm16EEEEEmPhPKhi", ov_xts_decrypt},
    {D "8Sha1Impl12ProcessBlockEPKh", ov_sha1_block},
    {D "8Sha1Impl13ProcessBlocksEPKhi", ov_sha1_blocks},
    {D "8Sha1Impl6UpdateEPKvm", ov_sha1_update},
    {D "8Sha1Impl7GetHashEPvm", ov_sha1_hash},
    {D "8Sha1Impl16ProcessLastBlockEv", ov_sha1_last},
    {D "10Sha256Impl6UpdateEPKvm", ov_sha256_update},
    {D "10Sha256Impl13ProcessBlocksEPKhm", ov_sha256_blocks},
    {D "10Sha256Impl7GetHashEPvm", ov_sha256_hash},
    {D "10Sha256Impl16ProcessLastBlockEv", ov_sha256_last},
    {D "10UpdateImplIvNS1_9GhashImplEEEvPT0_PKvm", ov_ghash_update},
    {D "9GhashImpl20ProcessBlocksGenericEPKhi", ov_ghash_blocks},
};
#undef D
enum { N_CRYPTO = sizeof kCrypto / sizeof kCrypto[0] };

int sdkcrypto_count(void) { return N_CRYPTO; }
const char *sdkcrypto_name(int i) { return i >= 0 && i < N_CRYPTO ? kCrypto[i].name : NULL; }
// as installed: timed (prof.c)
static const char kGfMulName[] = "the sdk's GHASH multiply";
SarGuestFn sdkcrypto_fn(int i) {
    return i >= 0 && i < N_CRYPTO ? prof_wrap(kCrypto[i].name, NULL, kCrypto[i].fn) : i == N_CRYPTO ? prof_wrap(kGfMulName, NULL, ov_gf_mul) : NULL;
}

int sdkcrypto_install(void) {
    tables();
    int n = 0, unhooked = 0;
    for (int i = 0; i < N_CRYPTO; i++) {
        if (!g_api->override_symbol(kCrypto[i].name, sdkcrypto_fn(i))) {
            sfmp_log("crypto: override of %s refused", kCrypto[i].name);
            continue;
        }
        n++;
        uint64_t a = sfmp_sym(kCrypto[i].name);
        if (a && g_api->is_hooked && !g_api->is_hooked(a)) {
            unhooked++;
            sfmp_trace("crypto: %s is not a build-time hook in this build", kCrypto[i].name);
        }
    }
    // the unnamed multiply: only where the sdk is the one this offset was read from (its first instructions)
    uint64_t sdk = g_api->module_base ? g_api->module_base("sdk") : 0;
    int mul = 0;
    if (sdk && g_api->override_address && g_api->guest_modules && g_api->guest_modules() > 0) {
        static const uint32_t kHead[2] = {0x4e080402, 0x4e080423};   // dup v2.2d, v0.d[0]; dup v3.2d, v1.d[0]
        uint64_t a = sdk + SDK_GF_MUL_OFFSET;
        if (!memcmp(sar_guest_ptr(a), kHead, sizeof kHead)) {
            mul = g_api->override_address(a, sdkcrypto_fn(N_CRYPTO));
            if (mul && g_api->is_hooked && !g_api->is_hooked(a)) unhooked++;
        } else {
            sfmp_log("crypto: the sdk's GHASH multiply is not at sdk+%#llx in this build: GCM would trap",
                     (unsigned long long)SDK_GF_MUL_OFFSET);
        }
    }
    sfmp_log("crypto: %d of %d nn::crypto functions replaced, GHASH multiply %s%s", n, N_CRYPTO,
             mul ? "replaced" : "not replaced",
             unhooked ? " (some are not build-time hooks: rebuild the game with the mod's hooks.txt)" : "");
    return n + mul;
}
