// SPDX-License-Identifier: GPL-2.0-or-later
use super::*;
use std::os::unix::fs::FileExt;

fn path() -> PathBuf {
    let path = env::temp_dir();
    assert!(path.starts_with("/var/tmp"));
    path
}

#[test]
fn opaque_shared_output_and_short_source() -> Result<()> {
    let dir = path();
    let source = Source::new(&dir, 1, 1920, 1080, 7688)?;
    let mut layer = Layer::new(&dir)?;
    source
        .file
        .write_all_at(&0x00224488u32.to_ne_bytes(), 7688 + 8)?;
    layer.paint(&source, &[], false, true)?;
    let frame = layer.view(&source);
    assert_eq!(frame.source, (WIDTH, HEIGHT));
    assert_eq!(
        frame.damage,
        &[Rect {
            x: 0,
            y: 0,
            width: 1920,
            height: 1080
        }]
    );
    assert_eq!(frame.pixels[1922], 0xff224488);
    let file = File::from(frame.fd.try_clone_to_owned()?);
    let mut bytes = [0; 4];
    file.read_exact_at(&mut bytes, 1922 * 4)?;
    assert_eq!(u32::from_ne_bytes(bytes), 0xff224488);
    assert_eq!(file.metadata()?.len(), FRAME_BYTES as u64);
    assert_eq!(file.metadata()?.nlink(), 0);
    assert!(file.write_all_at(&[0], 0).is_err());
    source.file.set_len(10)?;
    let e = layer.paint(&source, &[], false, true).unwrap_err();
    assert_eq!(e.kind(), io::ErrorKind::UnexpectedEof);
    Ok(())
}

#[test]
fn scaled_damage_is_phase_correct_on_odd_and_even_edges() -> Result<()> {
    let dir = path();
    let source = Source::new(&dir, 0x34324258, 1280, 720, 5120)?;
    let mut layer = Layer::new(&dir)?;
    layer.paint(&source, &[], false, true)?;
    for y in 0..4 {
        for x in 0..4 {
            let color = 0x321001u32 + x + 10 * y;
            source
                .file
                .write_all_at(&color.to_ne_bytes(), u64::from((719 - y) * 5120 + x * 4))?;
        }
    }
    let damage = [Rect {
        x: 1,
        y: 1,
        width: 3,
        height: 3,
    }];
    layer.paint(&source, &damage, true, false)?;
    let frame = layer.view(&source);
    assert_eq!(
        frame.damage,
        &[Rect {
            x: 2,
            y: 2,
            width: 4,
            height: 4
        }]
    );
    for y in 0..7 {
        for x in 0..7 {
            let color = if (2..6).contains(&x) && (2..6).contains(&y) {
                0xff001032 | (((1 + x * 2 / 3 + 10 * (y * 2 / 3)) as u32) << 16)
            } else {
                0xff000000
            };
            assert_eq!(frame.pixels[y * 1920 + x], color, "{x} {y}");
        }
    }
    for x in [0, 1, 1276, 1277] {
        for width in 1..=3 {
            let one = [Rect {
                x,
                y: 0,
                width,
                height: 1,
            }];
            layer.paint(&source, &one, true, false)?;
            let out = layer.view(&source).damage[0];
            assert_eq!(out.x, (3 * x).div_ceil(2));
            assert_eq!(out.x + out.width, (3 * (x + width)).div_ceil(2));
        }
    }
    Ok(())
}

#[test]
fn invalid_layout_and_damage_are_rejected() -> Result<()> {
    let dir = path();
    for (fmt, w, h, stride) in [
        (2, 1280, 720, 5120),
        (1, 1280, 720, 5119),
        (1, 1920, 1088, 8192),
    ] {
        assert!(Source::new(&dir, fmt, w, h, stride).is_err());
    }
    let s = Source::new(&dir, 0, 1280, 720, 5120)?;
    let mut layer = Layer::new(&dir)?;
    for r in [
        Rect {
            x: u32::MAX,
            y: 0,
            width: 1,
            height: 1,
        },
        Rect {
            x: 1279,
            y: 0,
            width: 2,
            height: 1,
        },
        Rect {
            x: 3,
            y: 0,
            width: 0,
            height: 1,
        },
        Rect {
            x: 0,
            y: 719,
            width: 1,
            height: u32::MAX,
        },
    ] {
        assert!(layer.paint(&s, &[r], false, false).is_err());
    }
    Ok(())
}
