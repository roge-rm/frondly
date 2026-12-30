# Connect your handheld

[Back to the README](../README.md)

[Read-only backup](#make-a-read-only-backup) · [Back up before syncing](#back-up-before-syncing) · [Palm with a USB cable](#palm-with-a-usb-cable) · [Palm with a serial cradle](#palm-with-a-serial-cradle) · [Palm over a network](#palm-over-a-network) · [Infrared via Pollen](#infrared-via-pollen) · [Windows Mobile](#windows-mobile) · [Pocket PC 2003](#pocket-pc-2003) · [Allow port 990 on Linux](#allow-port-990-on-linux) · [When Frondly asks something](#when-frondly-asks-something) · [Move your profiles](#move-your-profiles)

Add the handheld with **Add device…** on the **Devices** page. Choose the handheld family, connection and profile, then check the details. Tick **Connect read-only after saving** to try the connection. To change it later, open **Device settings**, **Edit device…**.

Use Ctrl+1 through Ctrl+5 to switch pages. **Settings** lists the shortcuts, opens the sync folder and lets you choose **Follow system**, **Light** or **Dark**.

For tested models and connection limits, see [Handheld compatibility](handhelds.md). For private records, overnight events and device limits, see [Record details](record-details.md).

## Make a read-only backup

1. Add the handheld. Under **Sync profile**, choose **Read-only, choose later**. You can also use a device you've already added.
2. Choose **Connect read-only…**. On a Palm, start HotSync. On a Pocket PC or Windows Mobile handheld, unlock it if asked.
3. Check the list. Choose **Back up now…** and select a private folder outside your sync profiles. The copy can include private records.
4. Open the new **Frondly-** folder. **Inventory.txt** lists the original names, saved files and anything Frondly couldn't read. If the connection broke, you can still open the finished files. Try again for a fresh copy.

On a Palm, Frondly saves internal databases as PDB and PRC files. It skips databases that ask to be left out. HotSync may say the operation was interrupted or cancelled because Frondly ends the connection without marking the changes as synced.

On Pocket PC and Windows Mobile, Frondly copies documents and accessible files under Application Data. It keeps the original PWI notes and saves readable text for supported notes. Free space is unknown. On Windows Mobile, Frondly also tries to save the raw Outlook file `pim.vol` if the device allows it. A file copied while Outlook is running may be inconsistent. Read-only backup never starts Outlook sync. Expansion cards are outside this backup.

To sync later, use **Device settings**, **Edit device…** to choose a profile, then connect normally. The backup stays separate. Queued installs and changes still apply on a normal sync.

## Palm with a USB cable

This only works on Linux. I've tested it with a Palm TX, and read-only backups with a Zire 72 and Sony CLIÉ TG50.

1. Set **Connection** to **USB cable**. You don't have to pick a port.
2. Click **Listen for HotSync**.
3. Plug in the Palm and start HotSync on it, or press the button on its USB cradle.

Frondly keeps waiting for the next HotSync until you click **Disconnect**. If you use more than one Palm, start HotSync on one, click **Refresh ports** in **Device settings**, **Edit device…** and save its **USB port**. Use the same socket next time. With **Any**, Frondly waits until only one Palm is connected.

### Allow the port on Linux

If Frondly says it isn't allowed to use a USB or serial port, run the command it shows, then log out and back in. The group is `dialout` on Debian and Fedora.

```sh
sudo usermod -aG dialout $USER
```

If you've done that already, Frondly only asks you to log out and back in.

## Palm with a serial cradle

1. Set **Connection** to **Serial cradle or Bluetooth**.
2. Pick the **Serial port**. Click **Refresh ports** if you plugged the adapter in after opening the window.
3. Click **Listen for HotSync** and press the button on the cradle.

For Bluetooth, pair the Palm first and set up a serial port on the computer. Choose that port, for example `rfcomm0` on Linux. If the link drops, reconnect the port and click **Listen for HotSync** again. Check the saved port if its number changed.

Frondly syncs at up to 115200 if the Palm and the port can do it. This has only been tried with a simulated Palm.

## Palm over a network

1. Set **Connection** to **Network HotSync**.
2. Enter the **Computer IPv4 address** and the **Handheld IPv4 address**. The computer's address is the one on the same network as the Palm.
3. On the Palm, set the primary PC address in its HotSync settings to the computer's address.
4. Click **Listen for HotSync** and start HotSync on the Palm.

On my TX, Wi-Fi froze during a backup. If that happens, click **Disconnect** and try [the USB cable](#palm-with-a-usb-cable).

Frondly only accepts connections from the handheld address you enter. Use a network you control. If the computer has a firewall, let in UDP port 14237 and TCP port 14238.

## Infrared via Pollen

This needs Pollen firmware with the IR host interface. The drive and the settings page alone can't do this. Pollen connects to the computer by USB or Wi-Fi. The handheld uses infrared either way.

1. Choose **Add device…**, the type of handheld and **Infrared via Pollen**. Start with **Read-only, choose later**.
2. Choose how the computer connects to Pollen.
   - **USB**. Set Pollen to Computer mode. Choose the **Pollen IR** serial port. If your computer only shows USB identifiers, look for `303a:4003`. Leave the console and flashing port alone.
   - **Network**. Turn on the Wi-Fi IR service on Pollen. Enter its host name or address and the SHA-256 certificate fingerprint shown on its screen. Frondly connects over TLS on TCP 14239. At each connection enter the IR key shown on Pollen. Frondly saves the fingerprint and asks for the key each time.
3. Save the device and start a [read-only backup](#make-a-read-only-backup). Wait for Frondly to say it has Pollen, then line up the two IR windows.
4. On a Palm choose **Local** in HotSync and select the IR connection to a PC or handheld. On a Pocket PC or Windows Mobile handheld start the infrared connection in ActiveSync, if available.
5. Keep the IR windows aligned until the copy finishes. If you lose the link, reconnect and start again. Check the copy before choosing a sync profile. For normal sync use **Listen for HotSync** or **Connect**.

After a read-only backup, the Palm may say the operation was interrupted. Check Frondly’s result. If it says the connection was lost, check whether the backup finished before trying again.

Read-only backups worked with a Palm IIIxe over USB and Wi-Fi and a Sony CLIÉ SL10 over USB. A Palm TX over USB took about 97 minutes for 25 MB. It saved 291 databases and skipped four, including two Wi-Fi libraries with resources too large to transfer.

We also tried a memo on the IIIxe over USB and Wi-Fi and a contact on the iPAQ h4350 over USB. Both handhelds sent edits back. These tests used individual records. We checked automatic merging with simulated handhelds.

Only one program can use Pollen's IR port at a time. Finish any beam, dial-up call or Frond session before connecting. Disconnect in Frondly before using Pollen from Frond. A Palm sync claim leaves the Windows dial-up service alone.

Palm IR needs Qt Serial Port for USB. Infrared ActiveSync currently needs Linux with libslirp. An iPAQ h4350 running Pocket PC 2003 saved 38 files over USB. Frondly marked the backup partial because it couldn’t list `\Application Data`. The Windows Mobile check only confirmed that an incompatible Pocket PC connection was turned away.

### Trying a Palm with older Pollen firmware

If the Palm can already dial out through Pollen over IR, try [Network HotSync](#palm-over-a-network) through that connection. Set the handheld address in Frondly to Pollen's Wi-Fi address. Pollen translates the Palm's address on its way to the computer. Use the computer's LAN address as the primary PC. This uses ordinary Network HotSync and has yet to be checked on a real Palm through Pollen.

## Windows Mobile

If the handheld has a password, it depends on the version:

- Windows Mobile 5: Frondly asks for it each time you connect. It isn't saved.
- Windows Mobile 6: unlock the handheld itself when Frondly tells you to.

### With a USB cable

This only works on Linux, with Windows Mobile 5 and 6. I've tested it with an iPAQ rx5915. Automatic selection uses USB ID `03f0:1016`. For other serial cradles, [choose the port](handhelds.md#other-windows-usb-cradles). If the computer sees the handheld as a network connection (RNDIS), connect [over a network](#over-a-network) instead.

1. Set **Handheld** to **Windows Mobile** and **Connection** to **USB cable**.
2. Plug it in and click **Connect**.
3. Answer the partnership question. **Yes** sets one up and syncs Pocket Outlook. **Connect as guest** only does files and apps.

If Frondly isn't allowed to use the port, see [Allow the port on Linux](#allow-the-port-on-linux). For a build from source, copy `packaging/70-frondly.rules` to `/etc/udev/rules.d/` first.

### Over a network

The handheld needs an IPv4 connection to the computer, like PPP, or USB when the computer sees it as a network connection.

1. Set **Handheld** to **Windows Mobile** and **Connection** to **ActiveSync over IP (PPP, RNDIS or network)**. Enter the **Computer IPv4 address** and the **Handheld IPv4 address** on that connection.
2. Click **Connect**. Frondly wakes the handheld, so you don't have to start anything there.
3. Answer the partnership question, same as with a USB cable.

If it hasn't answered after about 10 seconds, Frondly shows the address it's trying. Check that the handheld is on and the address is right.

| Port | Used for |
|---|---|
| UDP 5679 on the handheld | Waking it up |
| TCP 990 on the computer | ActiveSync |
| TCP 26675 on the computer | Pocket Outlook |

## Pocket PC 2003

This needs Linux and a USB cable. I’ve tested it on an HP iPAQ h4350. For other models, [choose the port](handhelds.md#other-windows-usb-cradles). Contacts, calendar, tasks, memos, files and apps sync. Files need [names Windows Mobile can use](files-and-apps.md#copy-files-to-windows-mobile). Set **Handheld** to **Pocket PC 2003**, plug it in and click **Connect**. For a build from source, copy `packaging/70-frondly.rules` to `/etc/udev/rules.d/` first.

Some things in a record stay on the handheld and don't show in Frondly:

- Attendees and busy status.
- The end of an appointment that ends on a later day.
- A new time for just one day of a repeating appointment. Frondly keeps showing the old time for that day. The sync result counts the days you changed.
- Drawings in a note. You see the typed text here, but if you edit it, the edit doesn't go to the handheld.

Typed notes on the handheld become memos in Frondly, and changes go both ways. The note's folder is the memo's category.

When you add the device, **Send this profile's memos to the handheld** starts memos at **Both ways**. Leave it unchecked for **Handheld to computer**. After saving [sync rules](#sync-rules-and-history), change the direction there.

- A note with a drawing, recording or formatting shows its text here. Editing or deleting it here doesn't change it on the handheld.
- A note with only handwriting, a drawing or a recording stays on the handheld. The sync result counts these, apart from sound files.
- Private memos, ones over about 45 KB and ones with letters outside Latin-1 (€ is fine) stay in Frondly.

If you change the time zone on the handheld, appointment times in Frondly change with it at the next sync.

If the handheld has a password, Frondly asks for it each time you connect. It isn't saved.

## Allow port 990 on Linux

This is only for Windows Mobile with **ActiveSync over IP (PPP, RNDIS or network)**. A USB cable doesn't need it.

With the .deb or .rpm package you don't have to do anything, it lets Frondly use port 990.

With this permission, a Wine that needs `LD_LIBRARY_PATH` doesn't get it from Frondly, and Evolution sync only works if the session bus is in its standard place, `$XDG_RUNTIME_DIR/bus`. If either is a problem, remove the permission with this command and use one of the other ways below for Windows Mobile. Updating the package adds it again.

```sh
sudo setcap -r /usr/bin/frondly
```

Most Linux systems keep ports below 1024 for administrators, so a build from source can't listen on 990 by itself. Frondly then shows the command that allows it for Frondly only, with the path of the program you're running. Start Frondly again after it, and do it again after each build.

```sh
sudo setcap cap_net_bind_service=ep build/frondly
```

On Debian, `setcap` is in the `libcap2-bin` package. If the package warned about port 990 when you installed it, the disk it's on may not support this, so use one of the other ways.

You can let every program use ports from 990 up. This lasts until you restart the computer.

```sh
sudo sysctl net.ipv4.ip_unprivileged_port_start=990
```

Or forward TCP 990 to a higher port on the same network interface with your firewall, and start Frondly with that port.

```sh
frondly --activesync-port 19990
```

## When Frondly asks something

- If another handheld answers, or a Palm that is new or was reset, Frondly asks before syncing it with the saved profile. **Use this handheld** syncs its records with that profile from now on.
- If you close Frondly during a sync, choose **Stop and close** to stop it. Frondly finishes the change it's making first. **Keep open** lets the sync go on.

## Back up before syncing

On **Devices**, choose a handheld with a profile and click **Device settings**, **Automatic backups…**. Choose a private folder outside the profiles. Set how many syncs or days to wait between copies. If you set both, whichever comes first applies. Set the sync count to 1 for every sync.

The first sync makes a backup. A required backup that fails or skips an item stops the sync before writes. Check **Inventory.txt** in the folder ending in `.partial`. After fixing the problem, connect again. Some Palm databases refuse backups. If you turn off both intervals, sync can proceed without a new copy.

Each backup has a UTC date and time. **Inventory.json** lists the source, saved names, sizes, SHA-256 checksums and errors. Keep the whole folder together. Extra files, renamed files and changed contents can prevent verification.

A scheduled Windows Mobile backup includes the computer's contacts, calendar, tasks and memos as JSON. Changes still on the handheld can be lost if you overwrite them. The Outlook store needs a partnership to sync. Neither kind of backup includes the registry, operating system or expansion cards. Application files may need the original programs.

Set how many copies to keep or when old copies should be removed. Check the list and the disk space before clicking **Remove listed copies…**. Nothing is removed automatically. Select **Keep indefinitely** to protect a copy. Frondly keeps the latest complete copy for each handheld identity.

## Browse and recover a dated backup

Choose **Backups & recovery**. Select a dated copy and click **Browse and recover…** or **Recover files…** for a folder copy. If the copy is missing, choose **Open backup…** and select its folder. The list shows the status saved with each copy. Open it to check its contents. Search by name or text. Private records are visible. A finished partial backup lists what was skipped. You can browse it and compare it with another copy.

Choose **Compare date…** to see what would change if the first copy replaced the second. **Target only** means the item is missing from the first copy. **Replace** means the saved contents differ. The comparison uses database names, record IDs and file paths. Different handhelds can use the same IDs for unrelated records.

To check a handheld, select it in **Devices** first. Choose **Compare device…** in the browser and save a new read-only backup when prompted. On Windows Mobile this compares files. It can't read live Outlook records.

### Notes, recordings and expenses

When a Pocket PC sends a complete note with ink, formatting or sound during memo sync, Frondly keeps a copy in `Note originals` in the profile. Choose **Personal data**, **Profile tools**, **Open Pocket PC note…** to view it. Previewing a sync doesn't save a copy. Profile exports include the originals, so keep them private.

Choose a file or database from the first backup and click **View…**. Save exports outside the backup under a new name. The viewer leaves the original alone.

- For a Pocket PC or Windows Mobile handheld, look for `.pwi` and `.wav` files. Select a drawing or recording by paragraph. Use the zoom menu or **Export PNG…** for drawings. **Export original…** saves the whole file, including parts the viewer can't show. The preview shows text and drawings separately and leaves out formatting. A drawing with an unsupported pen movement can appear incomplete.
- **Export to folder…** saves the original and available previews together in a new folder outside the backup. Look for `Text.txt` and numbered PNG and WAV files. Keep the original for formatting and any parts the viewer skips.
- For Palm Note Pad, open `npadDB` and choose a note by number. For Voice Memo, select the recording's database. Frondly can play and export some 8 kHz mono recordings as WAV files.
- For Palm Expense, open `ExpenseDB` and choose **Export CSV…**. Type, payment and currency use the handheld's numeric codes. The CSV prefixes values starting with a spreadsheet formula character with an apostrophe. Private Palm expenses and drawings are skipped.

Playback needs a build with Qt Multimedia and a compatible audio output. The viewer reads notes up to 16 MiB. Use the original backup for larger files. Windows Mobile files outside Frond Sync are available in the backup by folder and name. Moving a file can make it appear as a removal and an addition when comparing dates.

### Records and files

1. Open a complete backup. Select the records or files you want. Use Ctrl or Shift to select several.
2. Choose **Recover to new profile…** and give it a new name. Frondly checks the recovered items and saves a copy of the whole backup in `Offline/Original`. Allow enough space for both.
3. Check the records and the `Files` folder. Choose **Review imported profile…** to enable sync. Add the handheld to the new profile and reconnect any services separately.
4. Make a backup of the destination handheld before syncing. Choose **Synchronize**. Check for duplicates if the handheld already has data. Changed records and fields that only one handheld understands may need editing.

You can move Palm contacts, appointments, tasks and memos to another kind of handheld this way. Windows Mobile records come from the desktop copy made before a scheduled sync. Files under `\My Documents` keep their folder names. Use the original backup for application settings, raw Outlook data and items marked **Original only**.

### Palm databases and applications

Select the Palm in **Devices**, open a complete backup and select one database or application. Choose **Restore to Palm…**. Save a new backup of the target, then check the connected user and product before confirming. If the target backup skips anything, the restore stops.

The Palm product and ROM version must match. Older backups without a product ID can still supply personal records. Only simple data databases and standalone 68K applications are candidates. Restore any required data first. Check libraries, licences and preferences separately. The existing **Backups** page still offers whole database restore.

Frondly adds a missing database and reads it back. It leaves different databases alone. If the cable comes out, reconnect the same Palm, select the same item and use the same parent folder for the target backup. Keep the `.restore.json` journal beside it. Check the Palm itself, since two reset handhelds of the same model can look alike.

## Upgrade an older profile

Earlier versions of Frondly and Frond can’t open an upgraded profile. To keep a complete backup, cancel the upgrade, close both programs and copy the sync folder shown in **Show Details** to a private location.

Choose **Allow upgrades** to continue. As each older profile opens, Frondly saves its previous database as `profile-v3.db` in the profile folder, adding a number if needed. That copy excludes files outside the database and any changes made after the upgrade.

## Move your profiles

Resolve pending Windows Mobile changes before exporting. The portable copy leaves out the partnership that identifies those changes.

1. In **Personal data**, select a profile. Choose **Profile tools**, **Export profile…**. Choose whether to include Palm backups and tick any dated copies to take with you.
2. Copy the entire new folder to the other computer. Keep it private. The export leaves out service sign-ins. Personal records, apps and files can contain private data.
3. Choose **Profile tools**, **Import profile…** and open the folder containing `Portable.json`. Choose a new name. Frondly checks the files before adding the profile.
4. Review the records and queued apps. Under **Review imported profile…**, **Open profile folder** shows the saved device settings in `Devices.json`, sync files in `Files` and any dated copies in `Offline`.
5. Enable sync when you're ready. Add the handheld and reconnect your services. The new profile has its own PC ID. The old device settings and mappings stay offline. The first sync can compare all the records again and may produce duplicates.

Use `--sync-root` to keep profiles and saved handhelds in another folder.

```sh
frondly --sync-root /path/to/folder
```

On Windows, try a folder with only plain ASCII letters in its path if the default one fails to open.

## Sync rules and history

Select a handheld in **Devices** and click **Sync rules and history…** while disconnected. Choose a direction for contacts, calendar, tasks and memos. On Windows Mobile and Pocket PC you can also set one for the **Frond Sync** folder. For [paired folders](files-and-apps.md#sync-folders), click **Rules…** in the storage window.

- **Both ways** copies changes from either side.
- **Handheld to computer** and **Computer to handheld** copy changes in one direction. If the other copy changed too, both stay where they are.
- **Off** skips that part of the sync. Backups and app installs still run. Backups can include data you've turned off.
- Clear **Sync deletions** to leave the other copy in place. For a typed note in Frond Sync, both the file and memo rules must allow the change.

Frondly uses the old Skip setting for **Off**. A queued one-time replacement doesn't run during an ordinary sync. Use the recovery tools for a replacement.

### Preview changes

Tick **Preview** to check each change as it comes in. Turning a category back on selects this too. The computer and handheld columns show what each has now. **Apply** copies in the direction shown. **Leave for now** leaves this change out. Earlier changes still stand.

On Windows Mobile 5 and 6, Frondly saves deferred contacts, appointments and tasks in the profile. Sync again with the direction you want. A deletion saved from an earlier sync always needs your approval. To review a change to a private profile record, use **Sync private records…**.

Older versions of Frondly didn’t save the contents of deferred Windows Mobile changes. After upgrading, check both copies before you choose which one to keep.

If both copies changed, choose which one to use, leave them for now or keep both when offered. Private values stay hidden. A file preview shows the name and sizes. If something changes during a preview, sync again. Windows Mobile sends a snapshot of an edit. An edit made on the handheld after that request can only show up on a later request.

Frondly asks before removing all linked items, 20 or more, or at least three that make up a quarter or more. Windows Mobile sends contacts, appointments and tasks in batches, so you get a question for each batch of deletions. Paired folders always have a preview.

### Undo a change

The last 20 completed syncs appear under **History** for this device and profile. Filter by date, record type or action. To undo a change, open **Recovery**, select a computer record and click **Undo selected change on computer**. This can go back to the handheld on the next sync. **Changed since** includes records you've already undone.

Private changes, file transfers, handheld writes and installs have no undo here. Use the recovery copies for files. Check **Apps** for installs and **Sync log** for interrupted runs.

## Sync everything

1. In **Devices**, choose the handheld. Check that the profile beside its name is the one you use in **Accounts & sync**.
2. For a look at each change, tick **Preview changes before syncing everything**.
3. Click **Sync everything**. For a Palm, wait for Frondly to ask you to press HotSync.

Frondly reads the selected desktop sources for contacts, calendar, tasks and memos. It brings changes into the profile, syncs the handheld, then sends handheld edits back to the desktop sources. With no desktop sources selected, it works locally.

If a backup is due, Frondly saves the computer records before the first desktop change. The usual handheld backup still runs when you connect. Check **Browse dated backups** for both copies.

If you changed the same record in three places, choose between Frondly and the desktop first. Then compare that choice with the handheld. You can cancel a preview. Changes already made stay saved. Check any deletions and queued apps before you approve them. If delivery was interrupted, check the handheld before sending an app again.

The usual Frond Sync files and app queue go with the handheld sync. Windows Mobile takes one CAB per connection. Use **Files** for separate folder pairs and **OneNote** for notebooks.

Tick **Sync everything when I connect** to use the same steps from **Connect** or **Listen for HotSync**. Leave it off for a handheld-only sync. The setting applies to this device and profile.

### If a sync stops

Click **Retry unfinished sync**. If the handheld finished, Frondly can retry the remaining desktop sources after you unplug it, even after you close and reopen Frondly. If the handheld still needs a sync, Frondly checks the desktop again first. If you changed the source or edited the profile since the handheld finished, check the selected sources and start a new sync.

**Sync pending** beside another handheld means the shared profile changed during the run. Connect that handheld to bring it up to date. Its own sync rules still apply.

## Psion EPOC

Connect the serial cable and turn on **Remote link** on the Psion. In **Devices**, choose **Psion EPOC files…**, select the serial port and the same baud rate as the Psion, then click **Connect read-only**. This needs Qt Serial Port.

Open a drive and select a file to **Download…**, or choose **Back up drive…** to save the whole drive. Frondly leaves programs running on the Psion. If the backup lists files it skipped, close the programs using them and try again.

This is for EPOC machines such as the Revo and Series 5mx. The Series 3 and Siena use a different protocol.
