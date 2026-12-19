#include "Curve25519.h"

#include <QtCore/QRandomGenerator>

#include <array>
#include <cstdint>

namespace {

// A field element mod 2^255 - 19 as 16 limbs of 16 bits (TweetNaCl's representation)
using Limbs = std::array<int64_t, 16>;

void carry(Limbs &o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t{1} << 16);
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * (int64_t{1} << 16);
    }
}

// Swaps p and q when b is 1, in constant time
void select(Limbs &p, Limbs &q, int64_t b)
{
    const int64_t mask = ~(b - 1);
    for (int i = 0; i < 16; i++) {
        const int64_t t = mask & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void pack(uint8_t *out, const Limbs &n)
{
    Limbs t = n;
    Limbs m{};
    carry(t);
    carry(t);
    carry(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        select(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        out[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        out[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
    }
}

void unpack(Limbs &o, const uint8_t *n)
{
    for (int i = 0; i < 16; i++) {
        o[i] = n[2 * i] + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

void add(Limbs &o, const Limbs &a, const Limbs &b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] + b[i];
    }
}

void sub(Limbs &o, const Limbs &a, const Limbs &b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] - b[i];
    }
}

void mul(Limbs &o, const Limbs &a, const Limbs &b)
{
    std::array<int64_t, 31> t{};
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; i++) {
        o[i] = t[i];
    }
    carry(o);
    carry(o);
}

void square(Limbs &o, const Limbs &a)
{
    mul(o, a, a);
}

void invert(Limbs &o, const Limbs &in)
{
    Limbs c = in;
    for (int a = 253; a >= 0; a--) {
        square(c, c);
        if ((a != 2) && (a != 4)) {
            mul(c, c, in);
        }
    }
    o = c;
}

} // namespace

namespace Curve25519
{

QByteArray scalarMult(const QByteArray &scalar, const QByteArray &point)
{
    if ((scalar.size() != kKeySize) || (point.size() != kKeySize)) {
        return QByteArray();
    }

    std::array<uint8_t, kKeySize> z{};
    for (int i = 0; i < kKeySize; i++) {
        z[i] = static_cast<uint8_t>(scalar.at(i));
    }
    z[31] = static_cast<uint8_t>((z[31] & 127) | 64);
    z[0] &= 248;

    Limbs x{};
    unpack(x, reinterpret_cast<const uint8_t*>(point.constData()));
    Limbs a{}, b = x, c{}, d{}, e{}, f{};
    // TweetNaCl's constant 121665 as limbs
    const Limbs k121665 = {0xDB41, 1};
    a[0] = 1;
    d[0] = 1;
    for (int i = 254; i >= 0; i--) {
        const int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        select(a, b, r);
        select(c, d, r);
        add(e, a, c);
        sub(a, a, c);
        add(c, b, d);
        sub(b, b, d);
        square(d, e);
        square(f, a);
        mul(a, c, a);
        mul(c, b, e);
        add(e, a, c);
        sub(a, a, c);
        square(b, a);
        sub(c, d, f);
        mul(a, c, k121665);
        add(a, a, d);
        mul(c, c, a);
        mul(a, d, f);
        mul(d, b, x);
        square(b, e);
        select(a, b, r);
        select(c, d, r);
    }
    invert(c, c);
    mul(a, a, c);

    QByteArray out(kKeySize, '\0');
    pack(reinterpret_cast<uint8_t*>(out.data()), a);
    return out;
}

QByteArray publicKey(const QByteArray &privateKey)
{
    QByteArray basePoint(kKeySize, '\0');
    basePoint[0] = 9;
    return scalarMult(privateKey, basePoint);
}

QByteArray generatePrivateKey()
{
    QByteArray key(kKeySize, '\0');
    for (int i = 0; i < kKeySize; i += 4) {
        const quint32 word = QRandomGenerator::system()->generate();
        for (int j = 0; j < 4; j++) {
            key[i + j] = static_cast<char>((word >> (8 * j)) & 0xff);
        }
    }
    key[0] = static_cast<char>(static_cast<uint8_t>(key[0]) & 248);
    key[31] = static_cast<char>((static_cast<uint8_t>(key[31]) & 127) | 64);
    return key;
}

} // namespace Curve25519
