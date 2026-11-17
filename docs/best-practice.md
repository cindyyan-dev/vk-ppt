# Best practice

Every triangle the GPU draws has a fixed cost: vertex shading, clipping, triangle setup and rasterization, plus binning on a tile-based GPU. With fewer triangles, all of these costs go down.

But a scene can have hundreds or thousands of meshes, and reducing the triangles of every mesh with a low PPT takes a lot of time. So before investing that time, I recommend that you first estimate how much each fix can actually save. Then you can decide which meshes are worth the time, and which are better left alone.

## Wasted percent and wasted triangles

To tell which draw has the larger potential for improvement (assuming the draws have the same fragment shader cost), the report gives each draw two more numbers: `wasted percent` and `wasted triangles`. Both compare the PPT of the draw with a value `target`, the pixels per triangle you want each draw to reach:

```
wasted percent   = 1 − PPT ÷ target                (0 if negative)
wasted triangles = triangles × wasted percent
```

- `target` is the number of visible pixels you want each triangle to cover. For example, with a `target` of 4, a draw with 400 visible pixels can make use of 100 triangles. If it has 300, then 200 are wasted triangles.

The default `target` is 1: at least one visible pixel for each triangle. GPU vendors recommend a higher `target`, from 4 to 20 pixels per triangle. Reducing meshes to a higher `target` is a visual trade-off: the more you reduce, the more noticeable the change in the scene. For example, you might get sparser and lower grass, or round shapes that turn angular. Verify that the trade-off is acceptable before you keep the change.

To use a stricter `target`, add `--target` to the command:

```
python ppt.py report capture.csv --target 4
```

## Rank the meshes by wasted triangles

The same mesh can be drawn several times in a frame. By default, `ppt.py report` groups by mesh: all the draws of a mesh are added up into one row, which shows the total waste of that mesh.

```
# By default
python ppt.py report capture.csv --filter "pass~BasePass"
# Or add --group-by and --order-by
python ppt.py report capture.csv --group-by mesh --order-by wasted_triangle --filter "pass~BasePass"
```

- `--group-by mesh`: all the draws of one mesh become one row, and their wasted triangles are added up.
- `--order-by wasted_triangle`: order by wasted triangle, largest first.
- `--filter "pass~BasePass"`: only look at BasePass, the step that draws the colors of the main image. Shadows and the other steps are left for later.

In the example below, 15 of the meshes at the top of this ranking are:

![The 15 objects](images/top15_meshes.png)

These 15 meshes are drawn with 488K triangles but show only 49K visible pixels: 90% of the triangles are wasted.

After reducing these 15 objects by setting up proper LODs for them, the frame rate of this scene rose from 6.65 to 8.59 FPS (+29%).
- Their wasted triangles fell from 439K to 28K (−94%).
- BasePass triangles fell by 65% (752K → 262K).

| # | mesh | wasted triangles, before → after | wasted percent, before → after | triangles, before → after |
|---:|---|---|---|---|
| 1 | SM_Fence_Loop | 77,983 → 6,498 | 91% → 55% | 85,644 → 11,916 |
| 2 | SKM_Bot | 45,122 → 182 | 88% → 3% | 51,358 → 6,419 |
| 3 | SM_GrassClump_02 | 37,611 → 1,706 | 94% → 64% | 40,096 → 2,685 |
| 4 | SM_Coin | 35,348 → 117 | 96% → 14% | 36,736 → 810 |
| 5 | SM_GrassClump_01 | 35,026 → 336 | 87% → 8% | 40,035 → 4,192 |
| 6 | SM_GrassClump | 32,504 → 4,095 | 80% → 36% | 40,704 → 11,221 |
| 7 | SM_Bolt | 30,714 → 0 | 100% → – | 30,720 → 0 (culled) |
| 8 | SM_MetalGirder | 26,554 → 3,986 | 100% → 100% | 26,650 → 3,990 |
| 9 | StaticMesh_76 | 25,387 → 3,699 | 99% → 97% | 25,516 → 3,828 |
| 10 | SM_PaintedRing | 22,071 → 4,998 | 68% → 37% | 32,676 → 13,690 |
| 11 | StaticMesh_77 | 17,405 → 1,115 | 98% → 80% | 17,690 → 1,400 |
| 12 | StaticMesh_71 | 16,598 → 437 | 90% → 19% | 18,466 → 2,340 |
| 13 | StaticMesh_75 | 16,073 → 138 | 94% → 12% | 17,181 → 1,146 |
| 14 | SM_MetalRing | 12,105 → 176 | 99% → 92% | 12,204 → 192 |
| 15 | SM_Fence_Holder | 8,637 → 471 | 71% → 15% | 12,117 → 3,093 |
| | total | 439,138 → 27,954 | 90% → 42% | 487,793 → 66,922 |

This example uses the default `target` of 1. To rank the same meshes against a `target` of 4:

```
python ppt.py report capture.csv --group-by mesh --order-by wasted_triangle --filter "pass~BasePass" --target 4
```
