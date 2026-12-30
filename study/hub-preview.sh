#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Synthetic Hub data only. The View, Canvas, card art and fonts are Lumo's.
# In project_step, run this once, then from the step directory:
# ./hub-preview hub.ppm '1:09 AM' Open
set -euo pipefail
tv=$(cd "$(dirname "$0")/../../lumo-tv" && pwd -P)
cd "${TMPDIR:?}"
[[ $PWD == /var/tmp/project-step.* && -O . && $(pwd -P) == "$PWD" ]]
work=$(mktemp -d "$PWD/hub-preview.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
cp -a --reflink=auto "$tv"/{base,start,line} .
export CARGO_TARGET_DIR="$work/target"
unset CARGO_BUILD_TARGET
cat >>base/src/view/hub.rs <<'RUST'

// Scratch constructor for Base's private Hub fields, following view/tests/hub.rs.
impl Hub {
    pub fn desktop_preview(clock: &str, status: &str) -> Self {
        let row = |id:&str, title:&str, target:&str, summary:&str, help:&str| Item {
            id:id.into(), title:title.into(), help:help.into(), obstacle:String::new(),
            value:Kind::Page {id:target.into(),summary:summary.into()},
            art:String::new(), progress:None,
        };
        let rows = vec![
            row("tv.player","Lumo Player","tv.player","Ready","Films, series and music"),
            row("app.desktop","Desktop","run.desktop",status,"Open files and write notes"),
            row("store","App Store","store","","Get and update apps"),
            row("inputs","Inputs","devices","","Switch devices"),
            row("settings","Settings","tools","","Arrange cards and manage apps."),
        ];
        Hub {
            web:None, player:None, photo:None, ticket:1, covered:false, film:false,
            pending:false, name:lumo_line::hub::ROOT.into(), depth:1, focus:Some(1),
            page:Content { title:"Apps and inputs".into(), about:String::new(),
                           summary:String::new(), rows },
            clock:clock.into(), art:None, covers:Vec::new(),
        }
    }
}
RUST
cat >base/examples/desktop_preview.rs <<'RUST'
use lumo_base::{WIDTH,HEIGHT,canvas::Canvas,view::{View,Scene,Hub}};
use std::io::Write;
use std::path::Path;
use std::time::{Duration,Instant};

fn valid_clock(clock: &str) -> bool {
    let (time, hours) = match clock.split_once(' ') {
        Some((time, "AM" | "PM")) => (time, 1..=12),
        Some(_) => return false,
        None => (clock, 0..=23),
    };
    let Some((h, m)) = time.split_once(':') else { return false };
    h.len() <= 2 && m.len() == 2 && h.bytes().chain(m.bytes()).all(|b| b.is_ascii_digit())
        && h.parse::<u8>().is_ok_and(|n| hours.contains(&n))
        && m.parse::<u8>().is_ok_and(|n| n < 60)
}

fn main() {
    let args: Vec<_> = std::env::args().collect();
    if args.len() != 4 || !valid_clock(&args[2]) || !matches!(args[3].as_str(), "Open" | "Ready" | "Question" | "Web" | "Update" | "Eco") {
        eprintln!("Usage: hub-preview OUTFILE '1:09 AM' Open|Ready|Question|Web|Update|Eco");
        std::process::exit(2);
    }
    let scratch = std::env::current_exe().unwrap();
    let output = std::env::current_dir().unwrap().join(Path::new(&args[1]));
    assert!(output.parent().unwrap().canonicalize().unwrap().starts_with(scratch.parent().unwrap()));
    assert_eq!((WIDTH,HEIGHT),(1920,1080));
    let mut scene=Scene::default();
    let help=match args[3].as_str(){
        "Question"=>"Lumo Player needs the memory.",
        "Web"=>"A web app needs the memory.",
        "Update"=>"An update is waiting.",
        "Eco"=>"The TV is about to turn off.",
        _=>""
    };
    let question=!help.is_empty();
    scene.hub=Some(Box::new(Hub::desktop_preview(&args[2], if question {"Open"} else {&args[3]})));
    if question{
        use lumo_base::view::{Page,Row,Value};
        scene.page=Some(Page{title:"Desktop".into(),about:"Desktop has unsaved changes.".into(),
        clock:args[2].clone(),focus:Some(0),help:help.into(),
        rows:["Open Desktop","Close Anyway"].into_iter().map(|name|
            Row{title:name.into(),works:true,value:Value::Action}).collect(),..Default::default()});
    }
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
    std::fs::File::create_new(output).unwrap().write_all(&ppm).unwrap();
}
RUST
cargo build --locked --offline --quiet -j 4 --manifest-path base/Cargo.toml \
    --example desktop_preview
mv -T "$CARGO_TARGET_DIR/debug/examples/desktop_preview" "$TMPDIR/hub-preview"
