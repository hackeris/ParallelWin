"""Exercise the official Blender 3.6 solid viewport. Run in a fresh factory session."""
import bpy
import gpu
import os
import sys
import traceback
import time
from array import array
from mathutils import Quaternion, Vector
from statistics import median

args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
where = args[0] if args else os.path.dirname(__file__)
where = os.path.abspath(where)
os.makedirs(where, exist_ok=True)

report = os.path.join(where, "status.txt")
start = time.monotonic()
with open(report, "w", encoding="utf-8") as f:
    print("PW_BLENDER START", file=f)


def log(*parts):
    line = "PW_BLENDER " + " ".join(str(x) for x in parts)
    print(line, flush=True)
    with open(report, "a", encoding="utf-8") as f:
        print(line, "seconds=%.2f" % (time.monotonic() - start), file=f)

log("INIT", bpy.app.version_string, bpy.app.build_hash.decode(), gpu.platform.vendor_get(),
    gpu.platform.renderer_get(), gpu.platform.version_get())
# Never save preferences or the generated scene into a user's startup file.
bpy.context.preferences.use_preferences_save = False
bpy.context.preferences.view.show_splash = False
bpy.context.preferences.view.use_save_prompt = False
window = bpy.context.window
area = next(a for a in window.screen.areas if a.type == "VIEW_3D")
view = area.spaces.active
cube = bpy.context.active_object
assert cube and cube.type == "MESH" and len(cube.data.vertices) == 8
view.shading.type = "SOLID"
view.shading.light = "FLAT"
view.shading.color_type = "OBJECT"
view.shading.background_type = "VIEWPORT"
view.shading.background_color = (0.025, 0.025, 0.025)
view.overlay.show_overlays = False
view.show_gizmo = False
region = view.region_3d
region.view_distance = 6.0
region.view_perspective = "ORTHO"
region.view_rotation = Quaternion((0.86, 0.33, -0.16, -0.33)).normalized()
colors = ((1.0, 0.035, 0.02, 1.0), (0.02, 0.85, 1.0, 1.0))
scene = bpy.context.scene
scene.render.image_settings.file_format = "PNG"
scene.render.resolution_percentage = 100
scene.render.resolution_x = 640
scene.render.resolution_y = 480
window_region = next(r for r in area.regions if r.type == "WINDOW")
step = 0


def set_frame(index):
    cube.color = colors[index]
    cube.location = Vector((-0.55 if index == 0 else 0.55, 0, 0))
    cube.rotation_euler[2] = index * 0.5
    bpy.context.scene.frame_set(index + 1)
    area.tag_redraw()
    log("FRAME", index + 1, "viewport", area.width, area.height)


def capture(index):
    path = os.path.join(where, "viewport-%d.png" % (index + 1))
    screen = os.path.join(where, "window-%d.png" % (index + 1))
    with bpy.context.temp_override(window=window, area=area, region=window_region):
        if "FINISHED" not in bpy.ops.wm.redraw_timer(type="DRAW_WIN_SWAP", iterations=2):
            raise RuntimeError("redraw failed")
        if "FINISHED" not in bpy.ops.screen.screenshot(filepath=screen):
            raise RuntimeError("window capture failed")
        scene.render.filepath = path
        result = bpy.ops.render.opengl(write_still=True, view_context=True)
        if "FINISHED" not in result:
            raise RuntimeError("viewport render failed")
    # A correct offscreen render can coexist with a stale window.
    shots = [check_image(path, index), check_image(screen, index, window_only=True)]
    return all(ok and (x < 0.48 if index == 0 else x > 0.52) for ok, x in shots)


def check_image(path, index, window_only=False):
    """Return correctness and normalized X within the sampled region."""
    image = bpy.data.images.load(path, check_existing=False)
    try:
        w, h = image.size
        if window_only:
            x0, y0 = window_region.x, window_region.y
            x1, y1 = min(w, x0 + window_region.width), min(h, y0 + window_region.height)
        else:
            x0, y0, x1, y1 = 0, 0, w, h
        if x1 <= x0 or y1 <= y0:
            raise ValueError("empty viewport")
        pixels = array("f", [0.0]) * (4 * w * h)
        image.pixels.foreach_get(pixels)
        red, cyan, x_total = 0, 0, 0
        for y in range(y0, y1, 5):
            for x in range(x0, x1, 5):
                i = 4 * (y * w + x)
                r, g, b = pixels[i], pixels[i + 1], pixels[i + 2]
                is_red = r > 0.3 and r > 2 * max(g, b)
                is_cyan = min(g, b) > 0.3 and min(g, b) > 2 * r
                red += is_red
                cyan += is_cyan
                if (is_red, is_cyan)[index]:
                    x_total += x - x0
        wanted, stale = (red, cyan) if index == 0 else (cyan, red)
        center = x_total / max(wanted, 1) / (x1 - x0)
        log("SHOT", os.path.basename(path), w, h, "red", red, "cyan", cyan, "x=%.3f" % center)
        return wanted > max(50, w * h // 2500) and wanted > 2 * stale, center
    finally:
        bpy.data.images.remove(image)


def advance():
    global step
    try:
        if step < 2:
            matches.append(capture(step))
            step += 1
            if step < 2:
                set_frame(step)
                return 3.0
        log("OK" if all(matches) else "FAIL", "pixels", *matches)
    except Exception:
        traceback.print_exc()
        log("FAIL", "capture", traceback.format_exc())
    bpy.ops.wm.quit_blender()
    return None


def measure(count):
    objects = [cube]
    for _ in range(count - 1):
        obj = cube.copy()
        bpy.context.collection.objects.link(obj)
        objects.append(obj)
    locations = []
    for i, obj in enumerate(objects):
        obj.scale = (1.0 if count == 1 else 0.135,) * 3
        x, y = (0, 0) if count == 1 else ((i % 10 - 4.5) * 0.38, (i // 10 - 4.5) * 0.38)
        locations.append((obj, x, y, (i % 9) * 0.04))
    log("BEGIN", count, "objects")
    samples, shots = [], []
    for frame in range(-1, 61):
        if frame in (-1, 31):
            for obj in objects:
                obj.color = colors[int(frame == 31)]
        t0 = time.perf_counter_ns()
        shift = (frame - 45) * 0.03
        for obj, x, y, angle in locations:
            obj.location = (x + shift, y, 0)
            obj.rotation_euler = (0.3, 0.22, angle + frame * 0.018)
        area.tag_redraw()
        t1 = time.perf_counter_ns()
        result = bpy.ops.wm.redraw_timer(type="DRAW_WIN_SWAP", iterations=1)
        t2 = time.perf_counter_ns()
        if "FINISHED" not in result:
            raise RuntimeError("redraw failed")
        if frame <= 0:
            log("WARM", count, frame + 2, "%.2fms" % ((t2 - t0) * 1e-6))
            continue
        samples.append(((t2 - t0) * 1e-6, (t1 - t0) * 1e-6, (t2 - t1) * 1e-6))
        if frame in (30, 60):
            # Read and save the full window outside the measurement.
            path = os.path.join(where, "objects-%03d-frame-%02d.png" % (count, frame))
            result = bpy.ops.screen.screenshot(filepath=path)
            if "FINISHED" not in result:
                raise RuntimeError("window capture failed")
            shots.append(check_image(path, frame == 60, window_only=True))
    with open(os.path.join(where, "objects-%03d.csv" % count), "w", encoding="ascii") as file:
        print("frame,total_ms,transform_ms,redraw_ms", file=file)
        for i, sample in enumerate(samples):
            print("%d,%.6f,%.6f,%.6f" % ((i + 1,) + sample), file=file)
    times = [s[0] for s in samples]
    average = sum(times) / len(times)
    ok = shots[0][0] and shots[1][0] and shots[1][1] - shots[0][1] > 0.03
    log("RESULT", "objects=%d frames=%d" % (count, len(times)),
        "mean_ms=%.3f median_ms=%.3f p95_ms=%.3f fps=%.2f" %
        (average, median(times), sorted(times)[56], 1000 / average),
        "transform_ms=%.3f redraw_ms=%.3f pixels=%s" %
        (sum(s[1] for s in samples) / len(times), sum(s[2] for s in samples) / len(times), ok))
    return ok


def run():
    try:
        with bpy.context.temp_override(window=window, area=area, region=window_region):
            results = [measure(n) for n in (1, 100)]
        log("OK" if all(results) else "FAIL", "pixels", *results)
    except Exception:
        log("FAIL", traceback.format_exc())
    bpy.ops.wm.quit_blender()
    return None

if args[1:] == ["timing"]:
    bpy.app.timers.register(run, first_interval=1.0)
else:
    matches = []
    set_frame(0)
    bpy.app.timers.register(advance, first_interval=4.0)
