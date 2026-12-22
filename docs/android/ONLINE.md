# Android online play

The Android package uses the existing online service, lobby protocol and Pit co-op flow described in
[../ONLINE.md](../ONLINE.md), with no change to the server, the Worker or the protocol. The online client
(`src\online\`), the encrypted peer channel and the Remote Play guest are the desktop sources compiled for Android;
TLS comes from the same OpenSSL as on Linux, linked statically: the online client takes its libssl functions from
`android\native\openssl_symbols_android.cpp` instead of loading `libssl.so`, and every TLS client loads the system CA
directory (`/apex/com.android.conscrypt/cacerts`, else `/system/etc/security/cacerts`) with peer and host name
verification on.

## What Android can do

| Role | Android |
|---|---|
| Guest in a friend's Pit session | Yes: the host's picture is decoded with FFmpeg's H.264 decoder, the controller travels to the host |
| Host of a Pit session | No: the package has no video encoder |
| Friends, presence, lobby, invitations received | Yes, as on the desktop |
| Online campaign | Not offered on any platform |

When an Android player tries to invite a friend, the **INVITE FRIEND** picker refuses with "This build cannot host: it
has no video encoder. Join a friend's session instead." The rule is not tied to Android: any build whose FFmpeg has no
encoder (`DcpStreamCodec::EncoderCandidates()` empty) refuses to host, so a desktop build cannot be affected unless its
FFmpeg is built without encoders.

## Crossplay

Android reports `Android` as its platform to the lobby (`PlatformName` in `src\runtime_online.cpp`), next to
`Windows`, `Linux` and `Steam Deck`. The lobby's compatibility rules are unchanged: both players need the same port version (0.3.0)
and a supported game build. A Windows or Linux host with an Android guest is the only crossplay combination the code
allows.

The published Worker accepts the label as it is (any label of up to 16 characters). Its admin statistics count only
`Windows`, `Linux` and `Steam Deck` by name (`server/lobby/src/lobby/metrics.js`), so Android clients appear there as
`Other` until a later Worker update adds the name; that update is not needed for play.

**Crossplay has not been tested.** No Android build has run yet, so nothing is claimed about latency, decoding speed on
phone CPUs, or mobile network behaviour.

## Mobile considerations

- Leaving the app (Home, notification shade) releases the game surface. The session's existing peer deadline is
  expected to end a session whose guest stays away, as for a disconnected desktop guest; this is not tested on Android.
- The connection test on the **Online** page measures the phone's real network path (Wi-Fi or mobile data); a mobile
  network behind carrier-grade NAT usually needs the relay.
- Cheats stay locked while Online Play is on, as on the desktop.
