# Sample sync profile

Build test-connection with FRONDLY_TEST_CONNECTION enabled. Run `test-connection --sample` from the build directory. The same cases run as part of device-connection. Run them separately from app-window as they share the HotSync port. Use Linux with Pocket PC support for all four cases. Look for the Pocket PC sample result before counting it.

[SyncSample.h](SyncSample.h) creates a fresh copy in each temporary profile. Use `syncSample::seed(store, folder)` once on an empty, open profile and `syncSample::intact(store, folder)` after each sync. Both return true on success.

| Item | Expected result |
|---|---|
| Two contacts named René Côté | Garage in Business and School in Personal, one of each |
| Café | Tuesdays from 12 January through 16 February 2027, 14:00 to 14:30, except 26 January, reminder 15 minutes before |
| Buy milk | Private task due 15 January 2027 |
| Résumé | One typed memo with both accents |
| Sample/Notes/mixed.svg | Milk and a drawn tick, kept byte for byte as a visual reference |
| Sample/Card/lab.txt | Lab file 1 followed by a newline, kept byte for byte |
| Lab.cab | Dummy CAB header queued for a different handheld. It must stay pending. Never install it. |

## What each case checks

- Palm sample formats checks fields after encoding and decoding the five records in classic and Garnet formats. Category and privacy are outside the encoded record body.
- Palm sample drops the network link at the first DLP request, then completes two HotSyncs. The simulated Palm has no PIM databases. The records must stay in the profile through all three connections.
- Mobile sample drops the link at the first RAPI call, then runs two guest file exchanges with an empty folder. Each connection uses a fresh simulated endpoint. Check the profile and that no installer starts. This leaves partnered AirSync and persistent handheld files untested.
- Pocket PC sample uses one simulated handheld with a partnership, private sync and sending memos enabled. Decode its five records after the first sync. On the second expect zero transfers, no record writes or deletes and identical device IDs and bytes. Check the local fields after both.

The drawing and card stand in for source material outside the sync folder. These cases don't exercise native ink, card access, a real installer or restore. For a physical comparison, use disposable data, draw the tick in Notes beside Milk and put lab.txt on a test card. Record separately what stayed on the handheld and what reached the computer.

## Reproducing an interruption

PalmSimulator logs DLP numbers in calls. Set disconnect to close the transport and cutOnCall to a one-based request number. NetworkPalm supplies the callback. MobileSimulator logs RAPI numbers in operations and uses the same numbering for cutOnCall. Both log the request before dropping it.

PocketPcSimulator::operations() returns a copy under the worker lock. Entries have a RAPI call number, replication command number or record type for a write. Use cutAfter for file bytes, cutOnDelete for a record deletion or unplug() to drop the port. Logs cover the simulator lifetime. Compare the tail since the previous sync.
