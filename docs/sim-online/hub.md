# The co-op hub

The hub is one room: who its members are, and the forwarding of datagrams between them. This page is for whoever
writes the transport, a backend or the coordinator server. The code is `runtime/coop_hub.c` (`coop_hub.h`); the
datagram it reads is in [wire.md](wire.md); the plan it belongs to is issue #396.

The hub is a library with no socket, thread, clock or allocation of its own. Its caller hands it each datagram with
the address it came from (`coop_hub_receive`), tells it the time (`coop_hub_tick`), and gives it one function to send
with. The transport runs it on a thread of its own in the game that creates a room ([transport.md](transport.md));
the coordinator server will run the same library.

## Seats

A room has 2 to 4 seats (`COOP_MAX_PEERS`), fixed when it opens. Seat `i` is peer id `i + 1`. A joiner gets the lowest
free one.

The **creator** is the game the room was opened for: `coop_hub_open` is given its address and the nonce of its
`HELLO`, and seats it as peer 1 before any datagram is read. It is not whoever says `HELLO` first: once the hub
listens on a known port, a joiner still repeating its `HELLO` from the generation before, or a stranger, can be heard
before the creator's own. The creator says `HELLO` like anyone, from that address with that nonce, to get its
`WELCOME` and its token. It stays the creator for as long as the room lasts. `WELCOME` names it; code takes it from
there, not from a peer id.

A seat is

| State | Meaning |
|---|---|
| free | nobody has it |
| provisional | a joiner has it, and the creator has not confirmed it yet (below) |
| seated | a member |
| held | its member left less than `hold_ms` ago; nobody gets it yet |

A peer id is bound to the address its `HELLO` came from, and that address is the only one that can speak for it.

**Seating numbers.** A peer id is given out again after its member left. Each seat counts the games it was given
(one byte: 1 to 255 and round again to 1 in each generation; 0 means nobody yet), and every message that describes
the membership carries the count: `WELCOME`, `PEER_JOINED`, `PEER_LEFT`, the `ALIVE` answer. A game that sees a
seat's number change treats the peer id as a new member: it drops what it kept for the old one, pair link included,
even when the roster looks the same. A `PEER_LEFT` whose number is not the one the game has for that peer id is about
an earlier member and is ignored; that matters to the creator, for whom a provisional seat can be taken back and
given out again at once, so that a `PEER_JOINED` may overtake the `PEER_LEFT` before it.

Members other than the creator are told, for each seat, the number of its last *seated* member. A provisional seat
therefore changes nothing they see.

**Held seats.** The game keeps a station's place for 5 seconds after it left, so the hub answers `FULL` for that seat
for as long (`hold_ms`). In a room with another free seat a joiner gets that one at once.

**Provisional seats.** With `confirm_seats` set, a joiner's seat is provisional until the caller confirms it
(`coop_hub_seat`), which the `dtls` backend does when the joiner's pair link with the creator is up. Until then the
joiner exchanges datagrams with the creator and nobody else, only the creator has heard of it, and it gets no datagram
sent to all. A seat not confirmed within `seat_ms` is taken back and is free at once; so is one whose game says `END`
or is kicked while it waits, and one whose pair link showed another secret (`coop_hub_refuse`, reason `REFUSED`). A
backend whose hub cannot see the pair link (`relay`) leaves `confirm_seats` off, and a joiner is seated by its
`HELLO`.

What that gives, and what it does not:

- A game that cannot complete the pair link (no password) never becomes a member: it gets no datagram to all, reaches
  nobody but the creator, and no other member hears of it.
- One such game holds one seat for at most `seat_ms`.
- It does **not** keep a stranger from keeping seats busy. Sockets that answer each take-back with a new `HELLO` hold
  the free seats for as long as they keep at it, and cost the creator a `PEER_JOINED`, a pair-link attempt and a
  `PEER_LEFT` each time. The hub cannot tell them from a joiner who mistyped the password, so limiting them is the
  backend's part (below).

**Cookies.** With `challenge` set, a `HELLO` takes a seat only when it carries the cookie the hub sent to its address:
the first `HELLO` is answered by `CHALLENGE` with a keyed hash (SipHash-2-4, keyed per room) of the address, the nonce
and the generation, and the game says `HELLO` again with it. The hub keeps nothing in between, and the `CHALLENGE` is
as long as the `HELLO`. So a `HELLO` with a made-up source address takes no seat, starts no pair-link attempt and
gains nothing in size. Every backend that reads from a network sets it; `loopback` need not. The creator's own
`HELLO` goes the same way round.

## Forwarding

The hub reads the 16-byte header and, of a datagram that is not `CONTROL`, nothing more. It hands a datagram on,
unchanged, when all of this holds, and drops it otherwise:

| Check | Dropped as |
|---|---|
| it is no longer than `datagram_max` (at least 41 bytes, the longest control datagram) | `OVERSIZE` |
| its header is one [wire.md](wire.md) accepts | `MALFORMED` |
| the room has not ended | `ENDED` |
| its address holds a seat | `STRANGER` |
| `src` is the peer id bound to that address | `SRC` |
| its generation is the room's | `GENERATION` |
| `dst` 0 only with kind `STATE` | `TO_ALL` |
| `dst`, when not 0, is another member | `DST` |
| a provisional seat is at neither end, or the creator is at the other | `PROVISIONAL` |

A datagram for one peer goes to that peer. A datagram to all (`dst` 0) goes to each other seated member once and not
back to its sender. One of the game's own packets (`CARRIER`) to all is dropped: the game addresses each packet to one
station. Every drop is counted by its reason in `CoopHub.dropped`.

These checks protect routing, not content. A member can still send another member anything; what a datagram means,
and who really sent it, is decided at the two ends by their pair link.

## Control messages

A `CONTROL` datagram is one whole message (`parts` 1; the hub joins nothing, and a part of a split message is
dropped as `MALFORMED`). It has `dst` 0 from a peer, and from the hub `src` 0 and the peer id it is for (0 for an address
without a seat). The offset of every field below is an enum in `coop_hub.h` (`COOP_HUB_WELCOME_TOKEN` and so on), for
whoever writes the other end.

A joiner does not know the room's generation: the hub does not read the generation of a `HELLO`, and the joiner takes
it from the header of its `WELCOME`. Every other message is checked against it. Its first payload byte is the message. From a peer, every message after `HELLO` carries next the
8-byte token its `WELCOME` gave it, so a datagram with a forged source address cannot make a member leave. Numbers of
8 bytes are little-endian; a roster is one byte with bit `id - 1` set for each seated member.

| Message | From | After the message byte | Effect |
|---|---|---|---|
| 1 `HELLO` | a game | nonce (8), cookie (8; anything the first time), with `src` and `dst` 0 | Asks for a seat. Answered by `WELCOME`, `FULL` or `CHALLENGE` |
| 2 `WELCOME` | hub | peer id, creator, capacity, roster, token (8), the `HELLO`'s nonce (8), the 4 seating numbers | The seat |
| 3 `PEER_JOINED` | hub | peer id, roster, seated (1, or 0 for a provisional seat), the seat's seating number | A member joined. Seated: to every other member, and to the joiner too when its seat was provisional. Provisional: to the creator alone |
| 4 `PEER_LEFT` | hub | peer id, reason, roster, the seating number of the member that left | A member left. To every seated member; of a provisional seat, to the creator alone |
| 5 `FULL` | hub | the `HELLO`'s nonce (8) | No seat is free, or the address still holds a seat under another nonce |
| 6 `KICK` | the creator | token (8), peer id, that seat's seating number | That member is told `END` and leaves. Dropped when the seat has another member by now |
| 7 `END` | a member | token (8), reason | It leaves. From the creator, the room ends |
| 7 `END` | hub | reason | To a member: it is out, or the room ended |
| 8 `ALIVE` | a member | token (8) | The keep-alive. Answered by `ALIVE` |
| 8 `ALIVE` | hub | creator, roster, provisional seats (as a roster; 0 unless the answer is for the creator), the 4 seating numbers | The answer |
| 9 `CHALLENGE` | hub | the `HELLO`'s nonce (8), cookie (8) | Say `HELLO` again with this cookie |

Reasons: 1 left, 2 lost, 3 kicked, 4 the room closed, 5 not a member, 6 the provisional seat was not confirmed.

**Lost datagrams.** Every message is safe to lose. A joiner repeats its `HELLO` with the same nonce and gets the same
`WELCOME`, not a second seat. Each `ALIVE` answer repeats the whole membership, so nothing depends on a
`PEER_JOINED` or `PEER_LEFT` arriving: the creator finds a provisional seat it was never told of, and a member that
missed both a leave and the join that took the same peer id sees the seating number change. An `ALIVE` from an address without a seat is
answered with `END` (not a member). In a room that has ended, a whole `ALIVE` or `HELLO` is answered with `END`
(closed) and nothing else is answered at all, so a game that missed its own `END`, or keeps trying to join, learns it
there. Those answers are 18 bytes to datagrams of 25 and 33.

A `HELLO` with a new nonce from an address that still holds a seat is a game started again there. It is answered
`FULL` (and counted as `HELLO` among the drops); it gets in once the old seat is given up as lost and its hold is
over.

## What the hub needs from the transport

The hub trusts the address a datagram came from and the token, and nothing else. A backend has to provide the rest:

- **The address is the sender.** On `loopback` `from` is the peer itself. On a network the backend sets `challenge`,
  which proves a joiner's address before it gets a seat; after that the token speaks for the member.
- **A limit on joining.** Cookies stop made-up addresses, not real sockets that say `HELLO` again and again. `dtls`
  (hub in the creator's game, `confirm_seats` on) limits how often one network address may take a provisional seat
  with a growing wait after each one that did not become a member. `relay` seats on `HELLO` with no pair link to
  wait for, so there the coordinator's admission is the only gate: the room id is the secret, and the coordinator
  limits `HELLO`s per address before they reach the hub. The hub's address is opaque to it (address and port), so it
  cannot do either.
- **One call at a time.** The hub has no lock: all its functions run on one thread, or under a lock of the caller's
  (the `dtls` backend has one). The datagram `send` is handed is valid only during the call, and `send`
  does not call back into the hub; a `loopback` that delivers at once queues instead.
- **Random numbers.** `token` and the room's generation come from the OS's random source (`BCryptGenRandom`,
  `getrandom`). Tokens, and the key of the cookies, are only as good as that.
- **Control messages are private and fresh.** The token travels in every control message after `WELCOME`. Whoever can
  read the path between a member and the hub can copy it, and can send a recorded `END` or `KICK` again; the hub keeps
  no replay window and does not read the header's sequence. A backend whose path can be read carries a peer's control
  messages inside a protected link to the hub (for `dtls`, the joiner's pair link with the creator, whose game runs
  the hub), with that link's replay window. Until that link is up the peer has sent only `HELLO`, which needs no
  token, and its seat is provisional. The seating number in `KICK` covers the one replay the hub can see by itself:
  a recorded `KICK` does not hit a later member of the same seat.
- **Whole control messages.** A backend never splits a `CONTROL` datagram; the longest is 41 bytes.
- **Time.** `coop_hub_tick` several times a second. Receipt times and tick times need not be in order: a time earlier
  than one the hub already has for a seat counts as no time passed, so a datagram stamped at receipt and a tick with
  a time read earlier in the loop lose nobody.

## Leaving and loss

Whatever the hub accepts from a member counts as hearing from it; a dropped datagram does not. A member not heard for
`loss_ms` has left (reason lost). The plan proposes 10 seconds, well under the roughly 30 at which the game's reliable
channel closes a session by itself, so that a loss always ends in our outcome and not the game's.

When any other member than the creator leaves, the rest are told and play on. When the creator leaves or is lost, the
room ends (the add-on then makes the next one, [addon.md](addon.md), "The room starts again"): every member is told `END` and every later datagram is dropped. The game has no host migration, so the hub
has none. A room starts again, as its next generation, by `coop_hub_open`; datagrams of the old generation are then
dropped by the generation check.

## Testing

`python tests/coop_hub_test.py` builds `tests/coop_hub_check.c` at `-O0` and `-O2` and runs it; CI does on Windows and
Linux. Its peers are addresses with a list of what the hub sent them. Four join, are routed between and leave; a fifth
gets `FULL`; each row of the forwarding table is dropped under its own reason and reaches nobody; a datagram to all
reaches each other member once and not its sender; a full 1,400-byte game packet is forwarded byte for byte; a seat is
held for 5 seconds after a leave and given out after; tokens, kicks, lost members, the creator leaving, provisional
seats and a second generation each have their case. So have a split control datagram, a provisional seat the creator
learns of from its keep-alive alone, a peer id whose member changed unseen, a `KICK` meant for the member before, a
joiner's `HELLO` that arrives before the creator's, a room of three, cookies (with SipHash's published vector), a tick
with a time before a datagram's, and configs no room can run on. Last, some two million random datagrams from members
and strangers, across rooms of every capacity with and without cookies and provisional seats: the hub sends only
whole datagrams within `datagram_max` to known addresses and the creator's seat stays the creator's.
