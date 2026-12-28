# Handheld compatibility

[Back to the README](../README.md)

[Connect your handheld](connect.md)

## Tested on handhelds

These results include earlier Linux builds and read-only checks on the current development build. Start with [Connect read-only](connect.md#make-a-read-only-backup) and check the inventory before syncing. A file backup can leave out records, programs and cards.

| Handheld | Connection | What worked | Gaps |
|---|---|---|---|
| Palm Zire 72, ROM 05283004 | [USB HotSync](connect.md#palm-with-a-usb-cable) | Read-only backup verified 112 databases | One database could not be opened. Two-way sync and installs untested. |
| Sony CLIÉ TG50, ROM 05000000 | [USB HotSync](connect.md#palm-with-a-usb-cable) | Read-only backup verified all 75 listed databases | Cards, two-way sync and installs untested. |
| Palm TX, Palm OS build unknown | [USB HotSync](connect.md#palm-with-a-usb-cable) | Database backup with omissions, contact and memo changes both ways, pWiki install and repeat sync | Wi-Fi froze during backup. Use USB. Calendar, tasks, cards and restore still need checking. |
| HP iPAQ h4350, Pocket PC 2003, CE 4.20.0 build 14053 | [Pocket PC 2003](connect.md#pocket-pc-2003) | Guest files, partnership, contacts, calendar, tasks, typed notes, CAB install and reconnect | Read-only capture verified 38 files. One folder could not be listed. No full restore. |
| HP iPAQ rx5915, French Windows Mobile 5, OS 5.1.195, AKU 2.6.0 | [USB cable or PPP](connect.md#windows-mobile) | Password prompt, partnership, Outlook changes, file transfer, CAB install and reconnect | PPP sometimes needed a port reset. No full restore. |

## Browsing a connected handheld

In **Devices**, choose the handheld, open **Files** and click **Connect to browse storage…**. Start HotSync on a Palm. Its internal databases and any cards available through VFS appear separately. On Pocket PC and Windows Mobile, look for the card in the top folder.

The [storage browser](files-and-apps.md#browse-storage) read the top folder and all 1,314 entries in the Windows folder on a real rx5915 over USB. A small system file copied back and verified. This checked the file operations only. Navigation and multiple selection were tested with simulated storage. Card access still needs hardware checks.

## Infrared through Pollen

Use [Infrared via Pollen](connect.md#infrared-via-pollen). These checks used Linux and a real Pollen bridge. The USB or Wi-Fi connection is between Pollen and the computer.

| Handheld | Connection | Result |
|---|---|---|
| Palm IIIxe | USB and Wi-Fi | All 13 databases saved. A memo went both ways. After losing alignment, a fresh backup matched. |
| Sony CLIÉ SL10 | USB | All 16 databases saved. |
| Palm TX | USB | 291 databases saved. Two wouldn’t open and two Wi-Fi libraries exceeded the transfer limit. |
| HP iPAQ h4350 | USB | 38 files saved. Application Data couldn’t be listed. A contact went both ways using an existing partnership. |

The memo and contact tests used individual records. Automatic sync through Pollen has been tested with simulated handhelds. Windows Mobile 5 and 6 over infrared still need a hardware check.

## Other Windows USB cradles

On Linux, plug in the handheld and turn it on. Choose **Pocket PC 2003** for 2003 and 2003 SE or **Windows Mobile** for 5 and 6. Select **USB cable** and **Refresh ports**. If Linux loaded the `ipaq` serial driver, look for a USB port with the device ID in brackets. Select that port and use the same socket next time.

**Any** only picks up interface 0 on `03f0:1016`. Frondly leaves the driver attached on manually selected alternative interfaces. If the handheld stops answering, unplug it and plug it back in. If the computer sees a network interface instead, use [ActiveSync over IP](connect.md#over-a-network) for Windows Mobile.

## Simulator checks and untested models

The tests use made-up records and protocol messages. A matching port or version alone can't tell you whether a handheld will sync.

| Family | Where to start | What the tests cover and what remains open |
|---|---|---|
| Palm III, V, Vx, m100 and m500 with a serial cradle | [Serial cradle](connect.md#palm-with-a-serial-cradle) | HotSync at 9600, 19200, 38400, 57600 and 115200, reconnect and classic record conversion. No physical serial cradle checked. |
| m505, m515, Tungsten, Zire, LifeDrive | [Palm USB](connect.md#palm-with-a-usb-cable) | Linux visor port selection, classic and Garnet records. Check each volume separately in Files. Card access and internal disks need hardware checks. |
| Handspring Visor, other Sony CLIÉs, Treo and Centro | [Palm USB](connect.md#palm-with-a-usb-cable) | Simulated Handspring visor and Sony clie_3.5 and clie_5 ports. Vendor cards, phone fields and extensions are unverified. Keep an original database backup before editing. |
| Pocket PC 2003 SE, Dell Axim, ASUS MyPal and other iPAQs | [Choose a port](#other-windows-usb-cradles) | Serial interface selection and simulated PocketPC CE 4.21 record sync. Specific cradle and model combinations unverified. |
| Windows Mobile 5, 6, 6.1 and 6.5, including Axim X51v, HTC, Samsung and ASUS | [Windows Mobile](connect.md#windows-mobile) | Simulated serial and IP connections. Check the network addresses for PPP or RNDIS. Only the rx5915 has the physical results above. |
| Windows Mobile Standard phones | [Windows Mobile](connect.md#windows-mobile) | The simulated phone can accept or refuse an unlock request. Try the keypad and soft keys on the phone. Keypad setup, partnership and installation prompts need checking. |
| Pocket PC 2000 and 2002 | [Choose a port](#other-windows-usb-cradles) under Pocket PC 2003 | Try Connect read-only on a compatible USB serial interface. A simulated CE 3.0 device allowed document recovery. Earlier Outlook stores, sync and installs are unsupported. |
| Handheld PC, including Jornada 680, 690, 720, 728 and NEC MobilePro | Same read-only option if a compatible USB interface appears | Simulated H/PC file recovery only. No verified CE 2.x protocol, physical serial cradle, store reader, sync or install. |

For the older Windows tests the simulator uses the same file calls as Pocket PC 2003. A real handheld may use different calls. Frondly blocks normal sync and file browsing on legacy connections unless the handheld reports PocketPC and CE 4.20 or 4.21.
