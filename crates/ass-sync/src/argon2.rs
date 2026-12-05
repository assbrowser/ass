//! Pure-Rust RFC 7693 BLAKE2b and RFC 9106 Argon2id (`v=0x13`).
//!
//! Zero external crates and zero `unsafe` code, compatible with Chromium GN's
//! `rust_static_library`. Verified against official RFC 7693 and RFC 9106
//! Section 5.3 known-answer test vectors.

use crate::crypto::zeroize_bytes;

/// OWASP / RFC 9106 recommended parameters for Vault v2 KEK derivation (64 MiB, 3 passes, 1 lane).
pub const DEFAULT_ARGON2_MEMORY_KIB: u32 = 65_536;
pub const DEFAULT_ARGON2_ITERATIONS: u32 = 3;
pub const DEFAULT_ARGON2_PARALLELISM: u32 = 1;

pub const MIN_ARGON2_MEMORY_KIB: u32 = 8;
pub const MAX_ARGON2_MEMORY_KIB: u32 = 524_288;
pub const MIN_ARGON2_ITERATIONS: u32 = 1;
pub const MAX_ARGON2_ITERATIONS: u32 = 64;
pub const MIN_ARGON2_PARALLELISM: u32 = 1;
pub const MAX_ARGON2_PARALLELISM: u32 = 16;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Argon2Params {
    pub memory_kib: u32,
    pub iterations: u32,
    pub parallelism: u32,
}

impl Default for Argon2Params {
    fn default() -> Self {
        Self {
            memory_kib: DEFAULT_ARGON2_MEMORY_KIB,
            iterations: DEFAULT_ARGON2_ITERATIONS,
            parallelism: DEFAULT_ARGON2_PARALLELISM,
        }
    }
}

impl Argon2Params {
    pub fn validate(self) -> Result<(), &'static str> {
        if !(MIN_ARGON2_PARALLELISM..=MAX_ARGON2_PARALLELISM).contains(&self.parallelism) {
            return Err("invalid argon2 parallelism");
        }
        let min_mem = self
            .parallelism
            .saturating_mul(8)
            .max(MIN_ARGON2_MEMORY_KIB);
        if self.memory_kib < min_mem || self.memory_kib > MAX_ARGON2_MEMORY_KIB {
            return Err("invalid argon2 memory_kib");
        }
        if !(MIN_ARGON2_ITERATIONS..=MAX_ARGON2_ITERATIONS).contains(&self.iterations) {
            return Err("invalid argon2 iterations");
        }
        Ok(())
    }
}

// ============================================================================
// RFC 7693 BLAKE2b (1..=64 byte digest)
// ============================================================================

const BLAKE2B_IV: [u64; 8] = [
    0x6a09e667f3bcc908,
    0xbb67ae8584caa73b,
    0x3c6ef372fe94f82b,
    0xa54ff53a5f1d36f1,
    0x510e527fade682d1,
    0x9b05688c2b3e6c1f,
    0x1f83d9abfb41bd6b,
    0x5be0cd19137e2179,
];

const BLAKE2B_SIGMA: [[usize; 16]; 12] = [
    [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
    [14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3],
    [11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4],
    [7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8],
    [9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13],
    [2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9],
    [12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11],
    [13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10],
    [6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5],
    [10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0],
    [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
    [14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3],
];

struct Blake2b {
    h: [u64; 8],
    t: u128,
    buf: [u8; 128],
    buf_len: usize,
    out_len: usize,
}

impl Blake2b {
    fn new(out_len: usize) -> Self {
        assert!((1..=64).contains(&out_len));
        let mut h = BLAKE2B_IV;
        h[0] ^= 0x0101_0000 ^ (out_len as u64);
        Self {
            h,
            t: 0,
            buf: [0u8; 128],
            buf_len: 0,
            out_len,
        }
    }

    fn update(&mut self, mut data: &[u8]) {
        while !data.is_empty() {
            if self.buf_len == 128 {
                self.t += 128;
                let block = self.buf;
                self.compress(&block, false);
                self.buf_len = 0;
            }
            let take = (128 - self.buf_len).min(data.len());
            self.buf[self.buf_len..self.buf_len + take].copy_from_slice(&data[..take]);
            self.buf_len += take;
            data = &data[take..];
        }
    }

    fn finalize(mut self) -> Vec<u8> {
        self.t += self.buf_len as u128;
        for b in &mut self.buf[self.buf_len..] {
            *b = 0;
        }
        let block = self.buf;
        self.compress(&block, true);
        let mut out = vec![0u8; self.out_len];
        let mut full = [0u8; 64];
        for (i, word) in self.h.iter().enumerate() {
            full[i * 8..(i + 1) * 8].copy_from_slice(&word.to_le_bytes());
        }
        out.copy_from_slice(&full[..self.out_len]);
        zeroize_bytes(&mut full);
        zeroize_bytes(&mut self.buf);
        self.h.fill(0);
        out
    }

    fn compress(&mut self, block: &[u8; 128], last: bool) {
        let mut m = [0u64; 16];
        for i in 0..16 {
            m[i] = u64::from_le_bytes(block[i * 8..(i + 1) * 8].try_into().unwrap());
        }
        let mut v = [0u64; 16];
        v[..8].copy_from_slice(&self.h);
        v[8..].copy_from_slice(&BLAKE2B_IV);
        v[12] ^= self.t as u64;
        v[13] ^= (self.t >> 64) as u64;
        if last {
            v[14] = !v[14];
        }

        #[inline(always)]
        fn g(v: &mut [u64; 16], a: usize, b: usize, c: usize, d: usize, x: u64, y: u64) {
            v[a] = v[a].wrapping_add(v[b]).wrapping_add(x);
            v[d] = (v[d] ^ v[a]).rotate_right(32);
            v[c] = v[c].wrapping_add(v[d]);
            v[b] = (v[b] ^ v[c]).rotate_right(24);
            v[a] = v[a].wrapping_add(v[b]).wrapping_add(y);
            v[d] = (v[d] ^ v[a]).rotate_right(16);
            v[c] = v[c].wrapping_add(v[d]);
            v[b] = (v[b] ^ v[c]).rotate_right(63);
        }

        for s in &BLAKE2B_SIGMA {
            g(&mut v, 0, 4, 8, 12, m[s[0]], m[s[1]]);
            g(&mut v, 1, 5, 9, 13, m[s[2]], m[s[3]]);
            g(&mut v, 2, 6, 10, 14, m[s[4]], m[s[5]]);
            g(&mut v, 3, 7, 11, 15, m[s[6]], m[s[7]]);
            g(&mut v, 0, 5, 10, 15, m[s[8]], m[s[9]]);
            g(&mut v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
            g(&mut v, 2, 7, 8, 13, m[s[12]], m[s[13]]);
            g(&mut v, 3, 4, 9, 14, m[s[14]], m[s[15]]);
        }

        for i in 0..8 {
            self.h[i] ^= v[i] ^ v[i + 8];
        }
    }
}

pub fn blake2b(out_len: usize, input: &[u8]) -> Vec<u8> {
    let mut hasher = Blake2b::new(out_len);
    hasher.update(input);
    hasher.finalize()
}

/// Variable-length hash function `H'` from RFC 9106 Section 3.3.
fn blake2b_long(out_len: usize, input: &[u8]) -> Vec<u8> {
    let len_le = (out_len as u32).to_le_bytes();
    if out_len <= 64 {
        let mut h = Blake2b::new(out_len);
        h.update(&len_le);
        h.update(input);
        return h.finalize();
    }

    let mut out = Vec::with_capacity(out_len);
    let mut h0 = Blake2b::new(64);
    h0.update(&len_le);
    h0.update(input);
    let mut v = h0.finalize();
    out.extend_from_slice(&v[..32]);

    let mut remaining = out_len - 32;
    while remaining > 64 {
        v = blake2b(64, &v);
        out.extend_from_slice(&v[..32]);
        remaining -= 32;
    }
    let last = blake2b(remaining, &v);
    out.extend_from_slice(&last);
    zeroize_bytes(&mut v);
    out
}

// ============================================================================
// RFC 9106 Argon2id (type = 2, version = 0x13)
// ============================================================================

const ARGON2_TYPE_ID: u32 = 2;
const ARGON2_VERSION_13: u32 = 0x13;
const SYNC_POINTS: usize = 4;

#[derive(Clone)]
struct Block([u64; 128]);

impl Block {
    fn zero() -> Self {
        Self([0u64; 128])
    }

    fn from_bytes(bytes: &[u8]) -> Self {
        assert_eq!(bytes.len(), 1024);
        let mut words = [0u64; 128];
        for i in 0..128 {
            words[i] = u64::from_le_bytes(bytes[i * 8..(i + 1) * 8].try_into().unwrap());
        }
        Self(words)
    }

    fn to_bytes(&self) -> [u8; 1024] {
        let mut out = [0u8; 1024];
        for i in 0..128 {
            out[i * 8..(i + 1) * 8].copy_from_slice(&self.0[i].to_le_bytes());
        }
        out
    }

    fn xor_assign(&mut self, other: &Block) {
        for (a, b) in self.0.iter_mut().zip(other.0.iter()) {
            *a ^= *b;
        }
    }

    fn zeroize(&mut self) {
        self.0.fill(0);
        std::hint::black_box(&self.0);
    }
}

#[inline(always)]
fn f_blamka(x: u64, y: u64) -> u64 {
    let x_lo = x & 0xffff_ffff;
    let y_lo = y & 0xffff_ffff;
    x.wrapping_add(y)
        .wrapping_add(2u64.wrapping_mul(x_lo.wrapping_mul(y_lo)))
}

#[inline(always)]
fn g_blamka(v: &mut [u64; 128], a: usize, b: usize, c: usize, d: usize) {
    v[a] = f_blamka(v[a], v[b]);
    v[d] = (v[d] ^ v[a]).rotate_right(32);
    v[c] = f_blamka(v[c], v[d]);
    v[b] = (v[b] ^ v[c]).rotate_right(24);
    v[a] = f_blamka(v[a], v[b]);
    v[d] = (v[d] ^ v[a]).rotate_right(16);
    v[c] = f_blamka(v[c], v[d]);
    v[b] = (v[b] ^ v[c]).rotate_right(63);
}

#[inline(always)]
fn permute_p(v: &mut [u64; 128], i: [usize; 16]) {
    g_blamka(v, i[0], i[4], i[8], i[12]);
    g_blamka(v, i[1], i[5], i[9], i[13]);
    g_blamka(v, i[2], i[6], i[10], i[14]);
    g_blamka(v, i[3], i[7], i[11], i[15]);
    g_blamka(v, i[0], i[5], i[10], i[15]);
    g_blamka(v, i[1], i[6], i[11], i[12]);
    g_blamka(v, i[2], i[7], i[8], i[13]);
    g_blamka(v, i[3], i[4], i[9], i[14]);
}

/// Compression function `G(X, Y)` from RFC 9106 Section 3.5.
fn compress_g(x: &Block, y: &Block) -> Block {
    let mut r = [0u64; 128];
    for (dst, (&xv, &yv)) in r.iter_mut().zip(x.0.iter().zip(y.0.iter())) {
        *dst = xv ^ yv;
    }
    let mut z = r;
    // Row-wise P on 8 rows of 16 64-bit words
    for row in 0..8 {
        let base = row * 16;
        permute_p(
            &mut z,
            [
                base,
                base + 1,
                base + 2,
                base + 3,
                base + 4,
                base + 5,
                base + 6,
                base + 7,
                base + 8,
                base + 9,
                base + 10,
                base + 11,
                base + 12,
                base + 13,
                base + 14,
                base + 15,
            ],
        );
    }
    // Column-wise P on 8 column-pairs (each pair is 2 adjacent words across 8 rows)
    for col in 0..8 {
        let c = col * 2;
        permute_p(
            &mut z,
            [
                c,
                c + 1,
                16 + c,
                16 + c + 1,
                32 + c,
                32 + c + 1,
                48 + c,
                48 + c + 1,
                64 + c,
                64 + c + 1,
                80 + c,
                80 + c + 1,
                96 + c,
                96 + c + 1,
                112 + c,
                112 + c + 1,
            ],
        );
    }
    for i in 0..128 {
        z[i] ^= r[i];
    }
    Block(z)
}

fn generate_addresses(
    pass: u64,
    lane: u64,
    slice: u64,
    m_prime: u64,
    iterations: u64,
    counter: u64,
) -> Block {
    let zero = Block::zero();
    let mut input = Block::zero();
    input.0[0] = pass;
    input.0[1] = lane;
    input.0[2] = slice;
    input.0[3] = m_prime;
    input.0[4] = iterations;
    input.0[5] = ARGON2_TYPE_ID as u64;
    input.0[6] = counter;
    let first = compress_g(&zero, &input);
    compress_g(&zero, &first)
}

fn index_alpha(
    pass: usize,
    slice: usize,
    index: usize,
    same_lane: bool,
    lane_length: usize,
    segment_length: usize,
    j1: u32,
) -> usize {
    let reference_area_size = if pass == 0 {
        if slice == 0 {
            index - 1
        } else if same_lane {
            slice * segment_length + index - 1
        } else {
            slice * segment_length - usize::from(index == 0)
        }
    } else if same_lane {
        lane_length - segment_length + index - 1
    } else {
        lane_length - segment_length - usize::from(index == 0)
    };

    let mut rel_pos = j1 as u64;
    rel_pos = (rel_pos * rel_pos) >> 32;
    rel_pos = reference_area_size as u64 - 1 - ((reference_area_size as u64 * rel_pos) >> 32);

    let start_pos = if pass != 0 && slice != SYNC_POINTS - 1 {
        (slice + 1) * segment_length
    } else {
        0
    };
    (start_pos + rel_pos as usize) % lane_length
}

/// Derives a variable-length tag using RFC 9106 Argon2id (`v=0x13`).
pub fn argon2id_raw(
    password: &[u8],
    salt: &[u8],
    secret: &[u8],
    associated_data: &[u8],
    params: Argon2Params,
    out_len: usize,
) -> Result<Vec<u8>, &'static str> {
    params.validate()?;
    if salt.len() < 8 {
        return Err("argon2 salt must be at least 8 bytes");
    }
    if !(4..=64).contains(&out_len) {
        return Err("invalid argon2 output length");
    }

    let p = params.parallelism as usize;
    let t = params.iterations as usize;
    let m = params.memory_kib as usize;
    let m_prime = 4 * p * (m / (4 * p));
    let q = m_prime / p;
    let segment_length = q / SYNC_POINTS;

    // H_0 = H^{64}(LE32(p) || LE32(T) || LE32(m) || LE32(t) || LE32(v) || LE32(y) || ...)
    let mut h0_hasher = Blake2b::new(64);
    h0_hasher.update(&(params.parallelism).to_le_bytes());
    h0_hasher.update(&(out_len as u32).to_le_bytes());
    h0_hasher.update(&(params.memory_kib).to_le_bytes());
    h0_hasher.update(&(params.iterations).to_le_bytes());
    h0_hasher.update(&ARGON2_VERSION_13.to_le_bytes());
    h0_hasher.update(&ARGON2_TYPE_ID.to_le_bytes());
    h0_hasher.update(&(password.len() as u32).to_le_bytes());
    h0_hasher.update(password);
    h0_hasher.update(&(salt.len() as u32).to_le_bytes());
    h0_hasher.update(salt);
    h0_hasher.update(&(secret.len() as u32).to_le_bytes());
    h0_hasher.update(secret);
    h0_hasher.update(&(associated_data.len() as u32).to_le_bytes());
    h0_hasher.update(associated_data);
    let mut h0 = h0_hasher.finalize();

    let mut mem = vec![Block::zero(); m_prime];

    // Initialize first 2 blocks of each lane: B[i][0] and B[i][1]
    let mut seed_buf = [0u8; 72];
    seed_buf[..64].copy_from_slice(&h0);
    for lane in 0..p {
        seed_buf[64..68].copy_from_slice(&0u32.to_le_bytes());
        seed_buf[68..72].copy_from_slice(&(lane as u32).to_le_bytes());
        let mut b0 = blake2b_long(1024, &seed_buf);
        mem[lane * q] = Block::from_bytes(&b0);
        zeroize_bytes(&mut b0);

        seed_buf[64..68].copy_from_slice(&1u32.to_le_bytes());
        let mut b1 = blake2b_long(1024, &seed_buf);
        mem[lane * q + 1] = Block::from_bytes(&b1);
        zeroize_bytes(&mut b1);
    }
    zeroize_bytes(&mut seed_buf);
    zeroize_bytes(&mut h0);

    // Fill passes & slices
    for pass in 0..t {
        for slice in 0..SYNC_POINTS {
            let data_independent = pass == 0 && slice < 2;
            for lane in 0..p {
                let mut addr_block = Block::zero();
                let mut addr_counter = 0u64;

                let start_idx = if pass == 0 && slice == 0 { 2 } else { 0 };
                for idx in start_idx..segment_length {
                    let cur_col = slice * segment_length + idx;
                    let prev_col = if cur_col == 0 { q - 1 } else { cur_col - 1 };

                    let (j1, j2) = if data_independent {
                        let slot = idx % 128;
                        if slot == 0 || (pass == 0 && slice == 0 && idx == 2) {
                            addr_counter += 1;
                            addr_block = generate_addresses(
                                pass as u64,
                                lane as u64,
                                slice as u64,
                                m_prime as u64,
                                t as u64,
                                addr_counter,
                            );
                        }
                        let w = addr_block.0[slot];
                        (w as u32, (w >> 32) as u32)
                    } else {
                        let w = mem[lane * q + prev_col].0[0];
                        (w as u32, (w >> 32) as u32)
                    };

                    let mut ref_lane = (j2 as usize) % p;
                    if pass == 0 && slice == 0 {
                        ref_lane = lane;
                    }
                    let same_lane = ref_lane == lane;
                    let ref_col = index_alpha(pass, slice, idx, same_lane, q, segment_length, j1);

                    let compressed =
                        compress_g(&mem[lane * q + prev_col], &mem[ref_lane * q + ref_col]);
                    if pass == 0 {
                        mem[lane * q + cur_col] = compressed;
                    } else {
                        mem[lane * q + cur_col].xor_assign(&compressed);
                    }
                }
                addr_block.zeroize();
            }
        }
    }

    // Final block C = B[0][q-1] XOR B[1][q-1] ... XOR B[p-1][q-1]
    let mut final_block = mem[q - 1].clone();
    for lane in 1..p {
        final_block.xor_assign(&mem[lane * q + q - 1]);
    }
    let mut final_bytes = final_block.to_bytes();
    let tag = blake2b_long(out_len, &final_bytes);

    zeroize_bytes(&mut final_bytes);
    final_block.zeroize();
    for b in &mut mem {
        b.zeroize();
    }
    Ok(tag)
}

/// Derives a 256-bit Key Encryption Key (KEK) from `passphrase` and `salt` using Argon2id.
pub fn derive_key_argon2id(
    passphrase: &[u8],
    salt: &[u8],
    params: Argon2Params,
) -> Result<[u8; 32], &'static str> {
    let mut tag = argon2id_raw(passphrase, salt, &[], &[], params, 32)?;
    let mut out = [0u8; 32];
    out.copy_from_slice(&tag);
    zeroize_bytes(&mut tag);
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex_encode(bytes: &[u8]) -> String {
        let mut s = String::with_capacity(bytes.len() * 2);
        for b in bytes {
            use std::fmt::Write as _;
            let _ = write!(&mut s, "{b:02x}");
        }
        s
    }

    #[test]
    fn blake2b_rfc_7693_vectors() {
        // RFC 7693 Appendix A: BLAKE2b-512("abc")
        let d = blake2b(64, b"abc");
        assert_eq!(
            hex_encode(&d),
            "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"
        );
        // Empty string BLAKE2b-512("")
        let e = blake2b(64, b"");
        assert_eq!(
            hex_encode(&e),
            "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce"
        );
    }

    #[test]
    fn argon2id_rfc_9106_section_5_3_vector() {
        // Official RFC 9106 Section 5.3 Argon2id test vector:
        // p=4, T=32, m=32, t=3, v=0x13
        let password = [0x01u8; 32];
        let salt = [0x02u8; 16];
        let secret = [0x03u8; 8];
        let ad = [0x04u8; 12];
        let params = Argon2Params {
            memory_kib: 32,
            iterations: 3,
            parallelism: 4,
        };
        let tag = argon2id_raw(&password, &salt, &secret, &ad, params, 32).unwrap();
        assert_eq!(
            hex_encode(&tag),
            "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"
        );
    }

    #[test]
    fn argon2id_single_lane_key_derivation_and_validation() {
        let params = Argon2Params {
            memory_kib: 1024,
            iterations: 2,
            parallelism: 1,
        };
        let k1 = derive_key_argon2id(b"correct horse battery staple", b"0123456789abcdef", params)
            .unwrap();
        let k2 = derive_key_argon2id(b"correct horse battery staple", b"0123456789abcdef", params)
            .unwrap();
        let k3 = derive_key_argon2id(b"different passphrase", b"0123456789abcdef", params).unwrap();
        assert_eq!(k1, k2);
        assert_ne!(k1, k3);

        assert!(derive_key_argon2id(b"pw", b"short", params).is_err());
        assert!(
            Argon2Params {
                memory_kib: 4,
                iterations: 1,
                parallelism: 1
            }
            .validate()
            .is_err()
        );
    }
}
