# Frondly

Frondly syncs old Palm and Windows Mobile handhelds with a current computer. Your contacts, calendar, tasks and memos stay the same on both.

It runs on Linux. It builds for Windows and macOS too, but I haven't tested those. You don't need Palm Desktop or ActiveSync.

<img src="docs/img/devices.png" alt="The Devices page with a Palm and a Windows Mobile handheld, after a sync that sent 28 records to Pocket Outlook" width="640">

The records in the pictures are made up and the handhelds are simulated.

[What it does](#what-it-does) · [Handhelds](#handhelds) · [Install on Linux](#install-on-linux) · [First sync](#first-sync) · [Your records](#your-records) · [Files, apps and backups](#files-apps-and-backups) · [Desktop calendars and address books](#desktop-calendars-and-address-books) · [OneNote](#onenote) · [Guides](#guides) · [Build from source](#build-from-source)

## What it does

| | Palm | Windows Mobile |
|---|---|---|
| Contacts, calendar and tasks | Yes | Yes, through Pocket Outlook |
| Memos | Yes | Plain-text notes in the [sync folder](docs/files-and-apps.md#copy-files-to-windows-mobile) |
| [Files](docs/files-and-apps.md) | PRC and PDB databases | A folder that syncs both ways |
| [App installs](docs/files-and-apps.md#install-apps) | PRC and PDB | CAB |
| [Backups](docs/files-and-apps.md#back-up-and-restore-a-palm) | Every HotSync | No |
| [OneNote](docs/onenote.md), on Linux | No | Plain-text notes |

Frondly also syncs with [Evolution, Thunderbird, Kontact and Google](docs/desktop-sync.md) on Linux.

## Handhelds

| Handheld | How it connects | Tested with |
|---|---|---|
| Palm OS | USB cable on Linux, serial cradle, or Network HotSync | Palm TX, over USB |
| Windows Mobile 5, and others with the same kind of ActiveSync | A network connection, which can run over USB | HP iPAQ rx5915, with PPP over USB |

I tested both on Linux. Older Pocket PCs, like Pocket PC 2003, connect in a way Frondly doesn't have.

My TX freezes partway through a HotSync over Wi-Fi. I don't know why yet, so use the USB cable if you have one.

I haven't tested these. Let me know how it goes if you try one.

- Other Palms
- A Palm on a serial cradle
- Frondly on Windows or macOS
- Google with a real account

## Install on Linux

The packages are for Debian 13 and Fedora 44 and 45, on 64-bit PCs. For anything else, [build it from source](docs/build.md).

On Debian, add my [apt repo](https://hunke.ws/apt/) and install Frondly from it. It updates with the rest of the system.

```sh
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
sudo apt install frondly
```

On Fedora, download the RPM for your version and `frondly-release-key.asc` from [GitHub Releases](https://github.com/roge-rm/frondly/releases). The `.deb` is there too.

Import the key.

```sh
sudo rpmkeys --import frondly-release-key.asc
```

Install the RPM. This one is for Fedora 45.

```sh
sudo dnf install ./frondly-0.6.0-1.fc45.x86_64.rpm
```

## First sync

1. Open Frondly and click **Add device…** on the **Devices** page.
2. Under **Handheld**, pick **Palm** or **Windows Mobile**, and give it a name.
3. Pick the connection. A serial cradle needs its **Serial port**. A network connection needs the IPv4 addresses of the computer and the handheld.
4. Pick **New profile…** under **Sync profile**, name it and click **Save**. Your records and backups are kept in the profile.

On a Palm, click **Listen for HotSync** and start HotSync on the handheld.

On Windows Mobile, click **Connect**. Choose **Yes** when Frondly asks to set up a partnership. **Connect as guest** only does files and apps.

If Frondly isn't allowed to use a port, it shows the command that fixes it. See [Connect your handheld](docs/connect.md) if nothing happens.

## Your records

<img src="docs/img/contacts.png" alt="The Personal data page with a list of contacts and their categories" width="640">

**Personal data** has the records from the handheld. You can add, edit and delete them here. Changes go to the handheld on the next sync.

**Import…** and **Export…** use these files.

| Records | Files |
|---|---|
| Contacts | CSV, vCard |
| Calendar and tasks | CSV, iCalendar |
| Memos | CSV, text |

Two handhelds on the same profile get the same records. Removing a handheld from **Devices** keeps its profile. **Delete…** beside the profile deletes it for good, including the backups and queued apps.

## Files, apps and backups

<img src="docs/img/apps.png" alt="The Apps tab of a Windows Mobile handheld, with one CAB sent and two queued" width="640">

Pick a handheld in **Devices** and use its tabs.

- **Apps** queues PRC, PDB and CAB files for the next sync. It can also get them out of many Windows installers.
- **Files** opens a folder that syncs with one on Windows Mobile. Deleting a file on one side deletes it on the other.
- **Backups** has the databases saved from a Palm. Export one, or put them all back after a reset.

See [Files, apps and backups](docs/files-and-apps.md).

## Desktop calendars and address books

This is for Linux. A profile can sync with one of these.

- Evolution
- A CardDAV or CalDAV server, which Thunderbird and Kontact can use too
- Google

You see what happens to each record before anything changes. Conflicts are settled there too.

<img src="docs/img/desktop-preview.png" alt="The desktop sync preview, with a contact changed in both places and five other changes" width="640">

Start with a test address book or calendar. See [Sync with desktop calendars and address books](docs/desktop-sync.md) for the setup and what gets skipped.

## OneNote

This is for Linux. Plain-text notes sync between OneNote Mobile and OneNote 2010 in Wine. A note has to start on the handheld. Edits go both ways after that.

<img src="docs/img/onenote.png" alt="The OneNote page set to the connected handheld, with a notebook section chosen" width="640">

See [Sync OneNote](docs/onenote.md) for the setup and the Wine fixes OneNote 2010 may need.

## Guides

| Guide | What's in it |
|---|---|
| [Connect your handheld](docs/connect.md) | USB, serial and network connections, port permissions and the questions Frondly asks when connecting |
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

Desktop sync, OneNote and Windows installers need more packages. See [Build from source](docs/build.md) for those and for Windows.

## Licence

Frondly uses the sync engine and desktop code from [Frond](https://github.com/roge-rm/frond). Both are GPLv3. See [LICENSE](https://github.com/roge-rm/frondly/blob/main/LICENSE).
