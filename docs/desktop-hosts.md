# Windows, Mac and Microsoft 365

[Back to the README](../README.md)

[Desktop sync](desktop-sync.md) · [Handheld connections](connect.md)

These are test builds. Start with an empty profile and a test folder. Finish editing in the desktop app before syncing. Neither desktop API locks an item between Frondly checking its revision and saving it.

## Windows

Unzip the whole folder to a new location and run `Frondly\bin\frondly.exe`. Keep the DLLs, plugins and installer helpers beside it. The test package is unsigned. It includes both 32-bit and 64-bit installer helpers. It has no OneNote automation or audio playback.

On the Dozer Windows 10 LTSC 2021 test VM the unpacked app opened in a Remote Desktop session, created a new profile and closed normally. The package checks passed for a profile path containing spaces, accents and Japanese text, export and import, a second lock attempt, TCP and UDP on the same PC and missing classic Outlook. The package also passed the Network HotSync and ActiveSync handshakes and sample record transfers with simulated handhelds on loopback. There were no serial ports. No handheld driver is included. For a serial cradle the driver must give Windows a COM port. Check Device Manager before choosing a port. Automatic Palm USB and the Pocket PC USB cable option need Linux. A network connection needs a route from the handheld and permission through the firewall. A test on the same PC cannot verify either one.

For classic Outlook open your test profile in Outlook first. In Frondly open **Personal data**, choose **Organiser accounts** under **Accounts & sync**, then choose a record type and **Classic Outlook**. Load the folders and select one. Choose **Save source**, then preview the changes. Repeat for each type. Without classic Outlook you can still use **Frondly local profile**. New Outlook has no connection through this provider.

The Outlook code uses the current profile's automation interface. Contacts use names, company, job title, one work, home and mobile number and the first SMTP email address. Appointments use local dates and times, title, place and notes. Tasks use title, due date, completion and notes. Sticky notes use the body. Edit existing appointment and task bodies in Outlook to keep formatting. Meetings, repeating items, assigned tasks, private items and notes whose privacy can't be checked are skipped. Changes to unsupported fields may require editing the original. There has been no test with Outlook installed.

## Mac

Open the app from Applications. Choose **Apple Contacts and Calendar** for contacts or calendar, then load the collections. Grant full access when asked. Select one address book or calendar and preview the changes. If you revoke access, enable it again under **System Settings**, **Privacy & Security** and reconnect the saved source.

Choose test collections without private data. Frondly can only filter privacy flags exposed by the source. The Contacts code uses individual address books. It skips contacts with extra phone types or multiple email addresses. Exchange address books are read-only. Calendar covers one year back and two years ahead. It skips meetings, repeating events and multi-day all-day events. Frondly leaves linked records outside this range alone. Serial access needs a driver exposing a serial device. Allow local network access for a network handheld. No Mac build, permissions, packaging or hardware checks have run yet.

For both native providers Frondly can add and update simple items. It leaves deletions for you. If a save is interrupted, check the desktop before sending again. Changing the desktop account, moving an item or recreating a folder can change its ID. Check the preview before linking again.

## Microsoft 365

This source reads contacts and events through Microsoft Graph. It needs no local Outlook installation. It has only been tested with simulated replies.

1. Use a Microsoft Entra public desktop app registration that accepts your account type. Register `http://localhost/oauth2callback` as a mobile and desktop redirect. Leave the port out. See [Microsoft's loopback rules](https://learn.microsoft.com/en-us/entra/identity-platform/reply-url#localhost-exceptions).
2. Allow delegated **User.Read** and **Contacts.Read** or **Calendars.Read**. These work with personal Microsoft accounts and work or school accounts with a mailbox. The organisation can require administrator approval. See the [permissions reference](https://learn.microsoft.com/en-us/graph/permissions-reference). Frondly doesn't need a client secret.
3. Choose **Microsoft 365**, load collections and enter the application ID. Sign in through the browser. Pick the default contacts folder, a top-level contact folder or a calendar. Preview the changes. Tokens stay in memory. After expiry, sign in again.

The [contact](https://learn.microsoft.com/en-us/graph/api/user-list-contacts?view=graph-rest-1.0) and [calendar](https://learn.microsoft.com/en-us/graph/api/calendar-list-events?view=graph-rest-1.0) reads use standard Graph APIs. There is no separate per-call charge listed in [Microsoft's metering overview](https://learn.microsoft.com/en-us/graph/metered-api-overview). Your mailbox or subscription can still cost money.

Contacts need a readable normal [sensitivity value](https://learn.microsoft.com/en-us/office/client-developer/outlook/mapi/pidtagsensitivity-canonical-property). Events include the subject, place and times. Meetings, cancelled events, series and records with missing or private details stay on the server. There is no upload, deletion, task, mail or note sync through Graph.

## Upgrading and removing

Close Frondly and export a portable profile before upgrading. Keep a separate copy of the sync folder. By default it is under the Qt application data folder, usually `%LOCALAPPDATA%\frondly\sync` on Windows or `~/Library/Application Support/frondly/sync` on a Mac. With `--sync-root`, use the folder you supplied. Upgrade by replacing the application folder or bundle. Remove it the same way. Keep profiles and backups until you have checked the replacement. On another computer import a portable profile, check the handheld and reconnect desktop sources before resuming.

## Building a test package

Use the revision in `frond-revision`, CMake, Git and Qt 6.5 or newer. Fetch Frond using `tools/fetch-frond.sh` or pass `-DFROND_SOURCE_DIR=...`. Use new package output folders. On Dan's machine run the build and test commands through `heavy build`.

The Linux cross-build uses Ninja, MinGW-w64 POSIX, GNU make, both MinGW architectures for the helpers, 7-Zip and matching Linux and Windows Qt 6.8.2. Set QTWIN to the unpacked Windows MinGW Qt Base and Serial Port directory and B to a scratch build directory.

```sh
cmake -S . -B "$B" -G Ninja -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc-posix \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++-posix \
  -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
  -DQT_HOST_PATH=/usr -DQT_HOST_PATH_CMAKE_DIR=/usr/lib/x86_64-linux-gnu/cmake \
  -DCMAKE_PREFIX_PATH="$QTWIN" -DCMAKE_FIND_ROOT_PATH="$QTWIN" \
  -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
  -DCMAKE_BUILD_TYPE=Release -DFRONDLY_TEST_HOST=ON -DFRONDLY_TEST_CONNECTION=ON
cmake --build "$B" --target frondly test-host test-migration test-connection
bash packaging/windows/package.sh "$B" "$QTWIN" "$B/test-package"
```

On a Windows test PC run these from the extracted bin folder. The connection check needs TCP 14238 and 19990, and UDP 14237 and 5679 free. Use the extra `--without-outlook` option on test-host only on a PC without classic Outlook.

```powershell
.\test-host.exe
.\test-migration.exe
.\test-connection.exe --sample
```

On a Mac use Xcode with the macOS 14 SDK or later, Qt Widgets, Network, XML and Serial Port, plus macdeployqt on PATH. The optional Windows installer helpers need both MinGW toolchains and GNU make. Without them the app can still queue files.

```sh
cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release -DFRONDLY_TEST_HOST=ON
cmake --build "$B" --target frondly test-host test-migration
ctest --test-dir "$B" -R '^test-(host|migration)$' --output-on-failure
bash packaging/macos/package.sh "$B" "$B/test-package"
```

The Mac script signs locally for testing. Before distribution check the bundled licences, sign Windows executables with Authenticode and sign Mac nested code and the app with Developer ID, enable the hardened runtime, notarize and staple the app. Check the final downloads on clean hosts.
