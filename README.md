# Frondly

Frondly is a Linux desktop organiser and sync program for Palm OS, Pocket PC 2003 and Windows Mobile handhelds. You can use it in place of Palm Desktop and ActiveSync to edit your records, sync several handhelds, install software, copy files and make backups.

<img src="docs/img/devices.png" alt="Device overview and sync controls for the Home profile" width="640">

[Quick start](#quick-start) · [Handhelds](#handhelds) · [Install](#install-frondly) · [Sync](#sync-a-palm-and-an-ipaq) · [Desktop apps](#sync-with-desktop-apps) · [Files and apps](#copy-files-and-install-apps) · [Backups and recovery](#back-up-or-recover-a-handheld) · [Build](#build-from-source)

## Quick start

1. [Install Frondly](#install-frondly) from my [apt repo](https://hunke.ws/apt/) or get a [Debian or Fedora package](https://github.com/roge-rm/frondly/releases/latest).
2. In **Devices**, click **Add device…**, give the handheld a name and choose [how it connects](#handhelds).
3. Under **Sync profile**, choose **New profile…**, give it a name and click **Save**. If you’re bringing an old handheld back to life, choose **Read-only, choose later** and [take a backup first](#back-up-or-recover-a-handheld).
4. For a Palm, click **Listen for HotSync** and start HotSync on the Palm. For Pocket PC or Windows Mobile, click **Connect** and accept a partnership to sync Pocket Outlook. **Connect as guest** lets you copy files and install apps.

Open **Personal data** to see your contacts, calendar, tasks and memos. You can work on them with the handheld unplugged. Frondly keeps them on your computer and works without an online account.

## Handhelds

| Handheld | Connections | What syncs |
|---|---|---|
| Palm OS | [USB](docs/connect.md#palm-with-a-usb-cable), [serial cradle](docs/connect.md#palm-with-a-serial-cradle), [Network HotSync](docs/connect.md#palm-over-a-network), [infrared](docs/connect.md#infrared-via-pollen) | Contacts, calendar, tasks and memos. HotSync also backs up the Palm’s databases. |
| [Pocket PC 2003 and 2003 SE](docs/connect.md#pocket-pc-2003) | USB, [infrared](docs/connect.md#infrared-via-pollen) | Pocket Outlook contacts, appointments, tasks and typed notes, including notes outside the sync folder |
| [Windows Mobile 5 and 6](docs/connect.md#windows-mobile) | USB or ActiveSync over IP, including a network connection over USB | Pocket Outlook contacts, appointments and tasks, files and plain-text notes in the sync folder |
| [Psion EPOC](docs/connect.md#psion-epoc) | Serial cable | Browse folders, copy files to the computer and back up a drive. Read-only, untested on a real Psion. |

I’ve synced a Palm TX, HP iPAQ h4350 and HP iPAQ rx5915 on Linux. I’ve also backed up a Zire 72 and Sony CLIÉ TG50 over USB. My TX can freeze during Wi-Fi HotSync, so I use USB.

See [Handheld compatibility](docs/handhelds.md) for the models and drivers I’ve tried. Serial cradles, Pocket PC 2003 SE and Windows Mobile 6 have only had simulator checks. If you try another model or cable, let me know how it goes.

### Infrared with Pollen

If you have a Palm with an IR port and no cradle, you can use [Pollen](https://github.com/roge-rm/pollen). Connect Pollen to the computer by USB or Wi-Fi, choose **Infrared via Pollen** in Frondly and point the Palm at it. Use **Local** HotSync. For Wi-Fi, [check the fingerprint and enter the IR key](docs/connect.md#infrared-via-pollen).

I’ve backed up a Palm IIIxe, Sony CLIÉ SL10, Palm TX and iPAQ h4350 this way. A memo on the IIIxe and a contact on the h4350 went both ways. Automatic merging over infrared has only been checked in simulation. Allow plenty of time for a large backup. The TX took about 97 minutes for 25 MB.

## Install Frondly

Debian packages are available for 64-bit Intel and AMD PCs (amd64) and 64-bit Arm computers (arm64), including Raspberry Pis running 64-bit Raspberry Pi OS Trixie. The Fedora RPM is for x86_64. [Windows and Mac builds](docs/desktop-hosts.md) are experimental. The Windows tests used simulated connections. The Windows build includes an experimental classic Outlook connection. I haven’t built it on a Mac yet.

### Debian 13

Add my apt repo to get updates with the rest of the system.

```sh
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
sudo apt install frondly
```

### Fedora 45

Download the Fedora 45 RPM and `frondly-release-key.asc` from [Releases](https://github.com/roge-rm/frondly/releases/latest). In the download folder, import the key and install the RPM.

```sh
sudo rpmkeys --import frondly-release-key.asc
sudo dnf install ./frondly-0.10.0-1.fc45.x86_64.rpm
```

## Sync a Palm and an iPAQ

A profile is one set of records on your computer. In the picture above, all three handhelds use **Home**. If you change a phone number on the Palm TX and HotSync it, you’ll see the new number in **Personal data**. Connect the iPAQ to pick up the change.

To do this, choose the same **Sync profile** when adding the second handheld. Choose separate profiles if you want to keep two people’s records apart.

### Choose what goes where

Open **Sync rules and history…** for each handheld. For example, you can edit contacts on either side, send appointments from the computer, leave tasks alone and bring memos back from the Palm.

<img src="docs/img/rules.png" alt="Sync rules with contacts set to Handheld to computer" width="640">

Clear **Sync deletions** to keep the other copy when you delete a record. Tick **Preview** to check changes as they arrive. If both copies changed, you can compare them before choosing one. [Sync history](docs/connect.md#undo-a-change) lets you undo a change on the computer.

[Record details](docs/record-details.md) covers categories, private records, recurring appointments and fields that only one handheld can store. To move records between programs, use **Import…** and **Export…** with CSV, vCard for contacts, iCalendar for events and tasks or text for memos.

In **Personal data**, search the selected record type or filter by category. Choose which contact columns to show, tick off tasks or select a memo to read it.

In **Calendar**, choose Agenda, Month, Week or Day. Double-click a date to start an appointment. A repeating appointment appears once per series in the list. Editing it changes the series.

<img src="docs/img/calendar.png" alt="Calendar with appointments for the selected month" width="640">

## Sync with desktop apps

You can keep your contacts in an Evolution address book, your calendar on a server and your tasks and memos in Frondly. Choose a source for each under **Accounts & sync**, **Organiser accounts**.

| Source | What you can use |
|---|---|
| [Evolution and GNOME](docs/desktop-sync.md#evolution-or-gnome) | Address books, calendars, task lists and memo lists |
| [CardDAV and CalDAV](docs/desktop-sync.md#thunderbird-or-kontact) | Contacts and calendars, plus tasks and memos where the server supports them. Thunderbird and Kontact can use the same server. |
| [Google](docs/desktop-sync.md#google-contacts-or-calendar) | Contacts and Calendar, tested with simulated replies |
| [Microsoft 365](docs/desktop-hosts.md#microsoft-365) | Read contacts and events, tested with simulated replies |

### Sync everything

In **Devices**, tick **Preview changes before syncing everything** and click **Sync everything**. Frondly brings the selected desktop changes into the profile, syncs the handheld, then sends handheld edits back to the desktop sources. Start with a test address book or calendar.

If the connection drops, [Retry unfinished sync](docs/connect.md#if-a-sync-stops) can finish the desktop part after you unplug the handheld. Paired folders and OneNote run separately.

| Personal data in the Home profile | Sources for the Home profile |
|---|---|
| <img src="docs/img/contacts.png" alt="Contacts in the Home profile" width="640"> | <img src="docs/img/accounts.png" alt="Organiser account and collection for each record type" width="640"> |

### Sync OneNote Mobile

On Linux, [sync plain-text notes](docs/onenote.md) with OneNote 2007 or 2010 running in Wine. Start a note on a Windows Mobile handheld or in the [Frond emulator](docs/onenote.md#use-a-frond-emulator), then edit it on either side. Choose **OneNote** in **Accounts & sync** to select a notebook section and sync.

## Copy files and install apps

| What you have | What to do |
|---|---|
| A PRC, PDB or CAB | Choose **Apps**, then [Queue files…](docs/files-and-apps.md#install-apps). Sync to send the files. Finish a CAB install on the handheld. |
| A Windows setup program | Frondly can extract handheld files from many installers. If the installer needs Palm Desktop or ActiveSync, [run it in Wine through Frondly](docs/files-and-apps.md#run-a-windows-installer). Frondly can also run compatible Palm conduits during HotSync. |
| A Palm database or a file on a card | In **Files**, [browse storage](docs/files-and-apps.md#browse-storage) and choose **Save as…**. Palm cards need VFS over HotSync. |
| Photos, recordings or music | [Pair folders](docs/files-and-apps.md#sync-folders), choose which files to copy and click **Sync folders**. By default, deleting a file leaves the other copy in place. |
| Windows Mobile documents | [Open the sync folder](docs/files-and-apps.md#copy-files-to-windows-mobile) to exchange files with `Frond Sync` on the handheld. Deletions can travel both ways. Plain-text notes appear in **Memos** under `WM5 Notes`. |

| Windows Mobile apps | OneNote Mobile |
|---|---|
| <img src="docs/img/apps.png" alt="A CAB queued for the next sync" width="640"> | <img src="docs/img/onenote.png" alt="OneNote settings for a connected handheld" width="640"> |

The screenshots use made-up records and simulated handhelds.

## Back up or recover a handheld

### If you just found your old handheld

Choose **Connect read-only…**. On a Palm, start HotSync. On a Pocket PC or Windows Mobile handheld, unlock it if asked. Click **Back up now…** and choose a private folder. Check `Inventory.txt` for anything Frondly couldn’t read.

A [read-only backup](docs/connect.md#make-a-read-only-backup) leaves changes pending for the next sync. The Palm may say the operation was interrupted at the end. Check the result in Frondly.

Palm backups contain internal databases and applications. On Windows handhelds you get documents, original notes and accessible files in Application Data. A file copy can miss Outlook records. Back up cards separately.

### If you’re already syncing

Use **Device settings**, **Automatic backups…** to [schedule dated copies](docs/connect.md#back-up-before-syncing) by days or syncs. A required backup that skips anything stops sync before writes. On my h4350 Frondly couldn’t list `\Application Data`. Check the inventory before changing the schedule.

Keep the whole backup folder together. It can contain private records. Open **Backups & recovery** to [compare two backups](docs/connect.md#browse-and-recover-a-dated-backup), recover selected records to a new profile or import a profile. Use **Personal data**, **Profile tools** to [move a profile to another computer](docs/connect.md#move-your-profiles).

### If all you have is a backup or an old computer

- [Recover desktop data…](docs/desktop-sync.md#recover-old-desktop-data) reads Palm databases, J-Pilot and pilot-link folders and Outlook exports into a new profile with sync paused. The Palm Desktop table reader is experimental. PST, OST and STG files need a separate export first.
- [View drawings and recordings](docs/connect.md#notes-recordings-and-expenses) in Pocket PC notes, Palm Note Pad and Voice Memo. Export a drawing as PNG, a supported recording as WAV or Palm expenses as CSV. Keep the original for anything the viewer can’t show.
- After a reset, [restore a Palm backup](docs/files-and-apps.md#back-up-and-restore-a-palm) or [put back one database or application](docs/connect.md#palm-databases-and-applications).

Removing a handheld from **Devices** keeps its profile. **Delete…** beside the profile removes it permanently, including its backups and queued apps.

## Build from source

You need CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Add Qt Serial Port for serial cradles and USB, and Qt Multimedia for audio playback. See [Build from source](docs/build.md) for Linux packages, libslirp, desktop sync, installer helpers and OneNote.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

## Licence

Frondly uses the sync engine and desktop code from [Frond](https://github.com/roge-rm/frond), my PDA emulator. Both are licensed under [GPLv3](LICENSE).
