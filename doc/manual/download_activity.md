# Per-torrent activity

These read-only commands take a torrent target and return a 64-bit integer.

| Command | Result |
| --- | --- |
| `d.time.downloading` | Cumulative seconds active with at least one incomplete piece. This includes torrents that have finished all selected files but still have missing pieces. |
| `d.time.seeding` | Cumulative seconds active with every piece complete, including time spent waiting for peers. |
| `d.time.active` | Sum of downloading and seeding seconds. |
| `d.timestamp.last_active` | Unix timestamp in seconds of the most recent tick that observed a nonzero upload or download rate. Returns zero when there is no recorded activity. |

Duration counters are updated on libtorrent’s regular 30-second tick. Each tick credits the torrent state sampled at that moment, so short runs or transitions between ticks may be missed. Paused, hash-checking, or stopped torrents receive no credit at the tick, and missed ticks during downtime or hibernation are not replayed. Last Active continues to show the previous activity timestamp when a torrent is idle or stopped.

The session saves these values in whole seconds. On restart, rTorrent restores the last saved values and resumes counting when the torrent becomes active. Older sessions begin with zero for any missing values.
