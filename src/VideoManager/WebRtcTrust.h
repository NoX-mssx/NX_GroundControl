#pragma once

#include <QtCore/QStringList>

/// Addresses of WebRTC (WHEP) streams whose server is trusted without a check of its certificate: a stream server on
/// board, such as the MediaMTX of a router, makes its own. Only the streams of cameras set so are in the list; every
/// other https connection of the program checks certificates as usual. Any thread.
namespace WebRtcTrust {

/// Replaces the list. @p addresses as the cameras have them: the page of a stream or its WHEP endpoint, a login in it
/// or not
void setAddresses(const QStringList& addresses);

/// The stream at @p address (in any of the forms above) is on the list
bool trusts(const QString& address);

}  // namespace WebRtcTrust
