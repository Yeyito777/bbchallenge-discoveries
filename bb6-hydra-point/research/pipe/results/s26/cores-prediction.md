rate 1.05 ns/step, fit = the fewest threads with time <= 0.75 of the window; q of 1.585 K limbs
| K | window ms | pool 8: ms (of window), processor ms | pool fit: t, ms (of window), processor | team fit: t, ms (of window), processor |
|---|---|---|---|---|
| 16384 | 1.10 | 0.49 (0.45), 2.71 | 5: 0.57 (0.52), 2.70 | 5: 0.55 (0.50), 2.43 |
| 32768 | 2.20 | 0.97 (0.44), 5.52 | 5: 1.13 (0.51), 5.50 | 5: 1.12 (0.51), 5.47 |
| 65536 | 4.40 | 1.99 (0.45), 11.42 | 5: 2.33 (0.53), 11.40 | 5: 2.32 (0.53), 11.42 |
| 131072 | 8.81 | 4.25 (0.48), 24.43 | 5: 4.95 (0.56), 24.39 | 5: 4.99 (0.57), 24.85 |
| 262144 | 17.62 | 8.94 (0.51), 51.06 | 5: 10.33 (0.59), 51.02 | 5: 10.47 (0.59), 52.15 |
| 524288 | 35.23 | 18.70 (0.53), 106.67 | 5: 21.55 (0.61), 106.73 | 5: 21.81 (0.62), 108.72 |
| 1048576 | 70.46 | 39.83 (0.57), 224.34 | 5: 45.56 (0.65), 224.38 | 5: 46.09 (0.65), 229.62 |
| 2097152 | 140.93 | 81.64 (0.58), 460.37 | 5: 93.19 (0.66), 460.06 | 5: 93.72 (0.67), 467.47 |
| 4194304 | 281.86 | 165.94 (0.59), 935.78 | 5: 188.98 (0.67), 935.63 | 5: 190.54 (0.68), 949.97 |

predicted demand of the big RAM products over the depths K = 2^14 .. 2^27 (14 depths), plus 8.7 cpus for the unpinned workers:
- pool, 8 threads everywhere (today): mean threads held 63.5, peak 112 (all in flight), mean busy cpus 44.9; free cpus needed ~72 (mean) to ~121 (peak); threads 2^14:8 2^15:8 2^16:8 2^17:8 2^18:8 2^19:8 2^20:8 2^21:8 2^22:8 2^23:8 2^24:8 2^25:8 2^26:8 2^27:8
- pool, per-depth fit (-WA): mean threads held 48.3, peak 75 (all in flight), mean busy cpus 44.9; free cpus needed ~57 (mean) to ~84 (peak); threads 2^14:5 2^15:5 2^16:5 2^17:5 2^18:5 2^19:5 2^20:5 2^21:5 2^22:5 2^23:5 2^24:5 2^25:6 2^26:6 2^27:8
- napping teams, per-depth fit (-WA -TB): mean threads held 49.7, peak 77 (all in flight), mean busy cpus 49.2; free cpus needed ~58 (mean) to ~86 (peak); threads 2^14:5 2^15:5 2^16:5 2^17:5 2^18:5 2^19:5 2^20:5 2^21:5 2^22:5 2^23:5 2^24:5 2^25:6 2^26:8 2^27:8
