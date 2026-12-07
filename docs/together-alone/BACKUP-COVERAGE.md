# Together Alone: backup coverage (from the LAM catalog, 30 Nov 2025)

For each reel in the rename map: which other drives hold every clip file of the reel (same name and size),
and where only part of it exists elsewhere. 'also on: -' means the reel exists on ONE drive only.

**Reels with no second full copy: 50 of 101, about 16.4 TB.** By source drive:

- **PUPPYLUV10B**: 23 reels, 5.32 TB: DAY 08/REEL 040, DAY 09/REEL 046, DAY 09/REEL 047, DAY 09/REEL 048, DAY 09/REEL 049, DAY 09/REEL 050, DAY 10/REEL 051, DAY 10/REEL 052, DAY 10/REEL 053, DAY 10/REEL 054, DAY 10/REEL 055, DAY 11/REEL 056, DAY 11/REEL 057, DAY 11/REEL 058, DAY 12/REEL 059, DAY 12/REEL 060, DAY 12/REEL 061, DAY 12/REEL 062, DAY 12/REEL 063, DAY 12/REEL 064, DAY 12/REEL 065, DAY 13/REEL 066, DAY 30/REEL 101
- **PUPLUVDECEMBER**: 9 reels, 3.55 TB: DAY 23/REEL 088, DAY 23/REEL 089, DAY 23/REEL 090, DAY 24/REEL 091, DAY 24/REEL 092, DAY 24/REEL 093, DAY 25/REEL 094, DAY 25/REEL 095, DAY 26/REEL 096
- **BU_8TB**: 8 reels, 3.26 TB: DAY 19/REEL 080, DAY 19/REEL 081, DAY 19/REEL 082, DAY 20/REEL 083, DAY 20/REEL 084, DAY 21/REEL 085, DAY 22/REEL 086, DAY 22/REEL 087
- **JJ 5TB sept 2025**: 4 reels, 1.92 TB: DAY 27/REEL 097, DAY 28/REEL 098, DAY 28/REEL 099, DAY 29/REEL 100
- **PUP_LUV23S**: 3 reels, 1.47 TB: DAY 17/REEL 074, DAY 17/REEL 075, DAY 17/REEL 076
- **PUP_LUV23SB**: 3 reels, 0.88 TB: DAY 15/REEL 068, DAY 17/REEL 077, DAY 18/REEL 078

Notes:
- Everything on PUPPYLOVE_8 (Days 1 to 7) is fully mirrored on `2023 offset`.
- Days 7 (night) and 8 on PUPPYLUV10B are fully on BU_10TB. Days 9 to 13 are only PARTLY on BU_10TB (roughly a third of each card).
- PUP_LUV23S cards 61 to 66 are fully on PUP_LUV23SB. Cards 67 to 69 and SB's own 70, 71, Z have no second copy.
- The whole Oct 2023 block on BU_8TB and the whole Dec 2023 block on PUPLUVDECEMBER have no second copy at all.
- The Sept 2025 reshoot (JJ 5TB) and REEL_007 (May 2026) have half their files on Extreme SSD and BS_8TB_ICE; those are
  one of the two file types per take (check whether CRM or proxy MOV), not a full copy.
- 3TBWD_1 holds scattered clips from June 2023 only; not a usable mirror.

Suggested order for the new 8 TB (it holds about half of what needs a second copy; a second drive follows):
1. PUPPYLUV10B Days 9 to 13 (cards 46 to 68): the only copy of a week of principal photography.
2. BU_8TB Oct 2023 (Days 19 to 22).
3. PUPLUVDECEMBER Dec 2023 (Days 23 to 26).
4. PUP_LUV23S/SB cards 67 to 71 and Z, then JJ 5TB and REEL_007 on the next drive.

## Per-reel table

```
DAY 01 REEL 001  PUPPYLOVE_8      CARD 4              254 files   499.1 GB  also on: 2023 offset
DAY 01 REEL 002  PUPPYLOVE_8      CARD 2               67 files   119.1 GB  also on: 2023 offset
DAY 01 REEL 003  PUPPYLOVE_8      CARD 1               62 files   125.9 GB  also on: 2023 offset  partial: {'3TBWD_1': 26}
DAY 01 REEL 004  PUPPYLOVE_8      CARD 3                4 files    57.7 GB  also on: 2023 offset
DAY 02 REEL 005  PUPPYLOVE_8      CARD 5              229 files   425.5 GB  also on: 2023 offset
DAY 02 REEL 006  PUPPYLOVE_8      CARD 6               65 files   121.4 GB  also on: 2023 offset
DAY 02 REEL 007  PUPPYLOVE_8      CARD 7               17 files    32.0 GB  also on: 2023 offset
DAY 03 REEL 008  PUPPYLOVE_8      CARD 8              201 files   418.9 GB  also on: 2023 offset  partial: {'3TBWD_1': 8}
DAY 03 REEL 009  PUPPYLOVE_8      CARD 9               62 files   107.7 GB  also on: 2023 offset  partial: {'3TBWD_1': 2}
DAY 03 REEL 010  PUPPYLOVE_8      CARD 10             242 files   501.4 GB  also on: 2023 offset
DAY 03 REEL 011  PUPPYLOVE_8      CARD 14               7 files   213.1 GB  also on: 2023 offset
DAY 03 REEL 012  PUPPYLOVE_8      CARD 11              54 files   114.1 GB  also on: 2023 offset
DAY 03 REEL 013  PUPPYLOVE_8      CARD 12              59 files   126.2 GB  also on: 2023 offset
DAY 03 REEL 014  PUPPYLOVE_8      CARD 13              73 files   147.4 GB  also on: 2023 offset  partial: {'3TBWD_1': 9}
DAY 04 REEL 015  PUPPYLOVE_8      CARD 15             198 files   372.7 GB  also on: 2023 offset  partial: {'3TBWD_1': 6}
DAY 04 REEL 016  PUPPYLOVE_8      CARD 16              59 files   120.5 GB  also on: 2023 offset  partial: {'3TBWD_1': 15}
DAY 04 REEL 017  PUPPYLOVE_8      CARD 17              56 files   110.8 GB  also on: 2023 offset  partial: {'3TBWD_1': 27}
DAY 04 REEL 018  PUPPYLOVE_8      CARD 18              55 files   111.5 GB  also on: 2023 offset
DAY 05 REEL 019  PUPPYLOVE_8      CARD 19             241 files   485.4 GB  also on: 2023 offset  partial: {'3TBWD_1': 13}
DAY 05 REEL 020  PUPPYLOVE_8      CARD 20             250 files   507.8 GB  also on: 2023 offset  partial: {'3TBWD_1': 7}
DAY 05 REEL 021  PUPPYLOVE_8      CARD 21              57 files   120.0 GB  also on: 2023 offset, PUPLUVDECEMBER
DAY 05 REEL 022  PUPPYLOVE_8      CARD 24              21 files   136.5 GB  also on: PUPLUVDECEMBER, PUPPYLUV10B, 2023 offset  partial: {'BU_10TB': 3}
DAY 05 REEL 023  PUPPYLOVE_8      CARD 22              71 files   127.7 GB  also on: 2023 offset, PUPLUVDECEMBER
DAY 05 REEL 024  PUPPYLOVE_8      CARD 23              67 files   127.7 GB  also on: 2023 offset, PUPLUVDECEMBER
DAY 06 REEL 025  PUPPYLOVE_8      CARD 25             243 files   506.5 GB  also on: 2023 offset
DAY 06 REEL 026  PUPPYLOVE_8      CARD 26              64 files   127.7 GB  also on: 2023 offset
DAY 06 REEL 027  PUPPYLOVE_8      CARD 27              60 files   127.7 GB  also on: 2023 offset
DAY 06 REEL 028  PUPPYLOVE_8      CARD 28              56 files   112.2 GB  also on: 2023 offset  partial: {'3TBWD_1': 15}
DAY 06 REEL 029  PUPPYLOVE_8      CARD 29             227 files   473.5 GB  also on: 2023 offset
DAY 06 REEL 030  PUPPYLOVE_8      CARD 30              45 files    94.8 GB  also on: 2023 offset
DAY 06 REEL 031  PUPPYLOVE_8      CARD 31              43 files    89.6 GB  also on: 2023 offset
DAY 07 REEL 032  PUPPYLOVE_8      CARD 32             208 files   426.3 GB  also on: 2023 offset
DAY 07 REEL 033  PUPPYLOVE_8      CARD 33              52 files    96.8 GB  also on: 2023 offset
DAY 07 REEL 034  PUPPYLOVE_8      CARD 34              14 files    47.6 GB  also on: BU_8TB, Extreme SSD, 2023 offset, BS_8TB_ICE
DAY 07 REEL 035  PUPPYLUV10B      CARD 35             241 files   511.7 GB  also on: BU_10TB
DAY 07 REEL 036  PUPPYLUV10B      CARD 36              61 files   127.7 GB  also on: BU_10TB
DAY 07 REEL 037  PUPPYLUV10B      CARD 37              60 files   124.4 GB  also on: BU_10TB
DAY 07 REEL 038  PUPPYLUV10B      CARD 38              60 files   127.7 GB  also on: BU_10TB
DAY 07 REEL 039  PUPPYLUV10B      CARD 39             239 files   511.7 GB  also on: BU_10TB
DAY 08 REEL 040  PUPPYLUV10B      CARD 45              52 files   214.9 GB  also on: -  partial: {'BU_10TB': 34, 'PUPLUVDECEMBER': 21, 'PUPPYLOVE_8': 21, '2023 offset': 21}
DAY 08 REEL 041  PUPPYLUV10B      CARD 40             116 files   237.8 GB  also on: BU_10TB
DAY 08 REEL 042  PUPPYLUV10B      CARD 41             254 files   511.7 GB  also on: BU_10TB
DAY 08 REEL 043  PUPPYLUV10B      CARD 42              63 files   122.8 GB  also on: BU_10TB
DAY 08 REEL 044  PUPPYLUV10B      CARD 43              23 files    44.0 GB  also on: BU_10TB
DAY 08 REEL 045  PUPPYLUV10B      CARD 44             104 files   221.1 GB  also on: BU_10TB
DAY 09 REEL 046  PUPPYLUV10B      CARD 46             233 files   475.2 GB  also on: -  partial: {'BU_10TB': 131}
DAY 09 REEL 047  PUPPYLUV10B      CARD 47              62 files   127.7 GB  also on: -  partial: {'BU_10TB': 19}
DAY 09 REEL 048  PUPPYLUV10B      CARD 48              63 files   127.7 GB  also on: -  partial: {'BU_10TB': 20}
DAY 09 REEL 049  PUPPYLUV10B      CARD 49              53 files   109.7 GB  also on: -  partial: {'BU_10TB': 13}
DAY 09 REEL 050  PUPPYLUV10B      CARD 50             191 files   373.0 GB  also on: -  partial: {'BU_10TB': 88}
DAY 10 REEL 051  PUPPYLUV10B      CARD 51             233 files   479.1 GB  also on: -  partial: {'BU_10TB': 78}
DAY 10 REEL 052  PUPPYLUV10B      CARD 52              49 files   101.7 GB  also on: -  partial: {'BU_10TB': 6}
DAY 10 REEL 053  PUPPYLUV10B      CARD 53              51 files   103.6 GB  also on: -  partial: {'BU_10TB': 16}
DAY 10 REEL 054  PUPPYLUV10B      CARD 54             248 files   510.0 GB  also on: -  partial: {'BU_10TB': 60}
DAY 10 REEL 055  PUPPYLUV10B      CARD 55              40 files    81.3 GB  also on: -  partial: {'BU_10TB': 10}
DAY 11 REEL 056  PUPPYLUV10B      CARD 57              92 files   169.3 GB  also on: -  partial: {'BU_10TB': 21}
DAY 11 REEL 057  PUPPYLUV10B      CARD 58              60 files   113.1 GB  also on: -  partial: {'BU_10TB': 5}
DAY 11 REEL 058  PUPPYLUV10B      CARD 59             153 files   303.4 GB  also on: -  partial: {'BU_10TB': 25}
DAY 12 REEL 059  PUPPYLUV10B      CARD 61             248 files   511.7 GB  also on: -  partial: {'BU_10TB': 83, '3TBWD_1': 2}
DAY 12 REEL 060  PUPPYLUV10B      CARD 62              56 files   117.3 GB  also on: -  partial: {'BU_10TB': 10}
DAY 12 REEL 061  PUPPYLUV10B      CARD 63              67 files   124.0 GB  also on: -  partial: {'BU_10TB': 4}
DAY 12 REEL 062  PUPPYLUV10B      CARD 64              47 files    91.2 GB  also on: -  partial: {'BU_10TB': 5}
DAY 12 REEL 063  PUPPYLUV10B      CARD 65              29 files    59.5 GB  also on: -  partial: {'BU_10TB': 7}
DAY 12 REEL 064  PUPPYLUV10B      CARD 66             212 files   451.8 GB  also on: -  partial: {'BU_10TB': 51}
DAY 12 REEL 065  PUPPYLUV10B      CARD 67              59 files    91.3 GB  also on: -  partial: {'BU_10TB': 3, '3TBWD_1': 4}
DAY 13 REEL 066  PUPPYLUV10B      CARD 68              47 files    74.0 GB  also on: -  partial: {'BU_10TB': 6}
DAY 14 REEL 067  PUP_LUV23S       61                  139 files   319.7 GB  also on: PUP_LUV23SB
DAY 15 REEL 068  PUP_LUV23SB      Z                    26 files    56.1 GB  also on: -
DAY 16 REEL 069  PUP_LUV23S       62                  224 files   475.2 GB  also on: PUP_LUV23SB
DAY 16 REEL 070  PUP_LUV23S       63                  188 files   376.6 GB  also on: PUP_LUV23SB
DAY 16 REEL 071  PUP_LUV23S       64                  221 files   450.6 GB  also on: PUP_LUV23SB
DAY 16 REEL 072  PUP_LUV23S       65                  234 files   485.5 GB  also on: PUP_LUV23SB
DAY 16 REEL 073  PUP_LUV23S       66                  186 files   392.7 GB  also on: PUP_LUV23SB
DAY 17 REEL 074  PUP_LUV23S       67                  228 files   474.7 GB  also on: -  partial: {'PUP_LUV23SB': 16}
DAY 17 REEL 075  PUP_LUV23S       68                  247 files   497.6 GB  also on: -
DAY 17 REEL 076  PUP_LUV23S       69                  239 files   496.3 GB  also on: -
DAY 17 REEL 077  PUP_LUV23SB      70                  148 files   312.8 GB  also on: -
DAY 18 REEL 078  PUP_LUV23SB      71                  256 files   511.3 GB  also on: -
DAY 18 REEL 079  PUP_LUV23SB      72                   80 files   152.6 GB  also on: BU_8TB
DAY 19 REEL 080  BU_8TB           A003_1027GT.RDM     246 files   511.7 GB  also on: -
DAY 19 REEL 081  BU_8TB           A002_0927CA.RDM     258 files   399.1 GB  also on: -
DAY 19 REEL 082  BU_8TB           A016_0925NX.RDM     245 files   324.3 GB  also on: -  partial: {'PUP_LUV23SB': 80}
DAY 20 REEL 083  BU_8TB           A004_10288K.RDM     228 files   462.8 GB  also on: -
DAY 20 REEL 084  BU_8TB           110_FUJI             41 files    71.8 GB  also on: -
DAY 21 REEL 085  BU_8TB           A005_1029SJ.RDM     243 files   494.2 GB  also on: -
DAY 22 REEL 086  BU_8TB           A006_10308H.RDM     237 files   496.8 GB  also on: -
DAY 22 REEL 087  BU_8TB           A007_10305J.RDM     253 files   498.8 GB  also on: -
DAY 23 REEL 088  PUPLUVDECEMBER   A001_1204VE.RDM     237 files   503.1 GB  also on: -
DAY 23 REEL 089  PUPLUVDECEMBER   A002_1204Y1.RDM     220 files   461.4 GB  also on: -
DAY 23 REEL 090  PUPLUVDECEMBER   A003_1204MT.RDM     208 files   430.9 GB  also on: -
DAY 24 REEL 091  PUPLUVDECEMBER   A001_1206DT.RDM     217 files   447.4 GB  also on: -
DAY 24 REEL 092  PUPLUVDECEMBER   A002_1207WY.RDM     246 files   505.1 GB  also on: -
DAY 24 REEL 093  PUPLUVDECEMBER   A003_120717.RDM     247 files   511.7 GB  also on: -
DAY 25 REEL 094  PUPLUVDECEMBER   A004_1207JG.RDM     243 files   492.7 GB  also on: -  partial: {'3TBWD_1': 4}
DAY 25 REEL 095  PUPLUVDECEMBER   A005_120808.RDM      64 files   130.0 GB  also on: -
DAY 26 REEL 096  PUPLUVDECEMBER   A006_120823.RDM      41 files    63.5 GB  also on: -
DAY 27 REEL 097  JJ 5TB sept 2025 card 1              198 files   442.5 GB  also on: -  partial: {'BU_10TB': 70, 'Extreme SSD': 99, 'BS_8TB_ICE': 99}
DAY 28 REEL 098  JJ 5TB sept 2025 card 2              196 files   503.5 GB  also on: -  partial: {'BU_10TB': 62, 'Extreme SSD': 98, 'BS_8TB_ICE': 98}
DAY 28 REEL 099  JJ 5TB sept 2025 card 3              168 files   504.8 GB  also on: -  partial: {'BU_10TB': 70, 'Extreme SSD': 84, 'BS_8TB_ICE': 84}
DAY 29 REEL 100  JJ 5TB sept 2025 card 4               48 files   470.9 GB  also on: -  partial: {'BU_10TB': 11, 'Extreme SSD': 24, 'BS_8TB_ICE': 24}
DAY 30 REEL 101  PUPPYLUV10B      REEL_007             82 files   507.3 GB  also on: -  partial: {'BU_10TB': 36, 'Extreme SSD': 39, 'BS_8TB_ICE': 39}
```
