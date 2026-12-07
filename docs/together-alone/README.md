# Together Alone: footage reorganisation brief

This folder is the handoff from the cloud session that analysed the library
(the LAM catalog of every drive, 30 Nov 2025) to a session running on the Mac
with the drives plugged in. Read it before touching any drive.

## Files

- `RENAME-MAP.md`: the agreed DAY / REEL numbering, one line per reel, with
  the drive, source folder and card it comes from. Human-readable.
- `rename-map.json`: the same map as data. Each entry: `day`, `date`
  (ISO), `reel`, `drive`, `folder`, `unit` (card / RDM / reel folder),
  `clips`, `gb`, `first`, `last` (Toronto clock times of the first and last
  take), `split` (true when a mag kept rolling past 06:30 into the next day
  and is kept whole under the day it started).

Target layout, one folder per shoot day:

    DAY nn - dd-mm-yyyy / FOOTAGE / REEL nnn / <clips exactly as they are>

Clip files are never renamed, only the folders above them. Days and reels
are numbered in order of first take with no gaps.

## Decisions already made with Will

- A shoot day is a calendar date in Toronto time; takes before 06:30 belong
  to the previous day's shoot.
- One reel per camera card per shoot day. A mag that kept rolling into the
  next day stays whole under the day it started (marked in the map).
- The 12 Sept 2023 B-cam takes (PUP_LUV23S card 61) ARE part of the film.
- The five takes shot 00:21 to 00:43 on 27 Sept 2023 inside
  `BU_8TB/oct 27-30/day 1/A002_0927CA.RDM` (A002_A001 to A002_A005,
  112.6 GB) are NOT this film. Move them to a folder of their own
  (for example `NOT TOGETHER ALONE/A002_0927CA sept 27`). Never delete.
- Byte-identical duplicates listed at the top of `RENAME-MAP.md` are left
  out of the map; they are not copied into the new layout but are not
  deleted until Will says so.
- Reshoot MOV / MXF files sitting next to CRM clips are proxies, not
  separate days; they travel with their reel.

## Still open (ask Will before acting)

1. The 9 June 2023 night cards 35 to 39 (00:08 to 04:12 on 10 June): the
   map puts them under DAY 07 as the tail of the 9 June shoot. Will may
   prefer them as their own day.
2. Card 61 (PUP_LUV23S) runs from 12 Sept 18:38 to 13 Sept 01:06 and the
   map keeps it whole under DAY 14; confirm, or split so any 22 Sept takes
   sit under DAY 15.

## Order of work when the new 8 TB drive is in

1. Copy first, rename later. Build the new layout on the new drive by
   copying, reel by reel, from the source folders named in the map. Use
   `rsync -a --progress` or LAM's own copy with verify. Nothing on a source
   drive moves until its copy is verified.
2. Verify every copied reel: file count, total bytes, and a checksum pass
   (LAM's verify, or `shasum -a 256` on both sides). Record the result.
3. Every reel must then exist on two drives. Only after that may the old
   scattered copies on BU_10TB and friends be tidied, and only with Will's
   go-ahead per drive. Never delete a source before its copy is verified.
4. Then move the five foreign takes out of A002_0927CA.RDM.
5. Days 10 to 13 (12 to 15 June 2023) live only on PUPPYLUV10B today;
   they are the first thing to mirror.

Will approves each destructive step. When in doubt, copy, do not move.
