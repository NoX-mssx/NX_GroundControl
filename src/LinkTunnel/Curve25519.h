#pragma once

#include <QtCore/QByteArray>

/// WireGuard keys (X25519, RFC 7748) without WireGuard's wg tool, for computers that have none (the admin panel on
/// an Android tablet). The arithmetic follows TweetNaCl (public domain).
namespace Curve25519
{

constexpr int kKeySize = 32;

/// A new private key: 32 random bytes from the system's secure generator, clamped as X25519 requires
QByteArray generatePrivateKey();

/// The public key of a 32-byte private key; empty when the key is not 32 bytes
QByteArray publicKey(const QByteArray &privateKey);

/// X25519 of a 32-byte scalar and a 32-byte point (the u coordinate); empty when either is not 32 bytes
QByteArray scalarMult(const QByteArray &scalar, const QByteArray &point);

} // namespace Curve25519
