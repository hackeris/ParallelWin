//! Offscreen GPU-generated draws. All paths run the same compute shader
//! before drawing; only the render pass commands differ. No CPU count read.
use super::read_words;
use std::time::Instant;
use wgpu::*;

const WIDTH: u32 = 128;
const HEIGHT: u32 = 64;
const DRAW_COUNT: u32 = 512;
const BASE: u64 = 256;
const INDEXED_BASE: u64 = BASE + 16 * DRAW_COUNT as u64;

const COMPUTE: &str = r#"
@group(0) @binding(0) var<storage,read_write> args:array<u32>;
@group(0) @binding(1) var<storage,read_write> counts:array<u32>;

@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) gid:vec3<u32>) {
    let i=gid.x;
    let normal=64u+i*4u;
    let indexed=64u+512u*4u+i*5u;
    args[normal]=6u;
    args[normal+1u]=1u;
    args[normal+2u]=6u*i;
    args[normal+3u]=0u;
    args[indexed]=6u;
    args[indexed+1u]=1u;
    args[indexed+2u]=0u;
    args[indexed+3u]=6u*i;
    args[indexed+4u]=0u;
    if i==0u {
        counts[1u]=0u;
        counts[3u]=383u;
        counts[7u]=512u;
    }
}
"#;
const GRAPHICS: &str = r#"
struct Output {
    @builtin(position) position:vec4<f32>,
    @location(0) @interpolate(flat) sprite:u32,
};

@vertex fn vs(@builtin(vertex_index) vertex:u32)->Output {
    let corners=array<vec2<u32>,6>(vec2(0u,0u),vec2(1u,0u),vec2(0u,1u),
                                   vec2(0u,1u),vec2(1u,0u),vec2(1u,1u));
    let sprite=vertex/6u;
    let p=vec2(sprite%32u,sprite/32u)+corners[vertex%6u];
    let clip=vec2<f32>(p)*vec2(1.0/16.0,-1.0/8.0)+vec2(-1.0,1.0);
    return Output(vec4(clip,0.0,1.0),sprite);
}

@fragment fn fs(in:Output)->@location(0) vec4<f32> {
    let i=in.sprite;
    return vec4<f32>(vec4(i%32u+11u,i/32u+17u,(i*7u+33u)%256u,255u))/255.0;
}
"#;
#[derive(Clone, Copy, Debug)]
enum Draw {
    Direct,
    Indirect,
    KnownCount,
    GpuCount,
    IndexedCount,
}

pub fn run(adapter: &Adapter) -> Result<(), String> {
    if !adapter
        .features()
        .contains(Features::MULTI_DRAW_INDIRECT_COUNT)
    {
        return Err("MULTI_DRAW_INDIRECT_COUNT unavailable".into());
    }
    let desc = DeviceDescriptor {
        label: Some("GPU draw count test"),
        required_features: Features::MULTI_DRAW_INDIRECT_COUNT,
        required_limits: Limits::downlevel_defaults().using_alignment(adapter.limits()),
        ..Default::default()
    };
    let (device, queue) =
        pollster::block_on(adapter.request_device(&desc)).map_err(|e| format!("device: {e:?}"))?;
    let shader = |src: &'static str| {
        device.create_shader_module(ShaderModuleDescriptor {
            label: None,
            source: ShaderSource::Wgsl(src.into()),
        })
    };
    let buffer = |size, usage| {
        device.create_buffer(&BufferDescriptor {
            label: None,
            size,
            usage,
            mapped_at_creation: false,
        })
    };
    let compute = device.create_compute_pipeline(&ComputePipelineDescriptor {
        label: None,
        layout: None,
        module: &shader(COMPUTE),
        entry_point: Some("main"),
        compilation_options: Default::default(),
        cache: None,
    });
    let usage = BufferUsages::STORAGE | BufferUsages::INDIRECT;
    let args = buffer(INDEXED_BASE + 20 * u64::from(DRAW_COUNT), usage);
    let counts = buffer(32, usage);
    let indices = buffer(12, BufferUsages::INDEX | BufferUsages::COPY_DST);
    queue.write_buffer(&indices, 0, &[0, 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0]);
    let group = device.create_bind_group(&BindGroupDescriptor {
        label: None,
        layout: &compute.get_bind_group_layout(0),
        entries: &[
            BindGroupEntry {
                binding: 0,
                resource: args.as_entire_binding(),
            },
            BindGroupEntry {
                binding: 1,
                resource: counts.as_entire_binding(),
            },
        ],
    });
    let size = Extent3d {
        width: WIDTH,
        height: HEIGHT,
        depth_or_array_layers: 1,
    };
    let format = TextureFormat::Rgba8Unorm;
    let image = device.create_texture(&TextureDescriptor {
        label: None,
        size,
        mip_level_count: 1,
        sample_count: 1,
        dimension: TextureDimension::D2,
        format,
        usage: TextureUsages::RENDER_ATTACHMENT | TextureUsages::COPY_SRC,
        texture_binding_view_dimension: None,
        view_formats: &[],
    });
    let target = image.create_view(&Default::default());
    let output = buffer(
        u64::from(WIDTH * HEIGHT * 4),
        BufferUsages::MAP_READ | BufferUsages::COPY_DST,
    );
    let module = shader(GRAPHICS);
    let pipeline = device.create_render_pipeline(&RenderPipelineDescriptor {
        label: None,
        layout: None,
        vertex: VertexState {
            module: &module,
            entry_point: Some("vs"),
            compilation_options: Default::default(),
            buffers: &[],
        },
        primitive: Default::default(),
        depth_stencil: None,
        multisample: Default::default(),
        fragment: Some(FragmentState {
            module: &module,
            entry_point: Some("fs"),
            compilation_options: Default::default(),
            targets: &[Some(ColorTargetState {
                format,
                blend: None,
                write_mask: ColorWrites::ALL,
            })],
        }),
        multiview_mask: None,
        cache: None,
    });
    let frame = |path: Draw, slot: u64, limit: u32, verify: bool| -> Result<[f64; 4], String> {
        let start = Instant::now();
        let mut cmd = device.create_command_encoder(&Default::default());
        {
            let mut pass = cmd.begin_compute_pass(&Default::default());
            pass.set_pipeline(&compute);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(DRAW_COUNT / 64, 1, 1);
        }
        {
            let mut pass = cmd.begin_render_pass(&RenderPassDescriptor {
                color_attachments: &[Some(RenderPassColorAttachment {
                    view: &target,
                    depth_slice: None,
                    resolve_target: None,
                    ops: Operations {
                        load: LoadOp::Clear(Color::BLACK),
                        store: StoreOp::Store,
                    },
                })],
                ..Default::default()
            });
            pass.set_pipeline(&pipeline);
            match path {
                Draw::Direct => {
                    for i in 0..limit {
                        pass.draw(i * 6..i * 6 + 6, 0..1);
                    }
                }
                Draw::Indirect => {
                    for i in 0..limit {
                        pass.draw_indirect(&args, BASE + u64::from(i) * 16);
                    }
                }
                Draw::KnownCount => pass.multi_draw_indirect(&args, BASE, limit),
                Draw::GpuCount => {
                    pass.multi_draw_indirect_count(&args, BASE, &counts, slot * 4, limit)
                }
                Draw::IndexedCount => {
                    pass.set_index_buffer(indices.slice(..), IndexFormat::Uint16);
                    pass.multi_draw_indexed_indirect_count(
                        &args,
                        INDEXED_BASE,
                        &counts,
                        slot * 4,
                        limit,
                    );
                }
            }
        }
        if verify {
            cmd.copy_texture_to_buffer(
                image.as_image_copy(),
                TexelCopyBufferInfo {
                    buffer: &output,
                    layout: TexelCopyBufferLayout {
                        offset: 0,
                        bytes_per_row: Some(WIDTH * 4),
                        rows_per_image: Some(HEIGHT),
                    },
                },
                size,
            );
        }
        let commands = cmd.finish();
        let encoded = Instant::now();
        queue.submit([commands]);
        let submitted = Instant::now();
        device
            .poll(PollType::wait_indefinitely())
            .map_err(|e| format!("poll: {e:?}"))?;
        let done = Instant::now();
        if verify {
            let expected_count = match slot {
                1 => 0,
                3 => 383,
                7 => DRAW_COUNT,
                _ => unreachable!(),
            }
            .min(limit);
            for (i, actual) in read_words(&device, output.slice(..))?
                .into_iter()
                .enumerate()
            {
                let index = i as u32;
                let cell = (index / WIDTH / 4) * 32 + index % WIDTH / 4;
                let expected = if cell < expected_count {
                    0xff000000
                        | (((cell * 7 + 33) % 256) << 16)
                        | ((cell / 32 + 17) << 8)
                        | (cell % 32 + 11)
                } else {
                    0xff000000
                };
                if expected != actual {
                    return Err(format!("{path:?} {slot}/{limit} pixel {i} expected {expected:08x} got {actual:08x}"));
                }
            }
            output.unmap();
        }
        Ok([
            encoded - start,
            submitted - encoded,
            done - submitted,
            done - start,
        ]
        .map(|d| d.as_secs_f64() * 1000.0))
    };
    let paths = [
        Draw::Direct,
        Draw::Indirect,
        Draw::KnownCount,
        Draw::GpuCount,
        Draw::IndexedCount,
    ];
    for path in paths {
        frame(path, 7, DRAW_COUNT, true)?;
    }
    for path in [Draw::GpuCount, Draw::IndexedCount] {
        for (slot, limit) in [(1, DRAW_COUNT), (3, DRAW_COUNT), (7, 197)] {
            frame(path, slot, limit, true)?;
        }
    }
    eprintln!("WGPU indirect verified 11 passes, 90112 pixels, 0 mismatches");
    // No transfer or readback in timed frames. Rotate the order so the
    // same path does not always go first. Wait on each frame individually.
    const ROUNDS: usize = 10;
    let mut times = [[[0.0; 4]; ROUNDS]; 5];
    for i in 0..ROUNDS {
        for j in 0..paths.len() {
            let k = (j + i) % paths.len();
            times[k][i] = frame(paths[k], 7, DRAW_COUNT, false)?;
        }
    }
    for (path, rows) in paths.into_iter().zip(times) {
        let median = |col: usize| {
            let mut samples = rows.map(|row| row[col]);
            samples.sort_by(f64::total_cmp);
            (samples[ROUNDS / 2 - 1] + samples[ROUNDS / 2]) * 0.5
        };
        eprintln!("WGPU {path:?} 512 draws {ROUNDS} frames median_ms encode={:.3} submit={:.3} wait={:.3} total={:.3}",
                   median(0),median(1),median(2),median(3));
    }
    Ok(())
}
