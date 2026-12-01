/* WON (World Opponent Network) peer authentication, which the engine used for CD-key checks between client and
   server. WON shut down in 2004 and its prebuilt objects are not available; these stand-ins make the
   authentication fail, so a server that asks for it refuses the client. Multiplayer today goes through GameSpy /
   OpenSpy without a CD key (the game modules' side), so this only matters if a server turns WON auth on. */
#include "WONAuth/PeerAuthClient.h"
#include "WONAuth/PeerAuthServer.h"
#include "WONAuth/AuthContext.h"
#include "WONCrypt/Blowfish.h"

namespace WONAPI {

Blowfish::Blowfish() { }

PeerAuthClient::PeerAuthClient() { }
ByteBufferPtr PeerAuthClient::Start(const AuthPeerData *, AuthType, unsigned char) { return ByteBufferPtr(); }
WONStatus PeerAuthClient::HandleRecvMsg(const void *, unsigned long, ByteBufferPtr &) { return WS_AuthRequired; }

PeerAuthServer::PeerAuthServer() { }
void PeerAuthServer::Start(const AuthPeerData *, unsigned char) { }
WONStatus PeerAuthServer::HandleRecvMsg(const void *, unsigned long, ByteBufferPtr &) { return WS_AuthRequired; }

AuthPeerDataPtr AuthContext::GetPeerData() { return AuthPeerDataPtr(); }

}
