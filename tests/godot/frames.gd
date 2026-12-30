extends Node3D

const SIZE := Vector2i(320, 240)


func make_cube() -> MeshInstance3D:
    var texels := Image.create(32, 32, false, Image.FORMAT_RGBA8)
    texels.fill(Color(0.03, 0.85, 0.05))
    texels.fill_rect(Rect2i(0, 0, 32, 4), Color(0.85, 0.1, 0.05))
    var material := StandardMaterial3D.new()
    material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
    material.albedo_texture = ImageTexture.create_from_image(texels)
    var cube := MeshInstance3D.new()
    cube.mesh = BoxMesh.new()
    cube.material_override = material
    cube.scale = Vector3.ONE * 1.7
    return cube


func check_frame(frame: int, image: Image) -> bool:
    if image == null or image.get_size() != SIZE:
        printerr("Invalid viewport image at frame ", frame)
        return false
    # Check the colored band as well as the center so that a solid green
    # material cannot pass when the texture upload or sampling is broken.
    var red := 0
    for y in range(0, SIZE.y, 4):
        for x in range(0, SIZE.x, 4):
            var color := image.get_pixel(x, y)
            if color.r > 0.6 and color.b < 0.25 and color.g < 0.25:
                red += 1
    var bg := image.get_pixel(1, 1)
    var center := image.get_pixel(SIZE.x / 2, SIZE.y / 2)
    print("Frame ", frame, " background=", bg, " center=", center, " band=", red)
    return bg.b > 0.45 and bg.r < 0.25 and center.g > 0.6 and center.b < 0.25 and red >= 8


func _ready() -> void:
    var world := WorldEnvironment.new()
    world.environment = Environment.new()
    world.environment.background_mode = Environment.BG_COLOR
    world.environment.background_color = Color(0.1, 0.2, 0.7)
    add_child(world)
    var camera := Camera3D.new()
    camera.position.z = 3.5
    add_child(camera)
    camera.current = true
    var cube := make_cube()
    add_child(cube)
    var backend := RenderingServer.get_current_rendering_driver_name()
    print("Renderer ", backend, " on ", RenderingServer.get_video_adapter_name())
    var previous := PackedByteArray()
    var compatibility := RenderingServer.get_current_rendering_method() == "gl_compatibility"
    var expected := "opengl3" if compatibility else "vulkan"
    if "--expect-d3d12" in OS.get_cmdline_user_args():
        expected = "d3d12"
    var good := backend == expected
    if not good:
        printerr("Expected ", expected, ", got ", backend)
    for frame in range(12):
        cube.rotation = Vector3(0.06, frame * 0.035, 0.07)
        await RenderingServer.frame_post_draw
        if frame % 4 == 3:
            var image := get_viewport().get_texture().get_image()
            if not check_frame(frame, image):
                good = false
                break
            var pixels := image.get_data()
            if previous == pixels:
                printerr("Unchanged frame ", frame)
                good = false
                break
            previous = pixels
    var label := "GODOT_OPENGL" if expected == "opengl3" else "GODOT_" + expected.to_upper()
    print(label, "_OK" if good else "_FAILED")
    get_tree().quit(0 if good else 1)
