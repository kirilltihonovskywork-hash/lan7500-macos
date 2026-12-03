# Changelog

Prebuilt downloads for every version: [Releases](https://github.com/kirilltihonovskywork-hash/lan7500-macos/releases).

## v0.4 — 2026-12-03

**About twice as fast in both directions.**

- Receive: the chip now packs several frames into one USB transfer (the "turbo mode" the
  Linux driver uses) instead of one frame per transfer.
- Transmit: frames that queue up while a transfer is on the wire go out together in the next
  one.
- Measured on a gigabit link: ~120 → ~250 Mb/s down, ~133 → ~220 Mb/s up, no packet loss or
  TCP retransmissions. That is close to what a USB 2.0 adapter can do.

Updating: install the new release, then replug the adapter.

## v0.3 — 2026-12-02

**Fixed: the adapter no longer dies after the Mac sleeps.**

- During sleep the Mac powers the USB port down and the LAN7500 loses its configuration without
  re-enumerating. In v0.2 the network stayed dead after wake until the adapter was replugged.
- The driver now checks the chip every time the interface comes back up (MAC enabled, station
  address present, PHY answering) and runs the full bring-up again if needed. The once-a-second
  link poll does the same if the PHY suddenly reads `0x0000`.
- Tested: deep sleep and wake, link back in ~12 s with no replug.

Updating from v0.2: install the new release, then replug the adapter.

## v0.2 — 2026-11-30

First public release.

- LAN7500 (`0424:7500`) support on Apple Silicon: DHCP, IPv4/IPv6, mDNS.
- Real link state with negotiated speed and duplex, polled once a second.
- Recovery after the cable is unplugged and plugged back in (clears a halted USB pipe instead of
  leaving the receive path dead).
- Prebuilt installer, no Xcode needed.
