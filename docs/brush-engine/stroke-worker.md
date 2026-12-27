# StrokeWorker.cpp: the stroke's own thread

The named values in `src/core/stroke/StrokeWorker.cpp`: what they are, what they do, and how they were chosen. The values
themselves are in the code.

> **Terms:** "the reference" is the painting program Doodlebold's brushes are fitted to; "levels" are 8-bit levels of 255
> unless an entry says otherwise. See the [index](README.md#terms).

## `kTimePerGoUs`

**What it does.** In us: how long the stroke's thread lays for before merging, if a frame's waiting. It lays lots of as many
samples as the costliest so far would fill half a go with.

**How it was chosen.** 15, 30 and 60 ms were timed on the view bench, and the plays of one setting spread wider than the
settings differed, so 30 stayed.

## `kBehindFromDiameter`

**What it does.** A stroke this wide whose oldest waiting pen event is this old has fallen behind: what's waiting goes down in
fewer dabs.

**How it was chosen.** The design was kept. Each value is a trade of look against how late the ink is, timed on the view bench
(a recorded 2 s stroke on a 3000 px canvas, the Brush and Water Color, 3 plays a setting, 2 and 4 cores) with no reading of the
reference's lateness.

- **The width:** without grouping, the Brush's ink is 10 ms behind at 500 px on 4 cores, 242 at 750, 448 at 1000 (73 and 93 with
  it); on 2 cores it's over a second behind from 500 px either way. Grouping lays different pixels (up to 43 levels at 800 px on
  Water Color), so 1000 isn't the narrowest width that would help, but where it was kept.
- **The age:** 50, 100 and 200 ms leave the Brush at 1500 px 183, 214 and 308 ms behind on 4 cores (Water Color 750, 769, 851),
  and alike on 2.
- **The lot:** 4, 8 and 16 samples leave it 341, 213 and 109 ms behind on 4 cores (Water Color 1006, 769, 629), and against 8
  move Water Color's backlog cases by up to 41 and 78 levels.

## `m_merged`, `TileMergeJob::previous`, `TileMergeJob::changed` (`StrokeMerge.h`)

**What they do.** The worker keeps each tile as it was last merged, so the next merge of it works out only what changed since:

- **A plain grid's tile:** its cells changed since.
- **A mixing tool's tile through a texture:** the pixels of `changed`, the area the dabs since then touched. The rest of the tile is
  copied from the one kept. Without a texture the painted tile is shown as it is, so there is nothing to save.

A tile kept so is the one on the layer, so it takes no memory of its own. Zoomed out, the merged tiles are held back from the layer, so
the mixing tools' aren't kept then, and each is merged whole.

**What it saves.** Timed on a 1920 × 1080 canvas with the 5th Shape and a texture, at 30 px: 3 to 7 % of the Brush's single
lines and 9 to 15 % of a scribble over one place, 2 to 10 % of the Marker's. At 120 and 200 px a dab touches most of each tile, and it
takes as long as before. The pixels are the same to the last bit (`Background.ChangedPartMergeMatches`).

## The thread's priority

**What it does.** The stroke's thread and the pool that helps it (`WorkerPool::forStrokes`) give way to the interface, so a heavy
stroke never holds up the window. On Windows they run at normal priority (`lowerThisThreadsPriority`).

**How it was chosen.** Linux's niceness leaves a thread a smaller share of a busy processor. Windows hands a core to the higher
priority first, so a lower one waits for as long as any other program wants every core. Timed on Windows 11 with 16 threads,
3 s strokes on a 4000 × 3000 canvas (the Pencil at 20 px, the Brush at 300 and 1000 px), 3 to 5 plays a setting:

- **As many busy threads of other programs as the processor has:** at the lower priority no stroke was done in 55 s. At normal
  priority each was done 13 to 37 ms after the lift, and the ink was typically 5 to 18 ms behind the pen, at worst 0.2 s.
- **Twice as many:** the lower priority again never finished. Normal was done within 80 ms of the lift, the ink at worst 1.3 s
  behind.
- **Nothing else running,** on 2 and 4 cores and on all 16 threads: the frames, the pen's events and the ink took the
  same at either priority.

Raising the window's thread above normal as well made no steady difference to the frames or the pen's events, and the threads Qt
starts from it (recovery copies, the timelapse) would have taken the higher priority too, so it stays at normal.
