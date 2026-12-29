# The direct connection, version 1

`spr-direct-bridge` carries LAN Play between up to four players without a service in between. The host opens one UDP
port, everybody else talks only to the host, who passes packets on. This file is the specification of `direct_core.c`.

All numbers of this protocol are little endian. The game's own message header (see *Passing on*) is big endian. Every
packet type has the exact length given here. Anything that does not fit is dropped without an answer, without a log
line and without stored state. No datagram is longer than 1200 bytes.

## Keys

- `S`: X25519 key pair of the host, new for every room. The public half is in the invitation (`direct_invite.h`).
- `psk`: 32 random bytes, new for every invitation.
- `K_gate = BLAKE2b-256(key = psk, "SPRD1 gate" || S_pub)`, `K_noise = BLAKE2b-256(key = psk, "SPRD1 noise" || S_pub)`.
- `K_cookie`: 32 random bytes, new for every room, never leaves the host.
- `mac` = BLAKE2b-128 keyed with `K_gate` over every byte of the packet before it.
- The strings have no terminator. All comparisons of secrets take constant time. Keys are wiped when they end.

Handshake: `Noise_NKpsk0_25519_ChaChaPoly_BLAKE2b` with `K_noise` as psk, the friend is the initiator. HASHLEN 64, HKDF
from HMAC-BLAKE2b (block 128, not BLAKE2b's keyed mode), cipher keys cut to 32 bytes. Nonce: 4 zero bytes, then the
counter as u64. Monocypher's `crypto_aead_init_ietf` starts a stream whose key changes: every message gets a **fresh
context**, exactly one `write` or `read`, and is wiped. An all-zero X25519 result ends the handshake. Prologue:
`"SPR-DIRECT" || version || invitation number || client_random || time || cookie` (the 4 + 16 bytes as sent).

## Packets

Head of types 1 to 4: `type u8, version u8 = 1, invitation number u8, 0 u8`.

| Type | From | Fields after the head | Length |
|---|---|---|---|
| 1 HELLO | friend | client_random 16, zeros 92, mac 16 | 128 |
| 2 RETRY | host | client_random 16, time u32, cookie 16, mac 16 | 56 |
| 3 INIT | friend | client_random 16, time u32, cookie 16, Noise 1 (e 32, data 16, tag 16), 1080 zeros, mac 16 | 1200 |
| 4 RESP | host | friend's session number u32, Noise message 2 (e 32, payload 1144, tag 16) | 1200 |
| 5 DATA | both | see below | 33 to 1200 |

- Payload of message 1: friend's session number u32 (random, not 0), 0 u32, player u64 (random per start, not 0).
- Payload of message 2: host's session number u32 (random, not 0, not in use), zeros.
- `cookie = BLAKE2b-128(key = K_cookie, "cookie" || IPv4 u32 || port u16 || id || client_random || time)`.
  `id` is the invitation number.
  `time` is the host's clock in ms, cut to 32 bits. Valid while `(u32)(now - time) <= 10000`.
- DATA: `5 u8, zeros 3, receiver's session number u32, counter u64, ciphertext, tag 16`. The first 16 bytes are the
  associated data, the counter is the nonce. The first DATA packet in each direction has counter 0.

## Host

Before somebody is proven, no answer is longer than its question: RETRY is shorter than HELLO, RESP as long as INIT.

Order for HELLO: length, version, number of a live **or ended** invitation of this room, zeros, mac. An ended one is
only counted (`SPRD_ST_OLD_INVITE`, at most one frame per second). One from the address and port of a running session
is not counted. Then at most 10 RETRY per second for this invitation and 50 for the whole room.

Order for INIT: length, version, live invitation, zeros, mac, cookie, a pending session of this invitation (see below),
a budget of 10 Noise calculations per second for the room and 8 for each use of an invitation, failed ones included,
then Noise. Sending a kept RESP again costs none. **Nothing is stored per sender before Noise message 1 opens.**

- A good INIT makes a **pending session** and nothing else: at most one per invitation, for 5 s or until the
  invitation ends, whichever comes first. The host keeps a hash of
  INIT and its RESP. The same INIT from the same address gets the same RESP again, a different one is dropped.
- The first DATA packet that opens under the new keys costs the invitation one use. When it is PING with epoch 0 the
  session counts from now on, otherwise it ends.
- A player number that the host has or that anybody had before in this room ends the new session with BYE refused. So
  an answer of the host that crosses with somebody's going can never let in another one.
- No free place (places in the room and open questions together): BYE full.
- An invitation has one use, or up to three when the host asked for one for the whole squad. Each use is one arrival,
  also a refused one. A repeat INIT from the same address is ignored while its session waits for an answer or plays.
- With confirmation on, and always for an invitation made with more than one use: `SPRD_KNOCK` to the game with the
  code, WAIT to the friend. The answer *no*, 60 s without an answer, or the friend's going ends it (the last two with
  `SPRD_KNOCK_END`), with BYE refused in the first two cases. Turning confirmation off does not let in those who
  already wait.
- Let in: the lowest free place 1 to 3, the epoch goes up by one. The host is place 0, the epoch starts at 1. Every
  change of the places raises the epoch by exactly one. A place keeps its player until that player is gone.
- An invitation ends with its last use, 10 minutes after it was made, when the 8 calculations of a use are gone and no
  session of it is pending, or with the room. When all places are taken, squad invitations and their pending sessions
  end. No new squad invitation is issued until a place opens. At most 8 are open at once. Numbers 1 to 127 are never
  used twice in a room. `K_noise` is wiped when it ends, `K_gate` stays until the room ends, for the count above.

`code = (first 8 bytes of BLAKE2b-256(key = h, "SPRD1 code") as u64) % 1000000`, h: Noise handshake hash (64 bytes)
after message 2. Both sides show it as six digits.

## Friend

- Address and port must pass `sprd_endpoint_ok`. Packets from any other address are dropped.
- HELLO at 0 s, then every second, at most 10. INIT once after a valid RETRY, the identical bytes again every second, at
  most 5 in all. After that a new HELLO only while HELLOs are left. Then `SPRD_ERR_NO_ANSWER`.
- After RESP: the first PING at once, so that the host's side counts.
- `SPRD_ST_CONNECTING` at the start, `SPRD_ST_WAITING` with the code on the first WAIT, `LOBBY_STATE` on the first ROOM.

## Inside DATA

Plaintext: `kind u8`, then exactly:

| Kind | From | Fields | Meaning |
|---|---|---|---|
| 1 PING | friend | zeros 3, epoch u32 (the one it has, 0: none) | every second |
| 2 WAIT | host | zeros 3 | every second while the question is open |
| 3 ROOM | host | zeros 3, epoch u32, 4 x player u64 (0: free) | every second and at once on a change |
| 4 BYE | both | reason u8 (1 leaving, 2 full, 3 refused, 4 removed, 5 room closed), zeros 2 | 3 in 200 ms, then end |
| 5 PIECE | both | place u8, index u8, count u8, epoch u32, sequence u32, total u16, 0 u16, 1 to 1100 bytes | fragment |

- Counter window of 1024 packets, moved only after the tag is right. A session belongs to one address and port. It ends
  when nothing valid came for 8 s, or before the counter could wrap. No rekeying.
- PIECE: every piece but the last has 1100 bytes, at most 4, total 1 to 4108. `place` is the destination when a friend
  sends and the sender when the host sends. Only for players in the room, only with the current epoch. Each session
  puts together at most 8 messages at once, each for at most 250 ms, the oldest goes first. 1500 pieces per second and
  session at most.
- ROOM with a counter older than the last accepted ROOM is ignored. An equal epoch must repeat the identical places. A
  newer ROOM must not lower the epoch, change the host or move a player who stays, and must not hold a number twice. A
  violation ends the session. A friend takes at most 10 changes of the epoch per second and drops the rest.

## Passing on

The host puts a message together completely and checks it before anything else happens with it. Its first 12 bytes are
the header of `lan_router.c` decode_frame, whose numbers are **big endian**: magic 0x53, version 0x20 (bit 0:
broadcast), source port u16 not 0, destination port u16 35000, or 49152 when not a broadcast, length u16 equal to the
rest and at most 4096, epoch u32 the current one. Then per sender **and** destination at most 240 messages per second
(burst 64) and 256 KiB per second (burst 64 KiB). The destination must be an occupied place other than the sender's.
Place 0 is the host's own game. The sender's place comes from the session, never from the packet. One message in is at
most one message out. The host's own messages take the same way.

`SET_ALLOWED_PEERS` limits what goes to and comes from the own game, not what the host passes on between two friends.

## The game's side

`LOBBY_STATE` at once on a change and every 2 s. SHUTDOWN, LEAVE_LOBBY and the end of stdin: BYE three times within 200
ms, then the program ends. A friend who gets BYE or loses the host: `SPRB_ERROR` with `SPRD_ERR_FULL`, `_REFUSED`,
`_REMOVED` or `_LOST`; reason 5 is `LOBBY_GONE`. A host who loses a friend: a new LOBBY_STATE, and `PEER_LOST` when it
was not a BYE. A host's helper that ends on an error says BYE closed first.

`NEW_INVITE` has four u32 fields (kind, IPv4, port and uses from 1 to 3). The number of uses stays on the host. A bad
endpoint or use count gets `SPRD_ST_INVITE_REFUSED`, a full room for a squad gets `SPRD_ST_INVITES_FULL`. The room
stays open.

ANSWER or REMOVE for a player who is no longer there, and KNOCK_END for a question already answered, are ignored: they
cross on the way and are not malformed. The game ends the link on KNOCK before the first LOBBY_STATE, a fourth open
question, a player who already knocks or is in the room, a code above 999999, and an unknown status or one of the other
role. STATUS 1 or 2 after LOBBY_STATE is ignored, an INVITE nobody asked for is dropped. A friend's helper gives up at
most 60 s after the start when nobody answers. The game waits 135 s in all.
