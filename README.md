# vk-ppt

vk-ppt is a Vulkan layer for Android games and apps that finds meshes with more triangles than visible pixels. It answers two questions: are there too many triangles for the pixels, and which passes and meshes are they in?

The metric here is pixels per triangle (PPT), for which GPU vendors give the following recommendations:
- Arm: at least 10–20 fragments per primitive ([Arm GPU Best Practices, "Triangle density"](https://developer.arm.com/documentation/101897/latest/))
- Android: triangles above 10 pixels ([Android geometry guide](https://developer.android.com/games/optimize/geometry))
- Qualcomm (Adreno): at least 4 pixels per triangle ([Adreno best practices, "Triangle Screen Size"](https://docs.qualcomm.com/doc/80-78185-2/topic/mobile_best_practices.html#mobile-triangle-screen-size))

To work out the PPT for each draw, the layer counts two things:
1. **Pixels**: the visible area covered by the draw, measured in pixels.
2. **Triangles**: the number of triangles in the draw.

> How the layer counts them:
> - **Pixels**: a precise occlusion query counts the samples that pass the depth and stencil tests. With 4× MSAA, four samples make one pixel, so the report divides the count by four.
> - **Triangles**: for a direct draw, the app passes the vertex or index count as an argument, and the layer reads it when it hooks the call. An indirect draw keeps the count in a GPU buffer, so the layer reads it back from that buffer.

## Requirements

- An Android app using Vulkan, built as a debuggable package (Unreal: a Development or Debug build).
- A GPU that supports precise occlusion queries (`occlusionQueryPrecise`, for the visible pixels).
- adb and Python 3 on the computer.

## Quick start

```
# Fetch the Vulkan headers
git submodule update --init

# Build the layer
.\build.ps1

# Enable the layer on Android: copy it into the app and launch the app
python ppt.py deploy  --serial <serial> --package <package> --launch

# Capture one frame and pull its CSV
python ppt.py capture --serial <serial> --package <package>

# Analyze the captured frame
python ppt.py report  out\captures\frame<N>.csv

# Remove the layer and restore the phone's settings
python ppt.py undeploy --serial <serial> --package <package>
```

## Example

This is a scene from [Stack O Bot](https://dev.epicgames.com/documentation/en-us/unreal-engine/stack-o-bot-sample-game-in-unreal-engine):

![The scene, with the robot in a yellow box](docs/images/robot_scene.png)

In this scene, there is one draw that renders the robot's shell:

```
vkCmdDrawIndexed(commandBuffer, 153120, 1, 0, 0, 0)  // 153120 indices = 51,040 triangles
```

These are the draw's numbers before and after simplifying the robot mesh:

| | Before | After |
|:---|---:|---:|
| triangles | 51,040 | 6,398 |
| visible pixels | 6,249 | 6,235 |
| PPT | 0.122 | 0.975 |

With the simplified mesh, the same scene runs faster while looking almost the same. The following image shows the robot before and after, and the difference between them:

![The robot before and after](docs/images/robot_before_after.png)

## Report

Besides the Vulkan layer, vk-ppt comes with a Python script, `ppt.py report`, that ranks the draws of a captured frame:

```
python ppt.py report capture.csv [options]

--group-by mesh|draw|pass       one row per mesh (default), per draw or per pass
--order-by COLUMN[:asc|:desc]   sort the rows, largest first except ppt; COLUMN is
                                wasted_triangle (default), wasted_percent, triangles,
                                visible_pixels, draws or ppt
--filter "COLUMN OP VALUE"      keep only the draws that match, e.g. "pass~BasePass";
                                OP is = != < <= > >= ~ !~; repeat to combine
--target PPT                    the PPT that wasted_triangle and wasted_percent
                                compare against (default 1)
```

See [Best practice](docs/best-practice.md) for how to use these in a real performance optimization case.
