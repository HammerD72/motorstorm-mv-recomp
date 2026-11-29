# Vehicle warp in races: pose handoff trace

## Symptom

In races the player's vehicle is drawn at a wrong or stale position on some
frames. The bike jumps a short distance and back, and the motion blur shows
ghost copies along a bogus velocity.
The original hierarchy path warps too, so the native world
transforms (`PORT_NATIVE_WORLD_TRANSFORMS`) do not cause it.

## Ruled out so far

| Trial | Change | Owner drive |
| --- | --- | --- |
| R83 (Oct) | VMX fusion in the lifter | still warps |
| R315 (28 Nov) | PPU reservations lost on any SPU write to the same 128-byte line, not only on writes to the reserved address (local runtime test, not in this PR) | still warps (run `20261129T003541.390629Z`) |

R315 did change behaviour. More than 65536 reservations were broken on one
line by two PPU threads, so the sharper semantics are live, but the warp is
unaffected.

## The recorder

This adds observation only. It doesn't fix the clock or change any guest
behaviour. With CMake `PORT_WARP_POSE_TRACE=ON`, a configure step copies three
lifted PPU translation units into the build directory and adds a scope at the
entry of five functions:

| Site | Function | Records |
| --- | --- | --- |
| PhysicsStep | `func_004F05D0` | entry/exit, raw timestep argument bits |
| VisualUpdate | `func_0064F3B4` | entry/exit, raw timestep argument bits |
| ChassisCopy | `func_0089C88C` | rigid-body matrix (+0xB0) before, cached chassis matrix (+0x90) after |
| TransformRead | `func_00652154` | returned matrix at the output pointer |
| HierarchyWrite | `func_0085CB10` | requested world matrix and node at entry |

Each record holds a QPC bracket, the guest flip counter, guest thread, LR,
object pointers and the 16 big-endian matrix words (160 bytes).

The binding fails closed. It requires:
- the known ELF SHA-256;
- each body to match one of the listed lifter outputs in
  `scripts/warp_pose_sites.json`;
- removing exactly the added lines to restore every input byte.

Three lifts are listed: an October lift, a late-November lift before #364, and
one with #364. A different lifter output needs a new hash added. No guest code
is shipped and the shared generated trees stay read-only.

With the option OFF, nothing is compiled in except an inline check: the game
refuses to start if `MS_WARP_POSE_TRACE` is set.

## Running a capture

1. Build with `-DPORT_WARP_POSE_TRACE=ON`. Configure prints
   `Bound five pose sites in 3 fresh copied TUs; inverse exact`.
2. Launch with `MS_WARP_POSE_TRACE=1` and `MS_WARP_POSE_DIR=<existing empty
   directory>`. The game refuses to start if that directory already holds a
   `warp-pose.*` file.
3. Once the race is running and the bike is moving, create
   `warp-pose.arm` in that directory. One window records up to 60 s or
   1,048,576 records (160 MiB, allocated only when enabled), whichever comes
   first. `warp-pose.stop` ends it early.
4. stderr reports `[WARP_POSE] COMPLETE` (or `INCOMPLETE` with a reason). The
   directory then holds `warp-pose.bin` and `warp-pose.json`.
5. `scripts/analyze_warp_pose.py <dir> --output <report.json>` validates the
   export and lists:
   - per-object trajectories at each site;
   - direction reversals;
   - the largest displacement;
   - chassis-copy mismatches;
   - raw timesteps.

Captures hold game memory. Keep them, the reports and the copied TUs private.

## Reading the result

The aim is to find the first site where the warp appears:
- **PhysicsStep / ChassisCopy:** if the rigid-body pose already jumps, the
  simulation or its inputs (for example the timestep) are at fault.
- **TransformRead:** if the chassis matrix is smooth but the getter returns a
  stale or torn matrix, look at the handoff between the physics and render
  threads.
- **HierarchyWrite:** if the requested world matrix jumps while the getter is
  smooth, look at the scene-graph update.
- **Downstream:** if all five are smooth while the warp shows on screen, the
  cause is in rendering (motion vectors, constant upload, buffer reuse), and
  the next trace goes there.

A reversal is only a candidate: braking, steering and collisions also reverse
motion. Matrix reads can overlap a concurrent simulation write. The guest flip
counter counts handoffs, not successful D3D12 presents.

## Progress

- 28 Nov: recorder ported onto current main, with the 60 s / 1M-record window
  and per-lift hashes. R316 owner drive with the recorder armed is next.
