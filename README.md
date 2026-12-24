# Frondly

Frondly syncs old Palm and Windows Mobile handhelds with a current computer. It keeps your contacts, calendar, tasks and memos on both, backs up a Palm, copies files to and from Windows Mobile and installs apps on either one.

It runs on Linux. You can build it for Windows and macOS too, but I haven't tested those. You don't need Palm Desktop or Microsoft's ActiveSync.

<img src="docs/img/devices.png" alt="The Devices page with a Palm and a Windows Mobile handheld, after a sync that sent 28 records to Pocket Outlook" width="640">

The pictures here show made-up records and simulated handhelds.

[What it does](#what-it-does) · [Handhelds](#handhelds) · [Install on Linux](#install-on-linux) · [First sync](#first-sync) · [Your records](#your-records) · [Files, apps and backups](#files-apps-and-backups) · [Desktop calendars and address books](#desktop-calendars-and-address-books) · [OneNote](#onenote) · [Guides](#guides) · [Build from source](#build-from-source)

## What it does

| | Palm | Windows Mobile |
|---|---|---|
| Contacts, calendar and tasks | Yes | Yes, through Pocket Outlook |
| Memos | Yes | Plain-text notes in the [sync folder](docs/files-and-apps.md#copy-files-to-windows-mobile) |
| [Files](docs/files-and-apps.md) | PRC and PDB databases | A folder that syncs both ways |
| [App installs](docs/files-and-apps.md#install-apps) | PRC and PDB | CAB |
| [Backups](docs/files-and-apps.md#back-up-and-restore-a-palm) | Every HotSync | No |
| [OneNote](docs/onenote.md), on Linux | No | Plain-text notes, with OneNote 2010 in Wine |

On Linux you can also sync your records with [Evolution, Thunderbird, Kontact or Google](docs/desktop-sync.md).

## Handhelds

| Handheld | How it connects |
|---|---|
| Palm OS | USB cable on Linux, serial cradle, an adapter that shows up as a serial port, or Network HotSync |
| Windows Mobile 5, and others with the same kind of ActiveSync | IPv4 network, including USB when the computer sees the handheld as a network connection |

Older Pocket PCs, like Pocket PC 2003, connect in a different way that Frondly doesn't have.

I've tested Windows Mobile on one real handheld, an HP iPAQ rx5915, with Frondly on Linux. Its connection was PPP over USB serial, set up by hand.

I've also synced one real Palm, a TX, over its USB cable on Linux: contacts, memos, backups and installing an app. Over Wi-Fi it connected but the TX froze before the sync finished, and I don't know why yet.

These still need testing, so let me know how it goes if you try one:

- Other Palms, and a Palm on a serial cradle. The serial speeds up to 115200 have only run with a simulated Palm.
- Frondly on Windows and macOS.
- Google sync with a real account.

## Install on Linux

Download the package for your distribution from [GitHub Releases](https://github.com/roge-rm/frondly/releases). They're for Debian 13 and Fedora 44 and 45, on 64-bit PCs. For anything else, [build it from source](docs/build.md).

On Debian, install the `.deb` with APT.

```sh
sudo apt install ./frondly_0.6.0-1_amd64.deb
```

On Fedora, download `frondly-release-key.asc` from the release too and import it.

```sh
sudo rpmkeys --import frondly-release-key.asc
```

Then install the RPM for your Fedora version. This one is for Fedora 45.

```sh
sudo dnf install ./frondly-0.6.0-1.fc45.x86_64.rpm
```

## First sync

1. Open Frondly and click **Add device…** on the **Devices** page.
2. Under **Handheld**, pick **Palm** or **Windows Mobile**, and give it a name.
3. Fill in the connection. A USB cable needs nothing else. A serial cradle needs its **Serial port**. A network connection needs the IPv4 addresses of the computer and the handheld.
4. Pick **New profile…** under **Sync profile**, name it and click **Save**. The profile is where Frondly keeps your records, backups and queued apps on this computer.

Then sync it.

- For a Palm, click **Listen for HotSync** and start HotSync on the handheld.
- For Windows Mobile, click **Connect**. When Frondly asks to set up a partnership, choose **Yes** to sync Pocket Outlook. **Connect as guest** only does files and apps.

Windows Mobile connects to port 990. The packages let Frondly use it, but if you built Frondly yourself, [allow port 990](docs/connect.md#allow-port-990-on-linux) first. [Connect your handheld](docs/connect.md) also has the Network HotSync setup and what to check when nothing happens.

## Your records

<img src="docs/img/contacts.png" alt="The Personal data page with a list of contacts and their categories" width="640">

**Personal data** has everything from the handheld under **Contacts**, **Calendar**, **Tasks** and **Memos**. You can add, edit and delete records here, and the changes go to the handheld on the next sync.

**Import…** and **Export…** read and write CSV, and also vCard for contacts, iCalendar for events and tasks, and text files for memos.

Two handhelds can share a profile to get the same records, or each can have its own. Removing a handheld from **Devices** keeps its profile. **Delete…** beside the profile removes it for good, with all its records, backups and queued apps.

## Files, apps and backups

<img src="docs/img/apps.png" alt="The Apps tab of a Windows Mobile handheld, with one CAB sent and two queued" width="640">

Pick a handheld in **Devices** and use its tabs.

- **Apps** queues apps, and the next sync sends them. It takes PRC, PDB and CAB files and can open many Windows installers to get at the files inside.
- **Files** opens a folder that syncs with one on a Windows Mobile handheld. Deleting a file on one side deletes it on the other.
- **Backups** has the databases saved from a Palm. You can export one or put them all back after a reset.

[Files, apps and backups](docs/files-and-apps.md) has the details.

## Desktop calendars and address books

On Linux, Frondly can sync a profile with Evolution, a CardDAV or CalDAV server that Thunderbird or Kontact also uses, or Google. Before it changes anything, it shows what will happen to each record and lets you settle conflicts.

<img src="docs/img/desktop-preview.png" alt="The desktop sync preview, with a contact changed in both places and five other changes" width="640">

Start with a test address book or calendar. [Sync with desktop calendars and address books](docs/desktop-sync.md) has the setup and what gets skipped.

## OneNote

On Linux, Frondly can sync plain-text notes between OneNote Mobile and OneNote 2010 running in Wine. Notes start on the handheld and edits go both ways after that.

<img src="docs/img/onenote.png" alt="The OneNote page set to the connected handheld, with a notebook section chosen" width="640">

[Sync OneNote](docs/onenote.md) has the setup, including the Wine fixes OneNote 2010 may need.

## Guides

| Guide | What's in it |
|---|---|
| [Connect your handheld](docs/connect.md) | Network HotSync, ActiveSync ports and the questions Frondly asks when connecting |
| [Files, apps and backups](docs/files-and-apps.md) | The sync folder, app installs, Windows installers, Palm conduits and restoring a Palm |
| [Sync with desktop calendars and address books](docs/desktop-sync.md) | Evolution, Thunderbird, Kontact and Google |
| [Sync OneNote](docs/onenote.md) | OneNote Mobile with OneNote 2010 in Wine, on a handheld or a Frond emulator |
| [Build from source](docs/build.md) | What to install, build options and the helper programs |

## Build from source

You need CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Add Qt Serial Port for serial cradles and USB cables.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

Desktop sync, OneNote and Windows installers need a few more packages. [Build from source](docs/build.md) lists them, with the notes for Windows.

## Licence

Frondly uses the sync engine and desktop code from [Frond](https://github.com/roge-rm/frond). Both are GPLv3, see [LICENSE](https://github.com/roge-rm/frondly/blob/main/LICENSE).
