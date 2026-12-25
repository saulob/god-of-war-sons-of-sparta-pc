# Android online play

The Android package uses the existing online service, lobby protocol and Pit co-op flow described in
[../ONLINE.md](../ONLINE.md), with no change to the server, the Worker or the protocol. The online client
(`src\online\`), the encrypted peer channel and both sides of Remote Play are the desktop sources compiled for Android;
TLS comes from the same OpenSSL as on Linux, linked statically: the online client takes its libssl functions from
`android\native\openssl_symbols_android.cpp` instead of loading `libssl.so`, and every TLS client loads the system CA
directory (`/apex/com.android.conscrypt/cacerts`, else `/system/etc/security/cacerts`) with peer and host name
verification on.

## What Android can do

| Role | Android |
|---|---|
| Guest in a friend's Pit session | Yes: the host's picture is decoded with FFmpeg's H.264 decoder on the CPU; the on-screen controller or a gamepad plays the host's second player |
| Host of a Pit session | Yes: the phone's hardware H.264 encoder (MediaCodec), else x264 on the CPU ([ENCODERS.md](ENCODERS.md)) |
| Friends, presence, public lobby, invitations sent and received | Yes, as on the desktop |
| Leaderboards and Pit records | Yes, under the same participation and notice choices |
| Online campaign | Not offered on any platform |

The launcher's **Online** page has the desktop's options, defaults (Online play is Off on a new installation) and
notices. The game runs in a process of its own that inherits nothing from the launcher, so it reads Online play, the
name, the port and the rest from the saved `sons_of_sparta.ini`; the `SOS_*` variables of the desktop's test instances
still take precedence where they are set.

A build whose FFmpeg has no encoder (`DcpStreamCodec::EncoderCandidates()` empty) refuses to host on any platform; the
Android package has two.

## Online menu on a phone

The round icon at the top of the game screen opens the **Game menu**; **Online menu** there is the desktop's F9 or
L3 + R3 (**INVITE FRIEND** for the host, **ONLINE SESSION** for the guest). A gamepad's own shortcut works as well. The
rows are chosen by touch or by the controller, and the hints name the Game menu instead of a keyboard key.

## Crossplay

Android reports `Android` as its platform to the lobby (`PlatformName` in `src\runtime_online.cpp`), next to
`Windows`, `Linux` and `Steam Deck`. Both players need the same online protocol (17: v0.2.0, v0.3.0 and v0.3.1) and a supported game build, 1.00 or 1.01, which
need not be the same one ([Game versions](../ONLINE.md#game-versions)). Windows, Linux and Android can each host for any of
the three.

The published Worker accepts the label as it is (any label of up to 16 characters). Its admin statistics count only
`Windows`, `Linux` and `Steam Deck` by name (`server/lobby/src/lobby/metrics.js`), so Android clients appear there as
`Other` until a later Worker update adds the name; that update is not needed for play.

### What has been proven

The `crossplay` test group ([TESTING.md](TESTING.md#crossplay)) runs the real online runtimes of the three platforms as
simultaneous processes on one local network, with the lobby server run locally. All nine host and guest combinations
pass with every mix of 1.00 and 1.01, 36 sessions: settings, lobby, friends, invitations, direct UDP, picture, sound, controls, records and
reconnection. The same 36 combinations pass with the invitation accepted on the launcher's **Online** page and joined by
the game started afterwards. The phone is a motorola edge 30; Android with Android is two independent processes on that
same phone.

**Played by hand:** co-op between a Windows PC and the phone, both on 1.00, and with 1.00 on the phone and 1.01 on the PC. The game itself is not part of the automated
tests: the picture is a test pattern. Other mixes of 1.00 and 1.01 with the real game, Linux with a phone, latency over
the internet, mobile networks and phone temperature are not validated.

## Mobile considerations

- Leaving the app (Home, notification shade) releases the game surface. The online session goes on while Android lets
  the process run; a phone that suspends it is a disconnected player, and the session's peer deadline ends it. This is
  not tested on a device.
- **Exit Game** leaves the online session first, so the other player is told at once.
- The connection test on the **Online** page measures the phone's real network path (Wi-Fi or mobile data); the Pit
  needs a direct UDP path, as on the desktop, and a mobile network behind carrier-grade NAT may not offer one.
- Cheats stay locked while Online Play is on, as on the desktop.
