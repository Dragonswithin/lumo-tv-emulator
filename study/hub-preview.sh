#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Synthetic Hub data only. The View, Canvas, card art and fonts are Lumo's.
# Run inside project_step. Output stays in that private step as hub.ppm.
set -euo pipefail
tv=$(cd "$(dirname "$0")/../../lumo-tv" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && $(pwd -P) == "$PWD" && ! -e hub.ppm ]]
work=$(mktemp -d "$PWD/hub-preview.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
cp -a --reflink=auto "$tv"/{base,start,line} .
export CARGO_TARGET_DIR="$work/target"
unset CARGO_BUILD_TARGET
cat >>base/src/view/hub.rs <<'RUST'

// Scratch constructor for Base's private Hub fields, following view/tests/hub.rs.
impl Hub {
    pub fn desktop_preview() -> Self {
        let row = |id:&str, title:&str, target:&str, summary:&str, help:&str| Item {
            id:id.into(), title:title.into(), help:help.into(), obstacle:String::new(),
            value:Kind::Page {id:target.into(),summary:summary.into()},
            art:String::new(), progress:None,
        };
        let rows = vec![
            row("tv.player","Lumo Player","tv.player","Ready","Films, series and music"),
            row("app.desktop","Desktop","run.desktop","Ready","Open files and write notes"),
            row("store","App Store","store","","Get and update apps"),
            row("inputs","Inputs","devices","","Switch devices"),
            row("settings","Settings","tools","","Arrange cards and manage apps."),
        ];
        Hub {
            web:None, player:None, photo:None, ticket:1, covered:false, film:false,
            pending:false, name:lumo_line::hub::ROOT.into(), depth:1, focus:Some(1),
            page:Content { title:"Apps and inputs".into(), about:String::new(),
                           summary:String::new(), rows },
            clock:"8:15 PM".into(), art:None, covers:Vec::new(),
        }
    }
}
RUST
cat >base/examples/desktop_preview.rs <<'RUST'
use lumo_base::{WIDTH,HEIGHT,canvas::Canvas,view::{View,Scene,Hub}};
use std::time::{Duration,Instant};
fn main() {
    assert_eq!((WIDTH,HEIGHT),(1920,1080));
    let mut scene=Scene::default();
    scene.hub=Some(Box::new(Hub::desktop_preview()));
    let (mut view,mut canvas)=(View::new(),Canvas::new());
    let start=Instant::now();
    for t in (0..1000).step_by(16) {
        view.draw(&mut canvas,&scene,start+Duration::from_millis(t));
    }
    let mut ppm=b"P6\n1920 1080\n255\n".to_vec();
    for pixel in canvas.pixels() {
        // Same straight alpha over black as base/examples/look.rs.
        for shift in [16,8,0] {
            ppm.push((((pixel>>shift)&255)*(pixel>>24)/255) as u8);
        }
    }
    assert_eq!(ppm.len(),17+3*WIDTH*HEIGHT);
    std::fs::write(std::env::args_os().nth(1).unwrap(),ppm).unwrap();
}
RUST
cargo run --locked --offline --quiet -j 4 --manifest-path base/Cargo.toml \
    --example desktop_preview -- "$work/hub.ppm"
mv "$work/hub.ppm" "$TMPDIR/hub.ppm"
