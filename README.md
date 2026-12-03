# lan7500-macos

**Unofficial macOS driver for LAN7500 USB 2.0 Gigabit Ethernet adapters on Apple Silicon.**

Cheap "USB2.0 Gigabit Ethernet" dongles built on the Microchip/SMSC **LAN7500** chip are not
supported by macOS on Apple Silicon: the adapter shows up in System Information but no network
interface appears. Microchip's old driver is an Intel-only kernel extension. This project is a
DriverKit driver (a `.dext`, runs in user space) that makes these adapters work as a normal
Ethernet interface.

[Українською нижче](#українською)

**Latest: [v0.4](https://github.com/kirilltihonovskywork-hash/lan7500-macos/releases/latest)**: about twice as fast (~250 Mb/s down, ~220 Mb/s up on a gigabit link).
What changed in each version: [CHANGELOG](CHANGELOG.md).

> **Read before installing.** The driver is ad-hoc signed (no paid Apple Developer account),
> so macOS loads it only with **System Integrity Protection disabled** and the boot argument
> `amfi_get_out_of_my_way=0x1`, which turns off entitlement checks for the whole system. This
> noticeably lowers your Mac's security for as long as you use the adapter. If that is not
> acceptable, buy an adapter on a chip macOS supports natively (Realtek RTL8153/RTL8156,
> ASIX AX88179) instead.

## Is my adapter supported?

Open **System Information → USB**, select the adapter and check:

| Field | Must be |
|---|---|
| Vendor ID | `0x0424` (Microchip/SMSC) |
| Product ID | `0x7500` |

Any adapter with these IDs uses the LAN7500 chip and should work, whatever the brand on the box.
They are usually sold as "USB2.0 Gigabit Ethernet" / "USB 2.0 to Gigabit LAN".

Not covered yet: LAN7505 (`0x0424:0x7505`) and LAN7800/LAN7850 (a different chip family).

## Compatibility

| | Status |
|---|---|
| Tested | Apple M1, macOS 27.2.1, FITO "USB2.0 Gigabit Ethernet" (`0424:7500`, chip rev 1) |
| Expected to work | Any Apple Silicon Mac (M1 and later) on macOS 15 or newer (DriverKit 24) |
| Intel Macs | Not tested |

If it works (or doesn't) on your Mac and adapter, please open an issue with the chip, macOS
version and adapter name, so this table can grow.

## What works

- Plug-and-play interface (`enX`), DHCP, IPv4/IPv6, mDNS
- Real link state: cable in/out is detected, speed and duplex (10/100/1000) are reported
- Recovery after the cable is unplugged and plugged back in
- Recovery after the Mac sleeps (the chip loses its configuration in sleep; the driver detects
  that on wake and re-initialises it, no replug needed)
- Measured: ~250 Mb/s down / ~220 Mb/s up on a gigabit link (the USB 2.0 bus is the limit);
  ~90 / ~73 Mb/s on a 100BASE-TX link

Not implemented: checksum/TSO offload, multicast hash filter (all multicast is accepted), MTU
other than 1500, wake-on-LAN.

## Install

1. **Disable SIP.** Shut down, hold the power button until "Loading startup options", choose
   Options → Continue, then Utilities → Terminal:
   ```sh
   csrutil disable
   ```
   and restart.
2. **Enable developer mode for system extensions and set the boot argument**, then restart:
   ```sh
   systemextensionsctl developer on
   sudo nvram boot-args="amfi_get_out_of_my_way=0x1"
   ```
3. **Install the driver.** No Xcode needed: download `lan7500-macos-vX.Y.zip` from
   [Releases](https://github.com/kirilltihonovskywork-hash/lan7500-macos/releases/latest), then in
   Terminal:
   ```sh
   cd ~/Downloads
   ditto -x -k lan7500-macos-v0.4.zip .
   xattr -dr com.apple.quarantine LAN7500Installer.app
   rm -rf /Applications/LAN7500Installer.app && mv LAN7500Installer.app /Applications/
   /Applications/LAN7500Installer.app/Contents/MacOS/LAN7500Installer activate
   ```
   (Use the file name of the version you downloaded.) The `xattr` line is needed because the app
   is not notarized; macOS would otherwise refuse to open it. If macOS asks, allow the extension
   in System Settings → General → Login Items & Extensions.
4. Plug in the adapter (or replug it). A new Ethernet interface appears in System Settings → Network.

**Update:** repeat step 3 with the new release, then replug the adapter.
**Remove:** `/Applications/LAN7500Installer.app/Contents/MacOS/LAN7500Installer deactivate`,
then delete the app.

### Build from source instead

Requires Xcode (for the DriverKit SDK). After steps 1–2:
```sh
git clone https://github.com/kirilltihonovskywork-hash/lan7500-macos.git
cd lan7500-macos/dext
make install      # make status: running vs staged version; make uninstall
```
then replug the adapter.

### Restoring security

```sh
sudo nvram -d boot-args          # then restart
```
then `csrutil enable` from Recovery. The driver stops loading once either is restored.

With a paid Apple Developer account the driver can be signed properly and loads with SIP on;
see `dext/.env.example` and `dext/Makefile`.

## Troubleshooting

```sh
sudo log stream --predicate 'eventMessage CONTAINS "LAN7500"'
```

`tools/lan7500-probe` talks to the chip directly over USB with no driver attached (uninstall or
deactivate the dext first): `make && ./lan7500-probe` prints chip ID, MAC and PHY state;
`--traffic` sends an ARP request and prints received frames. `make test` runs the framing unit test.

## How it works

- `common/`: the chip layer in plain C (registers, bring-up, PHY, RX/TX framing) behind register
  I/O callbacks, shared by the driver and the probe.
- `dext/`: `LAN7500USBDevice` selects the USB configuration, `LAN7500Driver` is the
  `IOUserNetworkEthernet` interface; plus the installer app that activates the extension.

## Credits and license

GPL-2.0. Based on [smsc95xx-macos](https://github.com/stewartallen/smsc95xx-macos) by Stewart
Allen (a DriverKit driver for the related LAN9500A), with the LAN7500 specifics taken from the
Linux kernel driver `drivers/net/usb/smsc75xx.c` (© SMSC/Microchip). See `NOTICE`.

Not affiliated with Apple or Microchip. No warranty: you install it at your own risk.

---

## Українською

**Неофіційний драйвер macOS для USB 2.0 Gigabit Ethernet адаптерів на чипі LAN7500 для Mac на Apple Silicon.**

Дешеві адаптери «USB2.0 Gigabit Ethernet» на чипі Microchip/SMSC **LAN7500** на Mac з Apple
Silicon не працюють: адаптер видно в «Інформації про систему», але мережі немає. Старий драйвер
Microchip був лише для Intel. Це драйвер DriverKit, з яким такий адаптер працює як звичайний
Ethernet-інтерфейс.

> **Важливо.** Драйвер підписаний без платного акаунта розробника Apple, тому macOS завантажує
> його лише з **вимкненим SIP** і boot-аргументом `amfi_get_out_of_my_way=0x1`. Це помітно
> знижує захист Мака, поки ви користуєтеся адаптером. Якщо це неприйнятно, купіть адаптер на
> чипі Realtek RTL8153/RTL8156 або ASIX AX88179: вони працюють без драйверів.

**Чи підходить мій адаптер:** «Інформація про систему» → USB → адаптер. Має бути
Vendor ID `0x0424` і Product ID `0x7500`. Бренд не важливий.

**Перевірено:** Apple M1, macOS 27.2.1, адаптер FITO «USB2.0 Gigabit Ethernet». Має працювати на
будь-якому Mac з Apple Silicon і macOS 15 або новішою.

**Остання версія: v0.4**: приблизно вдвічі швидше (~250 Мб/с завантаження, ~220 Мб/с віддача на гігабіті). Історія змін: [CHANGELOG](CHANGELOG.md).

**Встановлення** — кроки 1–4 вище: вимкнути SIP у режимі відновлення, увімкнути режим розробника
і boot-аргумент, завантажити готовий zip з
[Releases](https://github.com/kirilltihonovskywork-hash/lan7500-macos/releases/latest) і виконати
команди з кроку 3 у Терміналі (Xcode не потрібен), перепідключити адаптер.

Повідомлення про результат на вашому Mac і адаптері (issue на GitHub) дуже допоможуть.
