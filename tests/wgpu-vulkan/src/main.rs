//! Offscreen WebGPU test through the system Vulkan loader. Only the Vulkan
//! backend is linked. Do not select a different graphics API on failure.

use std::sync::mpsc;
use wgpu::*;
mod indirect;

struct Logger;
impl log::Log for Logger {
    fn enabled(&self, m: &log::Metadata) -> bool {
        m.level() <= log::Level::Info
    }
    fn log(&self, r: &log::Record) {
        if self.enabled(r.metadata()) {
            eprintln!("{}: {}", r.level(), r.args())
        }
    }
    fn flush(&self) {}
}

fn read_words(device: &Device, range: BufferSlice<'_>) -> Result<Vec<u32>, String> {
    let (tx, rx) = mpsc::channel();
    range.map_async(MapMode::Read, move |result| {
        let _ = tx.send(result);
    });
    device
        .poll(PollType::wait_indefinitely())
        .map_err(|e| format!("device poll: {e:?}"))?;
    rx.recv()
        .map_err(|e| e.to_string())?
        .map_err(|e| format!("map: {e:?}"))?;
    let data = range
        .get_mapped_range()
        .map_err(|e| format!("mapped range: {e:?}"))?;
    Ok(data
        .chunks_exact(4)
        .map(|bytes| u32::from_le_bytes(bytes.try_into().unwrap()))
        .collect())
}

fn test() -> Result<(), String> {
    let mode = match std::env::args().skip(1).collect::<Vec<_>>().as_slice() {
        [] => String::new(),
        [arg] if matches!(arg.as_str(), "--multiview" | "--draw-count") => arg.clone(),
        _ => return Err("usage: wgpu-vulkan [--multiview | --draw-count]".into()),
    };
    let _ = log::set_logger(&Logger);
    log::set_max_level(log::LevelFilter::Info);
    let instance = Instance::new(InstanceDescriptor {
        backends: Backends::VULKAN,
        flags: InstanceFlags::empty(),
        ..InstanceDescriptor::new_without_display_handle()
    });
    let adapter = pollster::block_on(instance.enumerate_adapters(Backends::VULKAN))
        .into_iter()
        .next()
        .ok_or("no adapter")?;
    eprintln!(
        "WGPU adapter {:?}, backend {:?}, storage buffers {}, max texture {}",
        adapter.get_info().name,
        adapter.get_info().backend,
        adapter.limits().max_storage_buffers_per_shader_stage,
        adapter.limits().max_texture_dimension_2d
    );
    if mode == "--draw-count" {
        return indirect::run(&adapter);
    }
    let multiview = mode == "--multiview";
    let down = adapter.get_downlevel_capabilities();
    eprintln!(
        "WGPU SURFACE_VIEW_FORMATS {}",
        down.flags.contains(DownlevelFlags::SURFACE_VIEW_FORMATS)
    );
    if !down.flags.contains(DownlevelFlags::SURFACE_VIEW_FORMATS) {
        return Err("no mutable surface format".into());
    }
    eprintln!(
        "WGPU vertex {} fragment {}",
        adapter
            .features()
            .contains(Features::VERTEX_WRITABLE_STORAGE),
        down.flags
            .contains(DownlevelFlags::FRAGMENT_WRITABLE_STORAGE)
    );
    if !down
        .flags
        .contains(DownlevelFlags::FRAGMENT_WRITABLE_STORAGE)
    {
        return Err("no fragment writes".into());
    }
    eprintln!(
        "WGPU shader I16 {} F16 {}",
        adapter.features().contains(Features::SHADER_I16),
        adapter.features().contains(Features::SHADER_F16)
    );
    // Exercise the optional shader feature chain when advertised. The
    // kernels only require integer operations and writable fragment storage.
    let mut required_features = adapter.features() & (Features::SHADER_I16 | Features::SHADER_F16);
    let mut required_limits = Limits::downlevel_defaults().using_alignment(adapter.limits());
    if multiview {
        if !adapter.features().contains(Features::MULTIVIEW)
            || adapter.limits().max_multiview_view_count < 2
        {
            return Err("multiview with two views is unavailable".into());
        }
        required_features |= Features::MULTIVIEW;
        required_limits.max_multiview_view_count = 2;
    }
    let request = DeviceDescriptor {
        label: Some("pntvk"),
        required_features,
        required_limits,
        ..Default::default()
    };
    let (d, q) = pollster::block_on(adapter.request_device(&request))
        .map_err(|e| format!("device: {e:?}"))?;
    eprintln!("WGPU device ok");
    // A storage buffer written by compute is mapped for verification and
    // then sampled by the fragment stage in a separate submission.
    const SHADER: &str = r#"
@group(0) @binding(0) var<storage,read_write> output: array<u32>;
@compute @workgroup_size(8) fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    output[id.x] = id.x * 13u + 37u + arrayLength(&output);
}
"#;
    let m = d.create_shader_module(ShaderModuleDescriptor {
        label: None,
        source: ShaderSource::Wgsl(SHADER.into()),
    });
    let p = d.create_compute_pipeline(&ComputePipelineDescriptor {
        layout: None,
        module: &m,
        entry_point: Some("main"),
        compilation_options: Default::default(),
        cache: None,
        label: None,
    });
    let storage = d.create_buffer(&BufferDescriptor {
        size: 4096,
        usage: BufferUsages::STORAGE | BufferUsages::COPY_SRC,
        label: None,
        mapped_at_creation: false,
    });
    let output = d.create_buffer(&BufferDescriptor {
        size: 4096,
        usage: BufferUsages::MAP_READ | BufferUsages::COPY_DST,
        label: None,
        mapped_at_creation: false,
    });
    let bindings = d.create_bind_group(&BindGroupDescriptor {
        label: None,
        layout: &p.get_bind_group_layout(0),
        entries: &[BindGroupEntry {
            binding: 0,
            resource: storage.as_entire_binding(),
        }],
    });
    let mut cmd = d.create_command_encoder(&Default::default());
    {
        let mut pass = cmd.begin_compute_pass(&Default::default());
        pass.set_pipeline(&p);
        pass.set_bind_group(0, &bindings, &[]);
        pass.dispatch_workgroups(128, 1, 1);
    }
    cmd.copy_buffer_to_buffer(&storage, 0, &output, 0, 4096);
    q.submit([cmd.finish()]);
    for (i, value) in read_words(&d, output.slice(..))?.into_iter().enumerate() {
        let expected = i as u32 * 13 + 37 + 1024;
        if value != expected {
            return Err(format!(
                "compute {i}: got {value:08x}, expected {expected:08x}"
            ));
        }
    }
    output.unmap();
    eprintln!("WGPU v31.0.1 WGSL storage 1024 results, 0 mismatches");
    // Render to a linear view of an sRGB texture. Check both the color
    // attachment and the independent fragment storage writes.
    const VERTEX: &str = r#"
@group(0) @binding(0) var<storage,read> pixels: array<u32>;
@group(0) @binding(1) var<storage,read_write> counts:array<u32>;
@vertex fn vs(@builtin(vertex_index) idx:u32) -> @builtin(position) vec4<f32>{
    let x=f32((idx << 1u)&2u); let y=f32(idx&2u);
    return vec4(x*2.0-1.0,y*2.0-1.0,0.0,1.0);
}
"#;
    const ONE_VIEW: &str = r#"
@fragment fn fs(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32>{
    let x=u32(position.x);
    let y=u32(position.y);
    if y==0u {counts[x]=x*9u+44u;}
    if x==0u && y==1u {counts[64u]=4096u;}
    let v=pixels[(x+y*64u)%arrayLength(&pixels)];
    return vec4<f32>(f32(v & 255u),f32((v>>8u)&255u),f32(y),255.0)/255.0;
}
"#;
    // Distinct storage addresses avoid a race between the two views.
    // Use the blue channel to check which layer received each fragment.
    const TWO_VIEWS: &str = r#"
@fragment fn fs(@builtin(position) position:vec4<f32>, @builtin(view_index) view:u32)->@location(0) vec4<f32>{
    let x=u32(position.x);
    let y=u32(position.y);
    if y==0u {counts[x+view*65u]=x*9u+44u+view*9u;}
    if x==0u && y==1u {counts[64u+view*65u]=4096u+view;}
    let v=pixels[(x+y*64u)%arrayLength(&pixels)];
    return vec4<f32>(f32(v & 255u),f32((v>>8u)&255u),f32(y+64u*view),255.0)/255.0;
}
"#;
    let fragment = if multiview { TWO_VIEWS } else { ONE_VIEW };
    let layers = if multiview { 2u32 } else { 1u32 };
    let multiview_mask = if multiview {
        std::num::NonZeroU32::new(3)
    } else {
        None
    };
    let graphics = d.create_shader_module(ShaderModuleDescriptor {
        label: None,
        source: ShaderSource::Wgsl(format!("{VERTEX}{fragment}").into()),
    });
    let format = TextureFormat::Rgba8Unorm;
    let size = Extent3d {
        width: 64,
        height: 64,
        depth_or_array_layers: layers,
    };
    let texture = d.create_texture(&TextureDescriptor {
        label: None,
        size,
        mip_level_count: 1,
        sample_count: 1,
        dimension: TextureDimension::D2,
        format: TextureFormat::Rgba8UnormSrgb,
        usage: TextureUsages::RENDER_ATTACHMENT | TextureUsages::COPY_SRC,
        texture_binding_view_dimension: None,
        view_formats: &[TextureFormat::Rgba8Unorm],
    });
    let color = texture.create_view(&TextureViewDescriptor {
        format: Some(format),
        dimension: multiview.then_some(TextureViewDimension::D2Array),
        ..Default::default()
    });
    let pipeline = d.create_render_pipeline(&RenderPipelineDescriptor {
        label: None,
        layout: None,
        vertex: VertexState {
            module: &graphics,
            entry_point: Some("vs"),
            compilation_options: Default::default(),
            buffers: &[],
        },
        primitive: Default::default(),
        depth_stencil: None,
        multisample: Default::default(),
        fragment: Some(FragmentState {
            module: &graphics,
            entry_point: Some("fs"),
            compilation_options: Default::default(),
            targets: &[Some(ColorTargetState {
                format,
                blend: None,
                write_mask: ColorWrites::ALL,
            })],
        }),
        multiview_mask,
        cache: None,
    });
    let readback = d.create_buffer(&BufferDescriptor {
        size: u64::from(layers) * 16384,
        usage: BufferUsages::MAP_READ | BufferUsages::COPY_DST,
        label: None,
        mapped_at_creation: false,
    });
    let count_bytes = u64::from(layers) * 260;
    let counts = d.create_buffer(&BufferDescriptor {
        size: count_bytes,
        usage: BufferUsages::STORAGE | BufferUsages::COPY_SRC,
        label: None,
        mapped_at_creation: false,
    });
    let group = d.create_bind_group(&BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[
            BindGroupEntry {
                binding: 0,
                resource: storage.as_entire_binding(),
            },
            BindGroupEntry {
                binding: 1,
                resource: counts.as_entire_binding(),
            },
        ],
    });
    let mut draw = d.create_command_encoder(&Default::default());
    {
        let mut pass = draw.begin_render_pass(&RenderPassDescriptor {
            multiview_mask,
            color_attachments: &[Some(RenderPassColorAttachment {
                view: &color,
                depth_slice: None,
                resolve_target: None,
                ops: Operations {
                    load: LoadOp::Clear(Color::RED),
                    store: StoreOp::Store,
                },
            })],
            ..Default::default()
        });
        pass.set_pipeline(&pipeline);
        pass.set_bind_group(0, &group, &[]);
        pass.draw(0..3, 0..1);
    }
    draw.copy_texture_to_buffer(
        texture.as_image_copy(),
        TexelCopyBufferInfo {
            buffer: &readback,
            layout: TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(256),
                rows_per_image: Some(64),
            },
        },
        size,
    );
    draw.copy_buffer_to_buffer(&counts, 0, &output, 0, count_bytes);
    q.submit([draw.finish()]);
    for (i, value) in read_words(&d, readback.slice(..))?.into_iter().enumerate() {
        let expected = 0xff000000 | ((i as u32 / 64) << 16) | ((i as u32 % 1024) * 13 + 37 + 1024);
        if value != expected {
            return Err(format!(
                "pixel {i}: got {value:08x}, expected {expected:08x}"
            ));
        }
    }
    readback.unmap();
    for (i, value) in read_words(&d, output.slice(0..count_bytes))?
        .into_iter()
        .enumerate()
    {
        let view = i as u32 / 65;
        let column = i as u32 % 65;
        let expected = if column == 64 {
            4096 + view
        } else {
            (column + view) * 9 + 44
        };
        if value != expected {
            return Err(format!(
                "fragment {i}: got {value:08x}, expected {expected:08x}"
            ));
        }
    }
    output.unmap();
    if multiview {
        eprintln!("WGPU v31.0.1 WGSL multiview fragment storage 128 columns and sentinels OK");
        eprintln!("WGPU v31.0.1 WGSL multiview render 8192 pixels, 0 mismatches");
    } else {
        eprintln!("WGPU v31.0.1 WGSL fragment storage 64 columns and sentinel OK");
        eprintln!("WGPU v31.0.1 WGSL storage render 4096 pixels, 0 mismatches");
    }
    Ok(())
}

fn main() {
    if let Err(error) = test() {
        eprintln!("WGPU FAIL {error}");
        std::process::exit(1);
    }
}
