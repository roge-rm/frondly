# Frondly

Frondly syncs old Palm and Windows Mobile handhelds with a current computer, so your contacts, calendar, tasks and memos are the same on both. It also copies files, installs apps and backs up a Palm every time you HotSync. You don't need Palm Desktop or ActiveSync.

Tested on Linux, Windows and MacOS builds have not been tested or packaged yet.

<img src="docs/img/devices.png" alt="The Devices page with a Palm and a Windows Mobile handheld, after a sync that sent 28 records to Pocket Outlook" width="640">

The records in the pictures are made up and the handhelds are simulated.

---

## What's in it

| | Palm | Windows Mobile |
|---|---|---|
| Contacts, calendar and tasks | Yes | Yes, through Pocket Outlook |
| Memos | Yes | Plain-text notes in the [sync folder](docs/files-and-apps.md#copy-files-to-windows-mobile). On [Pocket PC 2003](docs/connect.md#pocket-pc-2003), typed notes in any folder |
| [Files](docs/files-and-apps.md) | PRC and PDB databases | A folder that syncs both ways |
| [App installs](docs/files-and-apps.md#install-apps) | PRC and PDB | CAB |
| [Backups](docs/files-and-apps.md#back-up-and-restore-a-palm) | Every HotSync | No |
| [OneNote](docs/onenote.md), on Linux | No | Plain-text notes |

### Your records

<img src="docs/img/contacts.png" alt="The Personal data page with a list of contacts and their categories" width="640">

- Add, edit and delete anything from the handheld in **Personal data**. Changes go over on the next sync.
- **Import…** and **Export…** work with CSV for everything, vCard for contacts, iCalendar for the calendar and tasks, and text for memos.
- Put two handhelds on the same profile and they get the same records.
- Removing a handheld from **Devices** keeps its profile. **Delete…** beside the profile deletes it for good, including the backups and queued apps.

### Files, apps and backups

<img src="docs/img/apps.png" alt="The Apps tab of a Windows Mobile handheld, with one CAB sent and two queued" width="640">

Pick a handheld in **Devices** and use its tabs. There's more in [Files, apps and backups](docs/files-and-apps.md).

- **Apps** queues PRC, PDB and CAB files for the next sync. It can also get them out of many Windows installers.
- **Files** opens a folder that syncs with one on Windows Mobile. Delete a file on one side and it's deleted on the other.
- **Backups** has the databases saved from a Palm. Export one, or put them all back after a reset.

### Desktop calendars and address books

On Linux, a profile can sync with Evolution, Google, or a CardDAV or CalDAV server. Thunderbird and Kontact can use the same server.

<img src="docs/img/desktop-preview.png" alt="The desktop sync preview, with a contact changed in both places and five other changes" width="640">

You see what happens to each record before anything changes, and pick which side to keep if both changed. Try it with a test address book or calendar first. [The desktop sync page](docs/desktop-sync.md) has the setup and what gets skipped.

### OneNote

Also on Linux, plain-text notes sync between OneNote Mobile and OneNote 2007 or 2010 in Wine. A note has to start on the handheld, and after that you can edit it on either side.

<img src="docs/img/onenote.png" alt="The OneNote page set to the connected handheld, with a notebook section chosen" width="640">

OneNote may need a few fixes to run in Wine, those are on [the OneNote page](docs/onenote.md) with the rest of the setup.

---

## Handhelds

| Handheld | How it connects | What I've tested |
|---|---|---|
| Palm OS | USB cable on Linux, serial cradle, or Network HotSync | Palm TX, over USB |
| Windows Mobile 5, and others with the same kind of ActiveSync | USB cable on Linux, or a network connection, which can run over USB | HP iPAQ rx5915, with a USB cable and with PPP over USB |
| Pocket PC 2003 | USB cable on Linux | HP iPAQ h4350 |

I have all three of these myself and tested them on Linux. The USB cable only works with HP iPAQs so far. On Pocket PC 2003, [some details stay on the handheld](docs/connect.md#pocket-pc-2003).

My TX freezes partway through a HotSync over Wi-Fi and I don't know why yet, so use the USB cable if you have one.

I haven't been able to test these, so let me know how it goes if you try one:

- Other Palms and Pocket PCs
- A Palm on a serial cradle
- Frondly on Windows or macOS
- Google with a real account

---

## Installing

The packages are for Debian 13 and Fedora 44 and 45, on 64-bit PCs. For anything else, [build it from source](docs/build.md).

### Debian

The easiest way is my [apt repo](https://hunke.ws/apt/), so it updates with the rest of the system:

```sh
sudo curl -fsSLo /etc/apt/keyrings/hunke.asc https://hunke.ws/apt/hunke.asc
echo "deb [signed-by=/etc/apt/keyrings/hunke.asc] https://hunke.ws/apt stable main" | sudo tee /etc/apt/sources.list.d/hunke.list
sudo apt update
sudo apt install frondly
```

### Fedora

Get the RPM for your version and `frondly-release-key.asc` from [Releases](https://github.com/roge-rm/frondly/releases) (the `.deb` is there too). Import the key, then install the RPM. This one is for Fedora 45:

```sh
sudo rpmkeys --import frondly-release-key.asc
sudo dnf install ./frondly-0.7.0-1.fc45.x86_64.rpm
```

## First sync

1. Open Frondly and click **Add device…** on the **Devices** page.
2. Under **Handheld**, pick **Palm**, **Windows Mobile** or **Pocket PC 2003**, and give it a name.
3. Pick the connection. A serial cradle needs its **Serial port**, and a network connection needs the IPv4 addresses of the computer and the handheld.
4. Pick **New profile…** under **Sync profile**, name it and click **Save**. Your records and backups are kept in the profile.

On a Palm, click **Listen for HotSync** and start HotSync on the handheld.

On Windows Mobile, click **Connect** and choose **Yes** when Frondly asks to set up a partnership. **Connect as guest** only does files and apps.

If Frondly isn't allowed to use a port, it shows you the command that fixes it. If nothing happens at all, check out [Connect your handheld](docs/connect.md).

---

## Building

You need CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Add Qt Serial Port for serial cradles and USB cables.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

Desktop sync, OneNote and Windows installers need a few more packages. Those are in [Build from source](docs/build.md), along with building on Windows.

---

## Licence

Frondly uses the sync engine and desktop code from [Frond](https://github.com/roge-rm/frond), my PDA emulator. Both are GPLv3. See [LICENSE](https://github.com/roge-rm/frondly/blob/main/LICENSE).
