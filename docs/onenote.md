# Sync OneNote

[Back to the README](../README.md)

[Set up OneNote](#set-up-onenote) · [Use a connected handheld](#use-a-connected-handheld) · [Use a Frond emulator](#use-a-frond-emulator) · [Edit and sync again](#edit-and-sync-again) · [What syncs](#what-syncs) · [Fix OneNote in Wine](#fix-onenote-in-wine)

On Linux, Frondly syncs plain-text notes from OneNote Mobile to a section in OneNote 2007 or 2010 running in Wine. The handheld can be a real one or a [Frond](https://github.com/roge-rm/frond) emulator.

| Sync with | You need | Tested with |
|---|---|---|
| **Connected handheld** | OneNote Mobile 2007 or 2010 | One HP iPAQ rx5915 with OneNote Mobile 2007 |
| **Frond emulator** | OneNote Mobile 2007 or 2010 and a Frond build with private RAPI sockets | OneNote Mobile 2010 |

In the iPAQ tests, OneNote 2007 or 2010 ran in Wine on a second computer. Both on one computer has only been tried with the emulator.

## Set up OneNote

You need your own copies of Office Mobile and Office 2007 or 2010. Install `wine` and then OneNote in a Wine prefix, which is the folder Wine keeps its Windows files in. The default is `~/.wine`.

Open OneNote and make a local notebook with a section for your notes. If it doesn't start, see [the fixes below](#fix-onenote-in-wine).

## Use a connected handheld

1. Open **OneNote** in **Sync sources**. Set **Sync with** to **Connected handheld** and select the **Wine prefix** with OneNote.
2. Open a local notebook in OneNote. In Frondly, click **Load sections** and choose a section.
3. Connect the handheld in **Devices**. The connection stays open after its sync.
4. Go back to **OneNote** and click **Sync notes**.

<img src="img/onenote.png" alt="The OneNote page set to the connected handheld, with a notebook section chosen" width="640">

Click **Disconnect** in **Devices** when you're done. If a OneNote sync is running, Frondly finishes the current note first. Click it again to disconnect right away.

## Use a Frond emulator

1. Start Frond with ActiveSync and `--rapi-listen unix:/path/to/private/frond-rapi.sock`. The socket has to be in a folder only you can use.
2. Open ActiveSync in Windows Mobile and let it connect.
3. Open **OneNote** in **Sync sources**. Set **Sync with** to **Frond emulator**, enter the socket's path and select the **Wine prefix** with OneNote.
4. Open a local notebook in OneNote. In Frondly, click **Load sections**, choose a section and click **Sync notes**.

## Edit and sync again

Finish editing on both sides, then click **Sync notes** again. A section stays paired with the first handheld it syncs with.

OneNote can refuse a change if the page was edited in the meantime. Some Wine setups leave out the page's time, so Frondly checks the page itself before writing. An edit made after that check can still be overwritten.

- If both sides changed, Frondly keeps both versions. Open **View conflicts…** to see them, make both the same and sync again.
- If a sync stopped while making a page, the note can show up under **Interrupted notes…**. Check OneNote for an empty page, then choose **Try again** or **Leave out**.

## What syncs

Notes start on the handheld. Frondly makes a page for each one, then syncs edits both ways. A new page made on the computer isn't sent.

Notes can use plain English letters, numbers and symbols, line breaks, the euro sign and Western European characters like é and ñ (printable ASCII and visible Latin-1). It can sync up to 16,384 notes.

These are skipped and left as they are:

- formatted notes and attachments
- other scripts
- title changes
- deletions, so a note deleted on one side stays on the other
- edits on the handheld that take paragraphs out of the desktop page

If Frondly skips an unsupported note or page, choose **Export skipped mobile note…** and pick the number in the sync result. Save it before switching handhelds, changing sections or syncing again. The `.bin` file contains the original data returned by OneNote Mobile. It can't be opened as a desktop notebook. Frondly holds up to 512 skipped notes or 32 MiB in memory for export.

Frondly remembers which page it made for each note, even if you change `--sync-root`. If that record is lost, it skips notes that match an existing page's title or sync marker, so you don't get a second copy.

While it reads or writes a note, Frondly keeps a copy in the handheld's `\Temp` folder and removes it afterwards. If the connection drops, the next sync removes what was left.

## Fix OneNote in Wine

In a 32-bit Wine 10.0 prefix, OneNote 2010 needed both of these and OneNote 2007 only needed the second one. Replace `/path/to/office-prefix` with your own prefix, and open OneNote again with the same one afterwards.

If OneNote 2010 says Desktop Experience is missing, close it and add the InkDisp registry value. It comes from [Wine bug 47135, comment 11](https://bugs.winehq.org/show_bug.cgi?id=47135#c11).

```sh
WINEPREFIX="/path/to/office-prefix" wine reg add \
  'HKLM\Software\Classes\CLSID\{937C1A34-151D-4610-9CA6-A8CC9BDB5D83}\TypeLib' \
  /ve /t REG_SZ /d '{7D868ACD-1A5D-4a47-A247-F39741353012}' /reg:32
```

If OneNote crashes as it opens, set it to use Office's RichEdit library.

```sh
WINEPREFIX="/path/to/office-prefix" wine reg add \
  'HKCU\Software\Wine\AppDefaults\ONENOTE.EXE\DllOverrides' \
  /v riched20 /t REG_SZ /d native,builtin /f
```
