# Frondly

Frondly syncs Palm and Windows Mobile handhelds over serial or a network. It runs on Linux, Windows and macOS and uses Frond’s Sync Manager.

[Quick start](#quick-start) · [Install on Linux](#install-on-linux) · [Device connections](#device-connections) · [Copy files](#copy-files) · [Install applications](#install-applications) · [Sync with other desktop software](#sync-with-other-desktop-software) · [Sync PIM on Linux](#sync-pim-on-linux) · [Sync OneNote](#sync-onenote) · [Build from source](#build-from-source)

## Quick start

1. [Install Frondly](#install-on-linux) or [build it](#build-from-source), then open it.
2. Open **Devices** and click **Add a device…**. Choose your handheld and enter its [connection settings](#device-connections).
3. Choose or create a sync profile. It stores records and queued installs on this computer.
4. For Palm, click **Listen for HotSync** and start HotSync on the handheld. For Windows Mobile, click **Connect** and accept the partnership to sync Pocket Outlook.

## Install on Linux

Download the package for your distribution from [GitHub Releases](https://github.com/roge-rm/frondly/releases). The packages are for Debian 13 Trixie and Fedora 44 and 45 on 64-bit PCs.

### Debian

Install the `.deb` with APT.

```sh
sudo apt install ./frondly_0.5.0-1_amd64.deb
```

### Fedora

Download `frondly-release-key.asc` from the release and import it.

```sh
sudo rpmkeys --import frondly-release-key.asc
```

Install the RPM for your Fedora version. This is the Fedora 45 command.

```sh
sudo dnf install ./frondly-0.5.0-1.fc45.x86_64.rpm
```

### Optional tools

Frondly uses these to open more kinds of installers in **Apps**. The package names are the same on Debian and Fedora.

| Package | Opens |
|---|---|
| `7zip` | 7z archives, self-extracting installers and most setup programs |
| `innoextract` | Inno Setup installers |
| `unshield` | InstallShield cabinets |
| `msitools` | File names in MSI installers |
| `wine` | Installers that have to run, and OneNote 2010 |

For RAR archives on Debian, add `7zip-rar` from the non-free section.

## Device connections

| Handheld | Connection | What syncs |
|---|---|---|
| Palm OS | Serial cradle or adapter exposed as a serial port, or Network HotSync | Contacts, calendar, tasks, memos, database backups and PRC/PDB installs |
| Windows Mobile with WM5-style ActiveSync | IPv4, including USB when the host exposes a network interface | Pocket Outlook, profile files and CAB installs |

The Linux build passed simulated Palm and ActiveSync tests. Physical handhelds and native Windows and macOS builds still need testing.

For Network HotSync, set the Palm’s primary PC address to the computer address in Frondly. Use a link you control. Frondly accepts connections from the handheld address you enter.

For ActiveSync, the handheld connects to TCP ports 990 and 26675 on the computer. The computer wakes the handheld on UDP port 5679. If Linux restricts low ports, forward TCP 990 to a higher port on the same interface. Set Frondly’s port to match, for example `--activesync-port 19990`.

If a different handheld answers, or a Palm that is new or was reset, Frondly asks before syncing it with the saved profile.

If you close Frondly during a sync, it asks whether to stop. Choose **Stop and close** and it finishes the change it’s making first.

## Copy files

- For Palm databases, select the handheld in **Devices**. Use **Backups** to export a PRC or PDB after a HotSync. Use **Apps** to send one to the Palm.
- For Windows Mobile, select the handheld in **Devices**, then click **Open sync folder…** in **Files**. This enables file exchange with `My Documents\Frond Sync` on the handheld. Use portable ASCII names and files up to 16 MB. If both sides change a file, Frondly keeps both versions.

## Install applications

Select the handheld in **Devices** and open **Apps**. Click **Queue files…** to add a Palm PRC or PDB, Windows Mobile CAB or supported installer archive. Sync to send it. Each Windows Mobile sync sends one CAB, so sync again for the next one. Finish CAB installs on the handheld when prompted.

Click **Run Windows installer…** for installers that expect Palm Desktop or ActiveSync. Frond’s helpers collect the files the installer sends. On Unix, put `wine` and `wineserver` on `PATH` and use a Wine build that supports the helpers’ Windows architecture.

## Sync with other desktop software

Open **Personal data** for **Contacts**, **Calendar**, **Tasks** and **Memos**. Profiles use SQLite and support import and export. Frondly can run compatible Palm conduits registered by an installer. Support depends on the installer and your Windows or Wine setup.

Use **Profile tools** for a profile without a saved handheld or with backups from a previous Palm.

Use `--sync-root FOLDER` to change where profiles are stored. On Windows, try an ASCII path if the default folder fails to open.

## Sync PIM on Linux

Choose a profile in **Personal data**, then open **Desktop PIM** in **Sync sources**. Each record type can stay in Frondly or sync with one external collection. Start with a test address book or calendar.

1. Pick **Contacts**, **Calendar**, **Tasks** or **Memos** and choose a source.
2. Click **Load collections**, select a collection and click **Use source**.
3. Click **Preview desktop sync…** to see each record that will change and why others are skipped. For a conflict, compare both versions and pick what to keep under **Choice**. Click **Sync desktop changes** when ready.
4. Sync your handheld. Run desktop sync again to send handheld edits back.

Use **Include deletions** to sync deletions where the source supports them. Before deleting a large share of your records, or when the desktop list comes back empty, Frondly asks first. **Sync without deleting** keeps those records and syncs the rest.

Frondly skips tasks with a due time or an alarm, events over more than one day, events with guests and recurring events in another time zone. Palm and unassigned profiles skip records that exceed Palm text, date, size or category limits. Windows Mobile-only profiles can keep those records.

### Use Evolution or GNOME

Choose **Evolution and GNOME** for local Evolution Data Server collections. Finish editing before syncing. In local calendars and some address books, a sync can overwrite an edit made after Frondly’s last check. Deleting a record on the handheld leaves the Evolution copy in place.

### Use Thunderbird or Kontact

Choose **CardDAV and CalDAV**. Enter the server URL and username from Thunderbird or Kontact. Frondly keeps your password for the session.

Use HTTPS for remote servers. You can also use a local server such as Radicale. Tasks need a task collection. Memos need a collection that supports journal entries.

### Use Google Contacts or Calendar

Enable the People API or Calendar API in a Google Cloud project. Create a **Desktop app** OAuth client and download its JSON file. If the consent screen is in testing, add your account as a test user. [Google desktop OAuth setup](https://developers.google.com/identity/protocols/oauth2/native-app)

Choose **Google** for **Contacts** or **Calendar** in **Sync sources**. Click **Load collections** and select the JSON file. Sign in with your browser. Frondly keeps the token in memory, so sign in again when it expires or you restart Frondly.

Use Google to delete contacts, edit formatted addresses, or delete recurring events and change their times. Frondly skips Google events with attachments, detached recurrence exceptions or ambiguous local times.

## Sync OneNote

On Linux, sync existing plain-text notes from OneNote Mobile 2010 to a local section in OneNote 2010 in Wine. You'll need a Windows Mobile emulator with Office Mobile 2010 and a Frond build with private RAPI sockets.

1. Start Frond with ActiveSync and `--rapi-listen unix:/path/to/private/frond-rapi.sock`. Open ActiveSync in Windows Mobile and let it connect.
2. Open **OneNote** in **Sync sources**. Enter the socket path and select the Wine prefix for OneNote 2010.
3. Open a local notebook in OneNote. In Frondly, click **Load sections**, choose a section and click **Sync notes**.

Edit the note on either side and click **Sync notes** again. If both sides changed, Frondly keeps both versions. Open **View conflicts…** to see them, then make both the same and sync again.

If a sync stops while it makes a desktop page, the note can show up under **Interrupted notes…**. Check OneNote for an empty page, then choose **Try again** or **Leave out**.

Plain notes can use printable ASCII, line breaks, visible Latin-1 characters such as é and ñ and the euro sign. Frondly skips other scripts, title changes, formatting, attachments, new desktop-only pages and deletions. It can sync up to 16,384 notes.

While it reads or writes a note, Frondly keeps a copy in the handheld’s `\Temp` folder and removes it afterwards. If the connection drops, the next sync removes what was left.

Frondly remembers which page it created for each note, even if you change `--sync-root`. If the mapping is lost, Frondly skips notes that match an existing page’s title or sync marker.

Finish editing before syncing. OneNote can reject a write with an older page timestamp. If Wine leaves out that timestamp, Frondly checks the page before writing. An edit after the check can still be overwritten.

### Open OneNote 2010 in Wine

If OneNote 2010 says Desktop Experience is missing, close it and add the InkDisp registry value. This let OneNote finish setup and create a notebook in a 32-bit Wine 10.0 prefix. [Wine bug 47135, comment 11](https://bugs.winehq.org/show_bug.cgi?id=47135#c11)

Replace `/path/to/office-prefix` with your Office prefix. Wine’s default is `$HOME/.wine`.

```sh
WINEPREFIX="/path/to/office-prefix" wine reg add \
  'HKLM\Software\Classes\CLSID\{937C1A34-151D-4610-9CA6-A8CC9BDB5D83}\TypeLib' \
  /ve /t REG_SZ /d '{7D868ACD-1A5D-4a47-A247-F39741353012}' /reg:32
```

If OneNote opens and crashes, set it to use Office’s RichEdit library. Wine 10.0 needed this too.

```sh
WINEPREFIX="/path/to/office-prefix" wine reg add \
  'HKCU\Software\Wine\AppDefaults\ONENOTE.EXE\DllOverrides' \
  /v riched20 /t REG_SZ /d native,builtin /f
```

Open OneNote again using the same prefix.

## Build from source

Install CMake 3.20 or later, Git, a C++17 compiler and Qt 6.5 or later with Widgets, Network and XML. Add Qt Serial Port for serial cradles.

On Windows, use MinGW-w64 with Qt. Run the fetch script in a POSIX shell such as Git Bash. Installer helpers need GNU make and MinGW-w64. The 32-bit tools build the Palm conduit host and support older installers. Use checkout and build paths without spaces for the helper build.

```sh
tools/fetch-frond.sh
cmake -S . -B build
cmake --build build
```

Pass a local Frond checkout to `tools/fetch-frond.sh` to use its copy of the pinned revision. To update the sync engine and profile window, change `frond-revision`, fetch again and rebuild. CMake patches copies in the build folder.

On Linux, desktop PIM needs `pkg-config` and the libical development package. Evolution sync also needs the development packages for libebook, libecal and libedataserver.

On Linux, the OneNote helpers need Python 3, `i686-w64-mingw32-g++`, `clang-19`, `llvm-dlltool-19` and `lld-link-19`. Run `cmake --build build --target frondly-onenote-helpers` to build just the helpers. Set `-DFRONDLY_ONENOTE=OFF` to leave them out.

The GPLv3 helper sources are in `tools/onenote`. The desktop helper uses the [OneNote Automation interface](https://learn.microsoft.com/en-us/office/client-developer/onenote/application-interface-onenote). The mobile helper uses Windows CE sync calls and the packet layout tested in Frond with OneNote Mobile 2010. It builds with the ARM assembly converter from Frond’s Windows CE autorun tool. Install Office and Office Mobile separately.

Frondly uses Frond’s GPLv3 sync engine and desktop code. See [LICENSE](LICENSE) and [Frond](https://github.com/roge-rm/frond).
