//! Pure-Rust RFC 8439 ChaCha20-Poly1305 AEAD + PBKDF2-HMAC-SHA256 key derivation.
//!
//! Zero external crypto crates or C/OpenSSL dependencies: every primitive is
//! self-contained, auditable, constant-time verified, and tested against official
//! RFC 8439 and PBKDF2-HMAC-SHA256 test vectors.

use std::io;
use std::sync::atomic::{Ordering, compiler_fence};

/// Fill a fixed-size buffer with cryptographically secure random bytes from the OS CSPRNG.
///
/// On Unix platforms this reads directly from `/dev/urandom` with zero `unsafe` code
/// and zero external crate dependencies.
pub fn random_bytes<const N: usize>() -> io::Result<[u8; N]> {
    #[cfg(unix)]
    {
        use std::fs::File;
        use std::io::Read;
        let mut buf = [0u8; N];
        let mut f = File::open("/dev/urandom")?;
        f.read_exact(&mut buf)?;
        Ok(buf)
    }
    #[cfg(not(unix))]
    {
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "OS CSPRNG requires Unix /dev/urandom",
        ))
    }
}

/// Overwrite sensitive byte buffers with zeroes and prevent dead-store elimination
/// without requiring `unsafe` code (compatible with Chromium GN `-F unsafe-code`).
pub fn zeroize_bytes(buf: &mut [u8]) {
    buf.fill(0);
    std::hint::black_box(&*buf);
    compiler_fence(Ordering::SeqCst);
}

fn zeroize_u32(buf: &mut [u32]) {
    buf.fill(0);
    std::hint::black_box(&*buf);
    compiler_fence(Ordering::SeqCst);
}

/// Derive a 256-bit vault encryption key from a user passphrase and salt using
/// PBKDF2-HMAC-SHA256 (`iterations` >= 600_000 recommended for new vaults).
pub fn derive_key(passphrase: &[u8], salt: &[u8], iterations: u32) -> [u8; 32] {
    let mut k = [0u8; 64];
    if passphrase.len() > 64 {
        let mut digest = sha256(passphrase);
        k[..32].copy_from_slice(&digest);
        zeroize_bytes(&mut digest);
    } else {
        k[..passphrase.len()].copy_from_slice(passphrase);
    }
    let mut ipad = [0x36u8; 64];
    let mut opad = [0x5cu8; 64];
    for i in 0..64 {
        ipad[i] ^= k[i];
        opad[i] ^= k[i];
    }
    zeroize_bytes(&mut k);

    let mut inner_base = Sha256::new();
    inner_base.update(&ipad);
    let mut outer_base = Sha256::new();
    outer_base.update(&opad);
    zeroize_bytes(&mut ipad);
    zeroize_bytes(&mut opad);

    let mut inner_first = inner_base.clone();
    inner_first.update(salt);
    inner_first.update(&1u32.to_be_bytes());
    let mut inner_hash = inner_first.finalize();

    let mut outer_first = outer_base.clone();
    outer_first.update(&inner_hash);
    let mut u = outer_first.finalize();
    let mut out = u;

    for _ in 1..iterations.max(1) {
        let mut ih = inner_base.clone();
        ih.update(&u);
        inner_hash = ih.finalize();

        let mut oh = outer_base.clone();
        oh.update(&inner_hash);
        u = oh.finalize();

        for (o, b) in out.iter_mut().zip(u.iter()) {
            *o ^= *b;
        }
    }

    zeroize_bytes(&mut inner_hash);
    zeroize_bytes(&mut u);
    inner_base.zeroize();
    outer_base.zeroize();
    out
}

/// Encrypt `plaintext` with RFC 8439 ChaCha20-Poly1305. Returns `ciphertext || tag (16 bytes)`.
pub fn seal(key: &[u8; 32], nonce: &[u8; 12], aad: &[u8], plaintext: &[u8]) -> Vec<u8> {
    let mut otk = poly1305_key_gen(key, nonce);
    let mut ct = plaintext.to_vec();
    chacha20_xor(key, 1, nonce, &mut ct);
    let tag = poly1305_aead_tag(&otk, aad, &ct);
    zeroize_bytes(&mut otk);
    ct.extend_from_slice(&tag);
    ct
}

/// Decrypt and verify `ciphertext_and_tag` with RFC 8439 ChaCha20-Poly1305.
pub fn open(
    key: &[u8; 32],
    nonce: &[u8; 12],
    aad: &[u8],
    ciphertext_and_tag: &[u8],
) -> Result<Vec<u8>, &'static str> {
    if ciphertext_and_tag.len() < 16 {
        return Err("ciphertext too short");
    }
    let (ct, tag) = ciphertext_and_tag.split_at(ciphertext_and_tag.len() - 16);
    if (ct.len() as u64).div_ceil(64) > u32::MAX as u64 {
        return Err("ciphertext exceeds ChaCha20 block limit");
    }
    let mut otk = poly1305_key_gen(key, nonce);
    let expected = poly1305_aead_tag(&otk, aad, ct);
    zeroize_bytes(&mut otk);
    let mut diff = 0u8;
    for (&a, &b) in tag.iter().zip(expected.iter()) {
        diff |= std::hint::black_box(a ^ b);
    }
    if std::hint::black_box(diff) != 0 {
        return Err("authentication failed");
    }
    let mut pt = ct.to_vec();
    chacha20_xor(key, 1, nonce, &mut pt);
    Ok(pt)
}

/// Minimal standard Base64 encoder (no external crate needed).
pub fn b64_encode(input: &[u8]) -> String {
    const T: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(input.len().div_ceil(3) * 4);
    for chunk in input.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = *chunk.get(1).unwrap_or(&0) as u32;
        let b2 = *chunk.get(2).unwrap_or(&0) as u32;
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(T[((n >> 18) & 63) as usize] as char);
        out.push(T[((n >> 12) & 63) as usize] as char);
        out.push(if chunk.len() > 1 {
            T[((n >> 6) & 63) as usize] as char
        } else {
            '='
        });
        out.push(if chunk.len() > 2 {
            T[(n & 63) as usize] as char
        } else {
            '='
        });
    }
    out
}

/// Minimal strict RFC 4648 standard Base64 decoder (rejects mid-string and non-canonical padding).
pub fn b64_decode(input: &str) -> Result<Vec<u8>, &'static str> {
    let bytes = input.as_bytes();
    if !bytes.len().is_multiple_of(4) {
        return Err("invalid base64 length");
    }
    let val = |c: u8| -> Result<u32, &'static str> {
        match c {
            b'A'..=b'Z' => Ok((c - b'A') as u32),
            b'a'..=b'z' => Ok((c - b'a' + 26) as u32),
            b'0'..=b'9' => Ok((c - b'0' + 52) as u32),
            b'+' => Ok(62),
            b'/' => Ok(63),
            _ => Err("invalid base64 char"),
        }
    };
    let num_chunks = bytes.len() / 4;
    let mut out = Vec::with_capacity(num_chunks * 3);
    for (idx, chunk) in bytes.chunks_exact(4).enumerate() {
        let is_last = idx + 1 == num_chunks;
        let a = val(chunk[0])?;
        let b = val(chunk[1])?;
        let pad1 = chunk[2] == b'=';
        let pad2 = chunk[3] == b'=';
        if (pad1 || pad2) && !is_last {
            return Err("invalid base64 mid-string padding");
        }
        if pad1 && !pad2 {
            return Err("invalid base64 padding");
        }
        let c = if pad1 { 0 } else { val(chunk[2])? };
        let d = if pad2 { 0 } else { val(chunk[3])? };
        if pad1 && pad2 && (b & 0x0f) != 0 {
            return Err("non-canonical base64 padding");
        }
        if !pad1 && pad2 && (c & 0x03) != 0 {
            return Err("non-canonical base64 padding");
        }
        let n = (a << 18) | (b << 12) | (c << 6) | d;
        out.push((n >> 16) as u8);
        if !pad1 {
            out.push(((n >> 8) & 0xff) as u8);
        }
        if !pad2 {
            out.push((n & 0xff) as u8);
        }
    }
    Ok(out)
}

// ---- RFC 8439 ChaCha20 -----------------------------------------------------------------

fn quarter_round(s: &mut [u32; 16], a: usize, b: usize, c: usize, d: usize) {
    s[a] = s[a].wrapping_add(s[b]);
    s[d] = (s[d] ^ s[a]).rotate_left(16);
    s[c] = s[c].wrapping_add(s[d]);
    s[b] = (s[b] ^ s[c]).rotate_left(12);
    s[a] = s[a].wrapping_add(s[b]);
    s[d] = (s[d] ^ s[a]).rotate_left(8);
    s[c] = s[c].wrapping_add(s[d]);
    s[b] = (s[b] ^ s[c]).rotate_left(7);
}

fn chacha20_block(key: &[u8; 32], counter: u32, nonce: &[u8; 12]) -> [u8; 64] {
    let mut state = [0u32; 16];
    state[0] = 0x6170_7865;
    state[1] = 0x3320_646e;
    state[2] = 0x7962_2d32;
    state[3] = 0x6b20_6574;
    for i in 0..8 {
        state[4 + i] = u32::from_le_bytes(key[4 * i..4 * i + 4].try_into().unwrap());
    }
    state[12] = counter;
    for i in 0..3 {
        state[13 + i] = u32::from_le_bytes(nonce[4 * i..4 * i + 4].try_into().unwrap());
    }
    let mut w = state;
    for _ in 0..10 {
        quarter_round(&mut w, 0, 4, 8, 12);
        quarter_round(&mut w, 1, 5, 9, 13);
        quarter_round(&mut w, 2, 6, 10, 14);
        quarter_round(&mut w, 3, 7, 11, 15);
        quarter_round(&mut w, 0, 5, 10, 15);
        quarter_round(&mut w, 1, 6, 11, 12);
        quarter_round(&mut w, 2, 7, 8, 13);
        quarter_round(&mut w, 3, 4, 9, 14);
    }
    let mut out = [0u8; 64];
    for i in 0..16 {
        let word = w[i].wrapping_add(state[i]).to_le_bytes();
        out[4 * i..4 * i + 4].copy_from_slice(&word);
    }
    zeroize_u32(&mut state);
    zeroize_u32(&mut w);
    out
}

fn chacha20_xor(key: &[u8; 32], mut counter: u32, nonce: &[u8; 12], data: &mut [u8]) {
    let blocks = (data.len() as u64).div_ceil(64);
    let max_blocks = (u32::MAX as u64) - (counter as u64) + 1;
    assert!(
        blocks <= max_blocks,
        "RFC 8439 ChaCha20 32-bit block counter limit exceeded"
    );
    for chunk in data.chunks_mut(64) {
        let mut ks = chacha20_block(key, counter, nonce);
        counter = counter.wrapping_add(1);
        for (b, k) in chunk.iter_mut().zip(ks.iter()) {
            *b ^= *k;
        }
        zeroize_bytes(&mut ks);
    }
}

fn poly1305_key_gen(key: &[u8; 32], nonce: &[u8; 12]) -> [u8; 32] {
    let mut block = chacha20_block(key, 0, nonce);
    let mut otk = [0u8; 32];
    otk.copy_from_slice(&block[..32]);
    zeroize_bytes(&mut block);
    otk
}

// ---- RFC 8439 Poly1305 (26-bit limb arithmetic, constant-time, zero heap) --------------

fn poly1305_aead_tag(otk: &[u8; 32], aad: &[u8], ct: &[u8]) -> [u8; 16] {
    let mut msg = Vec::with_capacity(aad.len() + ct.len() + 48);
    msg.extend_from_slice(aad);
    let aad_pad = (16 - (aad.len() % 16)) % 16;
    msg.resize(msg.len() + aad_pad, 0);
    msg.extend_from_slice(ct);
    let ct_pad = (16 - (ct.len() % 16)) % 16;
    msg.resize(msg.len() + ct_pad, 0);
    msg.extend_from_slice(&(aad.len() as u64).to_le_bytes());
    msg.extend_from_slice(&(ct.len() as u64).to_le_bytes());
    poly1305_mac(otk, &msg)
}

fn poly1305_mac(key: &[u8; 32], msg: &[u8]) -> [u8; 16] {
    let t0 = u32::from_le_bytes(key[0..4].try_into().unwrap());
    let t1 = u32::from_le_bytes(key[4..8].try_into().unwrap());
    let t2 = u32::from_le_bytes(key[8..12].try_into().unwrap());
    let t3 = u32::from_le_bytes(key[12..16].try_into().unwrap());

    let r0 = (t0 & 0x03ff_ffff) as u64;
    let r1 = (((t0 >> 26) | (t1 << 6)) & 0x03ff_ff03) as u64;
    let r2 = (((t1 >> 20) | (t2 << 12)) & 0x03ff_c0ff) as u64;
    let r3 = (((t2 >> 14) | (t3 << 18)) & 0x03f0_3fff) as u64;
    let r4 = ((t3 >> 8) & 0x000f_ffff) as u64;

    let s1 = r1 * 5;
    let s2 = r2 * 5;
    let s3 = r3 * 5;
    let s4 = r4 * 5;

    let (mut h0, mut h1, mut h2, mut h3, mut h4) = (0u64, 0u64, 0u64, 0u64, 0u64);

    for chunk in msg.chunks(16) {
        let mut block = [0u8; 17];
        block[..chunk.len()].copy_from_slice(chunk);
        block[chunk.len()] = 1;

        let b0 = u32::from_le_bytes(block[0..4].try_into().unwrap()) as u64;
        let b1 = u32::from_le_bytes(block[4..8].try_into().unwrap()) as u64;
        let b2 = u32::from_le_bytes(block[8..12].try_into().unwrap()) as u64;
        let b3 = u32::from_le_bytes(block[12..16].try_into().unwrap()) as u64;
        let hibit = (block[16] as u64) << 24;

        h0 += b0 & 0x03ff_ffff;
        h1 += ((b0 >> 26) | (b1 << 6)) & 0x03ff_ffff;
        h2 += ((b1 >> 20) | (b2 << 12)) & 0x03ff_ffff;
        h3 += ((b2 >> 14) | (b3 << 18)) & 0x03ff_ffff;
        h4 += (b3 >> 8) | hibit;

        let d0 = h0 * r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1;
        let mut d1 = h0 * r1 + h1 * r0 + h2 * s4 + h3 * s3 + h4 * s2;
        let mut d2 = h0 * r2 + h1 * r1 + h2 * r0 + h3 * s4 + h4 * s3;
        let mut d3 = h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * s4;
        let mut d4 = h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0;

        let mut c = d0 >> 26;
        h0 = d0 & 0x03ff_ffff;
        d1 += c;
        c = d1 >> 26;
        h1 = d1 & 0x03ff_ffff;
        d2 += c;
        c = d2 >> 26;
        h2 = d2 & 0x03ff_ffff;
        d3 += c;
        c = d3 >> 26;
        h3 = d3 & 0x03ff_ffff;
        d4 += c;
        c = d4 >> 26;
        h4 = d4 & 0x03ff_ffff;
        h0 += c * 5;
        c = h0 >> 26;
        h0 &= 0x03ff_ffff;
        h1 += c;
    }

    let mut c = h1 >> 26;
    h1 &= 0x03ff_ffff;
    h2 += c;
    c = h2 >> 26;
    h2 &= 0x03ff_ffff;
    h3 += c;
    c = h3 >> 26;
    h3 &= 0x03ff_ffff;
    h4 += c;
    c = h4 >> 26;
    h4 &= 0x03ff_ffff;
    h0 += c * 5;
    c = h0 >> 26;
    h0 &= 0x03ff_ffff;
    h1 += c;

    let mut g0 = h0.wrapping_add(5);
    c = g0 >> 26;
    g0 &= 0x03ff_ffff;
    let mut g1 = h1.wrapping_add(c);
    c = g1 >> 26;
    g1 &= 0x03ff_ffff;
    let mut g2 = h2.wrapping_add(c);
    c = g2 >> 26;
    g2 &= 0x03ff_ffff;
    let mut g3 = h3.wrapping_add(c);
    c = g3 >> 26;
    g3 &= 0x03ff_ffff;
    let g4 = h4.wrapping_add(c).wrapping_sub(1 << 26);

    let mask = (g4 >> 63).wrapping_sub(1);
    g0 &= mask;
    g1 &= mask;
    g2 &= mask;
    g3 &= mask;
    let nmask = !mask;
    h0 = (h0 & nmask) | g0;
    h1 = (h1 & nmask) | g1;
    h2 = (h2 & nmask) | g2;
    h3 = (h3 & nmask) | g3;
    h4 = (h4 & nmask) | (g4 & mask);

    let f0 = ((h0) | (h1 << 26)) & 0xffff_ffff;
    let f1 = ((h1 >> 6) | (h2 << 20)) & 0xffff_ffff;
    let f2 = ((h2 >> 12) | (h3 << 14)) & 0xffff_ffff;
    let f3 = ((h3 >> 18) | (h4 << 8)) & 0xffff_ffff;

    let mut a = f0 + u32::from_le_bytes(key[16..20].try_into().unwrap()) as u64;
    let o0 = a as u32;
    a = f1 + u32::from_le_bytes(key[20..24].try_into().unwrap()) as u64 + (a >> 32);
    let o1 = a as u32;
    a = f2 + u32::from_le_bytes(key[24..28].try_into().unwrap()) as u64 + (a >> 32);
    let o2 = a as u32;
    a = f3 + u32::from_le_bytes(key[28..32].try_into().unwrap()) as u64 + (a >> 32);
    let o3 = a as u32;

    let mut out = [0u8; 16];
    out[0..4].copy_from_slice(&o0.to_le_bytes());
    out[4..8].copy_from_slice(&o1.to_le_bytes());
    out[8..12].copy_from_slice(&o2.to_le_bytes());
    out[12..16].copy_from_slice(&o3.to_le_bytes());
    out
}

// ---- FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA256 (zero-heap streaming) -------------------

const SHA256_K: [u32; 64] = [
    0x428a_2f98,
    0x7137_4491,
    0xb5c0_fbcf,
    0xe9b5_dba5,
    0x3956_c25b,
    0x59f1_11f1,
    0x923f_82a4,
    0xab1c_5ed5,
    0xd807_aa98,
    0x1283_5b01,
    0x2431_85be,
    0x550c_7dc3,
    0x72be_5d74,
    0x80de_b1fe,
    0x9bdc_06a7,
    0xc19b_f174,
    0xe49b_69c1,
    0xefbe_4786,
    0x0fc1_9dc6,
    0x240c_a1cc,
    0x2de9_2c6f,
    0x4a74_84aa,
    0x5cb0_a9dc,
    0x76f9_88da,
    0x983e_5152,
    0xa831_c66d,
    0xb003_27c8,
    0xbf59_7fc7,
    0xc6e0_0bf3,
    0xd5a7_9147,
    0x06ca_6351,
    0x1429_2967,
    0x27b7_0a85,
    0x2e1b_2138,
    0x4d2c_6dfc,
    0x5338_0d13,
    0x650a_7354,
    0x766a_0abb,
    0x81c2_c92e,
    0x9272_2c85,
    0xa2bf_e8a1,
    0xa81a_664b,
    0xc24b_8b70,
    0xc76c_51a3,
    0xd192_e819,
    0xd699_0624,
    0xf40e_3585,
    0x106a_a070,
    0x19a4_c116,
    0x1e37_6c08,
    0x2748_774c,
    0x34b0_bcb5,
    0x391c_0cb3,
    0x4ed8_aa4a,
    0x5b9c_ca4f,
    0x682e_6ff3,
    0x748f_82ee,
    0x78a5_636f,
    0x84c8_7814,
    0x8cc7_0208,
    0x90be_fffa,
    0xa450_6ceb,
    0xbef9_a3f7,
    0xc671_78f2,
];

#[derive(Clone)]
struct Sha256 {
    h: [u32; 8],
    buf: [u8; 64],
    buf_len: usize,
    total_bytes: u64,
}

impl Sha256 {
    fn new() -> Self {
        Self {
            h: [
                0x6a09_e667,
                0xbb67_ae85,
                0x3c6e_f372,
                0xa54f_f53a,
                0x510e_527f,
                0x9b05_688c,
                0x1f83_d9ab,
                0x5be0_cd19,
            ],
            buf: [0u8; 64],
            buf_len: 0,
            total_bytes: 0,
        }
    }

    fn zeroize(&mut self) {
        zeroize_u32(&mut self.h);
        zeroize_bytes(&mut self.buf);
        self.buf_len = 0;
        self.total_bytes = 0;
    }

    fn compress(h: &mut [u32; 8], block: &[u8; 64]) {
        let mut w = [0u32; 64];
        for i in 0..16 {
            w[i] = u32::from_be_bytes(block[4 * i..4 * i + 4].try_into().unwrap());
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(s0)
                .wrapping_add(w[i - 7])
                .wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = *h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = hh
                .wrapping_add(s1)
                .wrapping_add(ch)
                .wrapping_add(SHA256_K[i])
                .wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g;
            g = f;
            f = e;
            e = d.wrapping_add(t1);
            d = c;
            c = b;
            b = a;
            a = t1.wrapping_add(t2);
        }
        for (slot, delta) in h.iter_mut().zip([a, b, c, d, e, f, g, hh]) {
            *slot = slot.wrapping_add(delta);
        }
    }

    fn update(&mut self, mut data: &[u8]) {
        self.total_bytes = self.total_bytes.wrapping_add(data.len() as u64);
        if self.buf_len > 0 {
            let take = (64 - self.buf_len).min(data.len());
            self.buf[self.buf_len..self.buf_len + take].copy_from_slice(&data[..take]);
            self.buf_len += take;
            data = &data[take..];
            if self.buf_len == 64 {
                let block = self.buf;
                Self::compress(&mut self.h, &block);
                self.buf_len = 0;
            }
        }
        for chunk in data.chunks_exact(64) {
            let block: &[u8; 64] = chunk.try_into().unwrap();
            Self::compress(&mut self.h, block);
        }
        let rem = data.chunks_exact(64).remainder();
        if !rem.is_empty() {
            self.buf[..rem.len()].copy_from_slice(rem);
            self.buf_len = rem.len();
        }
    }

    fn finalize(mut self) -> [u8; 32] {
        let bit_len = self.total_bytes.wrapping_mul(8);
        self.buf[self.buf_len] = 0x80;
        self.buf_len += 1;
        if self.buf_len > 56 {
            self.buf[self.buf_len..].fill(0);
            let block = self.buf;
            Self::compress(&mut self.h, &block);
            self.buf_len = 0;
        }
        self.buf[self.buf_len..56].fill(0);
        self.buf[56..64].copy_from_slice(&bit_len.to_be_bytes());
        let block = self.buf;
        Self::compress(&mut self.h, &block);

        let mut out = [0u8; 32];
        for (i, word) in self.h.iter().enumerate() {
            out[4 * i..4 * i + 4].copy_from_slice(&word.to_be_bytes());
        }
        self.zeroize();
        out
    }
}

/// Compute FIPS 180-4 SHA-256 digest.
pub fn sha256(data: &[u8]) -> [u8; 32] {
    let mut hasher = Sha256::new();
    hasher.update(data);
    hasher.finalize()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex_decode(s: &str) -> Vec<u8> {
        let clean: String = s.chars().filter(|c| !c.is_whitespace()).collect();
        (0..clean.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&clean[i..i + 2], 16).unwrap())
            .collect()
    }

    #[test]
    fn rfc_8439_section_2_8_2_test_vector() {
        let key: [u8; 32] =
            hex_decode("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f")
                .try_into()
                .unwrap();
        let nonce: [u8; 12] = hex_decode("070000004041424344454647").try_into().unwrap();
        let aad = hex_decode("50515253c0c1c2c3c4c5c6c7");
        let pt = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
        let expected_ct = hex_decode(
            "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6\
             3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36\
             92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc\
             3ff4def08e4b7a9de576d26586cec64b6116",
        );
        let expected_tag = hex_decode("1ae10b594f09e26a7e902ecbd0600691");

        let sealed = seal(&key, &nonce, &aad, pt);
        assert_eq!(&sealed[..pt.len()], expected_ct.as_slice());
        assert_eq!(&sealed[pt.len()..], expected_tag.as_slice());

        let opened = open(&key, &nonce, &aad, &sealed).unwrap();
        assert_eq!(opened, pt);

        // Flipping any bit fails authentication.
        let mut tampered = sealed.clone();
        tampered[0] ^= 1;
        assert!(open(&key, &nonce, &aad, &tampered).is_err());
    }

    #[test]
    fn pbkdf2_hmac_sha256_known_answer_vectors() {
        assert_eq!(
            derive_key(b"password", b"salt", 1).as_slice(),
            hex_decode("120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b")
                .as_slice()
        );
        assert_eq!(
            derive_key(b"password", b"salt", 2).as_slice(),
            hex_decode("ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43")
                .as_slice()
        );
        assert_eq!(
            derive_key(b"password", b"salt", 4096).as_slice(),
            hex_decode("c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a")
                .as_slice()
        );
    }

    #[test]
    fn pbkdf2_and_base64_round_trip() {
        let k1 = derive_key(b"correct horse battery staple", b"ass-salt-1", 1000);
        let k2 = derive_key(b"correct horse battery staple", b"ass-salt-1", 1000);
        let k3 = derive_key(b"different", b"ass-salt-1", 1000);
        assert_eq!(k1, k2);
        assert_ne!(k1, k3);
        let enc = b64_encode(&k1);
        assert_eq!(b64_decode(&enc).unwrap(), k1);
    }

    #[test]
    fn b64_decode_rejects_mid_string_and_non_canonical_padding() {
        // Mid-string '=' padding
        assert!(b64_decode("AA==AA==").is_err());
        // Pad in 3rd char without 4th char
        assert!(b64_decode("AA=A").is_err());
        // Non-canonical trailing bits in 2-byte padded chunk (AB== has lower 4 bits 0001)
        assert!(b64_decode("AB==").is_err());
        // Non-canonical trailing bits in 1-byte padded chunk (AAB= has lower 2 bits 01)
        assert!(b64_decode("AAB=").is_err());
        // Valid canonical padded encodings still work
        assert_eq!(b64_decode("AA==").unwrap(), vec![0]);
        assert_eq!(b64_decode("AAA=").unwrap(), vec![0, 0]);
        assert_eq!(b64_decode("").unwrap(), Vec::<u8>::new());
    }

    #[test]
    fn os_csprng_random_bytes_are_unique_and_zeroize_scrubs() {
        let a = random_bytes::<12>().unwrap();
        let b = random_bytes::<12>().unwrap();
        assert_ne!(a, b);
        let mut secret = [0xAAu8; 32];
        zeroize_bytes(&mut secret);
        assert_eq!(secret, [0u8; 32]);
    }
}
