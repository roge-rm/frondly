# Frondly

Frondly syncs contacts, appointments, tasks and memos between a Linux computer and Palm OS, Pocket PC 2003 and Windows Mobile handhelds. You can also take a copy of an old handheld before you decide what to sync, without installing Palm Desktop or ActiveSync.

<img src="docs/img/devices.png" alt="Frondly’s Devices page with a Palm and a Windows Mobile handheld after a sync" width="640">

[Quick start](#quick-start) · [Handhelds](#handhelds) · [Install](#install-frondly) · [Backups](#back-up-a-handheld) · [Sync](#sync-your-records) · [Recovery](#recover-old-data) · [Files and apps](#copy-files-and-install-apps) · [Screenshots](#screenshots) · [Build](#build-from-source)

## Quick start

1. [Install Frondly](#install-frondly) from the [apt repo](https://hunke.ws/apt/) or download the [Debian or Fedora package](https://github.com/roge-rm/frondly/releases/latest).
2. In **Devices**, click **Add device…**. Choose your [handheld and connection](#handhelds), give it a name and set **Sync profile** to **Read-only, choose later**.
3. Click **Connect read-only…**. On a Palm, start HotSync. On a Pocket PC or Windows Mobile handheld, unlock it if asked.
4. Click **Back up now…** and choose a private folder. Check `Inventory.txt` in the new folder for anything Frondly couldn’t read. You can [browse the copy](#recover-old-data) with the handheld unplugged or [set up sync](#sync-your-records).

## Handhelds

| Handheld | How to connect | What you can sync |
|---|---|---|
| Palm OS | [USB cable](docs/connect.md#palm-with-a-usb-cable), [serial cradle](docs/connect.md#palm-with-a-serial-cradle), [Network HotSync](docs/connect.md#palm-over-a-network) or [infrared](docs/connect.md#infrared-via-pollen) | Contacts, calendar, tasks and memos |
| [Pocket PC 2003 and 2003 SE](docs/connect.md#pocket-pc-2003) | USB cable or infrared | Pocket Outlook contacts, calendar, tasks and typed notes, including notes outside the sync folder |
| [Windows Mobile 5 and 6](docs/connect.md#windows-mobile) | USB cable or ActiveSync over IP, including a network connection over USB | Pocket Outlook contacts, calendar and tasks, plus plain-text notes in the sync folder |

I’ve synced a Palm TX, an HP iPAQ h4350 and an HP iPAQ rx5915 on Linux. I’ve also tried read-only USB backups on a Zire 72 and a Sony CLIÉ TG50. My TX sometimes freezes during a Wi-Fi backup, so I use USB.

The [handheld guide](docs/handhelds.md) lists the models, drivers, skipped files and simulator checks. I haven’t tried a physical serial cradle, a Windows Mobile 6 handheld or a Pocket PC 2003 SE handheld. Let me know how you get on with other models and cables.

### Use infrared

[Made a Pollen bridge?](https://github.com/roge-rm/pollen) Connect it to the computer by USB or Wi-Fi, choose **Infrared via Pollen** and point the handheld at it. On a Palm use **Local** HotSync. For Wi-Fi you’ll need Pollen’s certificate fingerprint and IR key. See [Set up infrared](docs/connect.md#infrared-via-pollen).

I’ve backed up a Palm IIIxe, Sony CLIÉ SL10, Palm TX and iPAQ h4350 this way. I also tried a memo on the IIIxe and a contact on the h4350 in both directions. Automatic merging over infrared has only been tested with simulated handhelds. Allow plenty of time for a large backup. The TX took about 97 minutes for 25 MB.

## Install Frondly

The packages are for 64-bit Intel and AMD PCs. [Windows and Mac builds](docs/desktop-hosts.md) are experimental. The Windows tests used simulated connections. I haven’t built it on a Mac yet.

### Debian 13

Add my apt repo to get updates with the rest of the system.

```sh
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
sudo apt install frondly
```

### Fedora 44 and 45

Download the RPM for your Fedora version and `frondly-release-key.asc` from [Releases](https://github.com/roge-rm/frondly/releases/latest). In the download folder, import the key and install the RPM. For Fedora 44, change `fc45` to `fc44`.

```sh
sudo rpmkeys --import frondly-release-key.asc
sudo dnf install ./frondly-0.8.0-1.fc45.x86_64.rpm
```

## Back up a handheld

A [read-only backup](docs/connect.md#make-a-read-only-backup) leaves the handheld’s changes pending for its next sync. On a Palm, HotSync may say the operation was interrupted at the end. Check the result in Frondly.

| Handheld | What’s in the copy | What to check |
|---|---|---|
| Palm | Internal databases and applications as PDB and PRC files | Some databases refuse a backup. Keep the list of skipped items. |
| Pocket PC and Windows Mobile | Documents, original notes and accessible files in Application Data | A file copy can miss Outlook records. Sync those through a partnership. |

Keep the whole backup folder together. It can contain private records. Back up cards separately.

For [dated backups](docs/connect.md#back-up-before-syncing), select a device with a profile and click **Backups…**. Set how many days or syncs to wait between copies. If a required backup skips something, Frondly stops before writing changes. On my h4350 it couldn’t list `\Application Data`. Check the inventory before changing the schedule.

## Sync your records

1. In **Devices**, click **Edit…** and choose **New profile…** under **Sync profile**. Give it a name and click **Save**. Two handhelds can share a profile.
2. Open **Sync rules and history…**. For example, copy contacts both ways, bring memos in from the handheld and leave the calendar off. Clear **Copy deletions** to keep the other copy when you delete a record.
3. On a Palm click **Listen for HotSync** and start HotSync on the handheld. On a Pocket PC or Windows Mobile handheld click **Connect** and accept a partnership for Pocket Outlook. **Connect as guest** handles files and apps.
4. Open **Personal data** to check or edit your records. Changes go back on the next sync according to your [rules](docs/connect.md#sync-rules-and-history).

If Frondly needs permission to use a port it shows the command to run. See [Connect your handheld](docs/connect.md) for USB drivers, IP addresses, passwords and what to do if the wrong handheld connects.

[Record details](docs/record-details.md) explains private records, overnight appointments and fields that only one handheld can store. To undo a change on the computer, open [Sync history](docs/connect.md#undo-a-change). The next sync can carry that edit back to the handheld.

### Include a desktop calendar or address book

On Linux you can [set up Evolution, Google, CardDAV or CalDAV](docs/desktop-sync.md). Thunderbird and Kontact can use the same server. Start with a test calendar or address book. Google has only been checked with simulated replies.

Choose the profile in **Sync sources**. In **Devices**, tick **Preview changes when syncing everything** and click **Sync everything**. Frondly brings in desktop changes, syncs the handheld and sends handheld edits back to the desktop sources. If both copies changed, you can choose which to keep.

If a connection drops, [Retry unfinished sync](docs/connect.md#if-a-sync-stops) can finish the desktop part after you’ve unplugged the handheld.

### Use OneNote Mobile

On Linux, [OneNote Mobile](docs/onenote.md) can sync plain text with OneNote 2007 or 2010 running in Wine. Start a note on the handheld, then edit it on either side. The guide includes the Wine setup.

## Recover old data

| What you have | Where to start |
|---|---|
| A dated backup | In **Personal data**, open **Profile tools** and [browse dated backups](docs/connect.md#browse-and-recover-a-dated-backup). Compare two dates or recover selected records to a new profile. |
| Drawings or recordings | [View a note](docs/connect.md#notes-recordings-and-expenses), export a drawing as PNG or save a supported recording as WAV. Keep the original for formatting and anything the viewer can’t show. |
| A reset Palm | [Restore a Palm backup](docs/files-and-apps.md#back-up-and-restore-a-palm) or [restore one database or application](docs/connect.md#palm-databases-and-applications). |
| Palm Desktop, J-Pilot or pilot-link files, or an Outlook export | Choose **Profile tools** and [Recover desktop data…](docs/desktop-sync.md#recover-old-desktop-data). Check the preview. The new profile starts with sync paused. The Palm Desktop table reader is experimental. PST, OST and STG files need a separate export first. |
| A profile on another computer | [Export the profile](docs/connect.md#move-your-profiles) with the backups you want, then import it on the new computer. |

For individual records, **Import…** and **Export…** support CSV, vCard for contacts, iCalendar for events and tasks, and text for memos.

Removing a handheld from **Devices** keeps its profile. **Delete…** beside the profile removes it permanently, including its backups and queued apps.

## Copy files and install apps

- In **Files**, [browse storage](docs/files-and-apps.md#browse-storage) to save a Palm database or copy files. Palm cards need VFS over HotSync.
- [Pair a folder](docs/files-and-apps.md#sync-folders) for photos, recordings, music or all files. Click **Sync pair** to run it. Copying deletions starts off. In the separate [Windows Mobile sync folder](docs/files-and-apps.md#copy-files-to-windows-mobile), deletions can travel both ways.
- In **Apps**, [queue a PRC, PDB or CAB](docs/files-and-apps.md#install-apps) for the next sync. Frondly can also [extract handheld apps from many Windows installers](docs/files-and-apps.md#run-a-windows-installer).

## Screenshots

These use made-up records and simulated handhelds.

| Contacts and categories | Desktop changes and conflicts |
|---|---|
| <img src="docs/img/contacts.png" alt="Contacts listed by category in Personal data" width="640"> | <img src="docs/img/desktop-preview.png" alt="Preview of a contact edited in both places and five other changes" width="640"> |

| Windows Mobile apps | OneNote Mobile |
|---|---|
| <img src="docs/img/apps.png" alt="One CAB sent and two queued" width="640"> | <img src="docs/img/onenote.png" alt="A connected handheld and its OneNote notebook section" width="640"> |

## Build from source

You need CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Add Qt Serial Port for serial cradles and USB, and Qt Multimedia for audio playback. See [Build from source](docs/build.md) for Linux packages, libslirp, desktop sync, installer helpers and OneNote.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

## Licence

Frondly uses the sync engine and desktop code from [Frond](https://github.com/roge-rm/frond), my PDA emulator. Both are licensed under [GPLv3](LICENSE).
