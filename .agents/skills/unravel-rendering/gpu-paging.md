# GPU paging

What the eviction system does when GPU memory runs short, how to read its stats and how to test it.
Code: `engine/core/graphics/eviction.h` (budget, admission, stats),
`engine/core/graphics/residency_planner.h` (which resources drop and rise) and
`engine/engine/rendering/eviction_settings.h` (the project's settings, `graphics.eviction`).

- Paging runs only where the backend reports a memory budget (Vulkan, Direct3D 12, Metal). It
  stays off on Direct3D 11 and OpenGL, whose drivers page by themselves.
- Drops start above the soft budget and go down to the target (`budget_fraction` and
  `target_fraction` of the GPU). An evicted texture keeps its mip tail, so draws read a blurry
  copy until it rises again.
- A loaded texture with a tail starts whole only while that keeps the GPU under the soft budget, else
  at its tail (`texture::admit_load_start`); the frame pass sharpens it when draws read it and there
  is room.
- An owner that knows a resource to be unread takes it off the GPU without any pressure through `gfx::eviction::drop_idle`, by the
  same rules: a read brings it back and teaches it how long to stay.
- A new load site asks `gfx::eviction::admit_allocation` and hands the reserved bytes to
  `register_resource`, so loads on several threads never pass the budget together.
- bgfx keeps freed memory in its pools, and Vulkan also caches freed allocations, so a drop
  seldom lowers `gpuMemoryUsed`. Drops, rises and loads count `gpuMemoryReusable` as room
  (`gfx::eviction::judge_device_usage`) until the device with the safety margin is past its hard
  limit, where they count it as used.
- Windows drivers page GPU memory out when it runs short; the Linux and Android drivers do not.
  There a Vulkan allocation past free memory fails, and bgfx outside its debug config carries on
  with the half-made texture until the device is lost. So the device budget keeps more memory free
  there (`get_safety_margin`), and the create of a texture with a tail takes the largest level
  that fits.

## Reading the stats

`gfx::eviction::get_stats()`, MCP `stats_get` (paging) and the profiler's eviction section show
them; the fields are documented on `gfx::eviction::stats`.

- `thrash_events` counts drops a read undid within `min_age_frames`. The first read after any drop
  measures the gap since the read before it, and the resource then stays unread for the minimum age
  plus that gap before it drops again, so reads on a cycle stop churning. A gap over 16 minimum
  ages (`k_reuse_ages`) adds nothing. A count that keeps rising means the reads come back after
  longer gaps, or the budget is too tight.
- `raise_backlog` counts textures drawn lately that still wait to sharpen: a tight budget, or a
  low `max_upload_mb`.
- `short_reads` counts the draws that got fewer mips than they read because the hard limit had no
  room.

## Testing

- The suite "texture residency" drives a registry of its own: no suite sees a real budget.
- Check paging under real pressure, not only under a manual budget. A manual budget counts the
  engine's own bytes exactly; the automatic one judges bgfx's memory stats, which lag a few frames
  and move with the system's budget.
- In an editor on Vulkan or Direct3D 12, MCP `gpu_eviction_test` with `simulate_gpu` (or the
  profiler's simulated GPU sizes) reserves real GPU memory. The reserve counts the device's whole
  usage, while paging counts `memory.pool_free_bytes` as room: leave less free memory by that much,
  or nothing drops.
- A scene with less to evict than the distance from the soft budget to the target never reaches
  the target: narrow `graphics.eviction.target_fraction` to test one it reaches.
- A reserve on Windows never shows the failed allocations of Linux and Android.
