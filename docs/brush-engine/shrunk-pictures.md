# ShrunkPictures.cpp: pictures averaged down

The named value in `src/core/stroke/ShrunkPictures.h`: what it is, what it does, and how it was chosen. The value itself is in the
code.

`averagedTo` makes each pixel the mean of the part of the picture it covers. It adds up in whole numbers only, so every machine, build
and thread count gets the same greys. `PaperGrain` uses it for a texture under Scale 100 % ([paper-grain.md](paper-grain.md)).

> **Terms:** see the [index](README.md#terms).

## `kMostBytes`

**What it does.** The most bytes of averaged pictures kept between strokes (`ShrunkPictures::shared`). Past it the ones used longest
ago are dropped. The newest is always kept, so one picture alone can hold more; it is never larger than the picture it was made from,
which the library holds anyway.

**How it was chosen.** So that a stroke's start doesn't average its texture again. 16 MiB holds sixteen pictures of 1024 px, the largest an
import keeps, or four of 2048 px. Averaging, on the development machine, single thread:

| Picture | At 26 % | At 99 % (the slowest) | Kept |
| --- | --- | --- | --- |
| 256 px | 0.03 ms | 0.17 ms | under 0.001 ms |
| 1024 px | 0.54 ms | 2.6 ms | under 0.001 ms |
| 2048 px | 2.3 ms | 10.5 ms | under 0.001 ms |

So a texture's first stroke, and the first after its Scale changes, starts within a frame. Moving the slider itself averages nothing:
only a stroke makes its paper.
