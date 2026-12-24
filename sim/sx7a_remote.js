/* SPDX-License-Identifier: GPL-2.0-or-later */
"use strict";

// Each icon is a single local SVG path. No URLs, downloads or fonts.
const paths = {
  apps: "M3 3h7v7H3zM14 3h7v7h-7zM3 14h7v7H3zM14 14h7v7h-7z",
  help: "M22 12a10 10 0 1 1-20 0a10 10 0 1 1 20 0M9 9a3 3 0 1 1 4 2.8q-1 .4-1 1.7M12 17v.1",
  gear: "M10 2h4l.7 2.7 2 .9 2.6-1.1 2.1 3.6-2.2 2 .1 3.7 2.1 2-2.1 3.6-2.6-1.1-2 .9L14 22h-4l-.7-2.8-2-.9-2.6 1.1-2.1-3.6 2.1-2 .1-3.7-2.2-2 2.1-3.6 2.6 1.1 2-.9zM16 12a4 4 0 1 1-8 0a4 4 0 1 1 8 0",
  power: "M12 2v9M6 6a9 9 0 1 0 12 0",
  display: "M3 4h18v13H3zM12 17v3M8 20h8",
  input: "M7 3h10v6l2 2v4l-3 2v4H8v-4l-3-2v-4l2-2zM10 6h4M8 17h8",
  louder: "M2 10v4h4l5 4V6l-5 4zM15 12h7M18.5 8.5v7",
  mute: "M2 10v4h4l5 4V6l-5 4zM16 9l5 6m0-6-5 6",
  softer: "M2 10v4h4l5 4V6l-5 4zM15 12h7",
  up: "m6 15 6-6 6 6", down: "m6 9 6 6 6-6",
  left: "m15 6-6 6 6 6", right: "m9 6 6 6-6 6",
  back: "M4 5v5h6M4 10a8.5 8.5 0 1 1 1.5 8",
  moon: "M20 15a9 9 0 0 1-11-11 9 9 0 1 0 11 11z",
  home: "m2 11 10-9 10 9M5 9v12h14V9",
  keyboard: "M2 5h20v14H2zM6 9h.1m3.9 0h.1m3.9 0h.1m3.9 0h.1M6 12h.1m3.9 0h.1m3.9 0h.1m3.9 0h.1M8 15h8",
  erase: "M9 5h13v14H9l-7-7zM12 9l6 6m0-6-6 6",
  rewind: "M2 12 11 5v14zM12 12l9-7v14z",
  forward: "M22 12 13 5v14zM12 12 3 5v14z",
  play: "M7 4v16l13-8z", pause: "M6 5v14h4V5zM14 5v14h4V5z", stop: "M5 5h14v14H5z",
  check: "m4 13 5 5L20 6", close: "m6 6 12 12m0-12L6 18",
  shift: "M9 21v-8H3l9-10 9 10h-6v8z", edit: "m4 15 12-12 5 5L9 20l-6 1zM13 6l5 5",
};
const filled = new Set(["apps","play","stop","pause","rewind","forward"]);
const $ = id => document.getElementById(id);
const elements = (selector, root = document) => Array.from(root.querySelectorAll(selector));
const make = (tag, cls, text) => {
  const n = document.createElement(tag);
  if (cls) n.className = cls;
  if (text !== undefined) n.textContent = text;
  return n;
};
function icon(name) {
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  const path = document.createElementNS(ns, "path");
  svg.setAttribute("viewBox", "0 0 24 24");
  svg.setAttribute("aria-hidden", "true");
  const fill = filled.has(name);
  path.setAttribute("d", paths[name]);
  path.setAttribute("stroke-linejoin", "round");
  path.setAttribute("stroke-linecap", "round");
  path.setAttribute("stroke-width", fill ? "0.7" : name === "power" ? "2.6" : "2.1");
  path.setAttribute("fill", fill || ["mute","softer","louder"].includes(name) ? "currentColor" : "none");
  path.setAttribute("stroke", "currentColor");
  svg.append(path);
  return svg;
}
function label(node, name) {
  node.setAttribute("aria-label", name);
  node.title = name;
  return node;
}
for (const n of elements("[data-icon]")) n.append(icon(n.dataset.icon));
for (const n of elements("button[aria-label]")) n.title = n.getAttribute("aria-label");
let bridge, config, prefs, names, state = {}, current = "", timer;
let isPlaying = false, held = null, saving = false;
function toast(msg) {
  clearTimeout(timer);
  $("toast").textContent = msg;
  $("toast").hidden = false;
  timer = setTimeout(() => $("toast").hidden = true, 3100);
}
function action(text, click, cls = "") {
  const b = make("button", cls, text);
  b.onclick = click;
  return b;
}
function command(text, key, cls = "") {
  const b = make("button", cls, text);
  b.dataset.key = key;
  return b;
}
function glyph(name, title, click) {
  const b = label(action("", click), title);
  b.append(icon(name));
  return b;
}
function block(title) {
  content.append(make("h2", "", title));
}
function note(message, cls = "") {
  content.append(make("p", cls, message));
}
function group(cls = "grid") {
  const node = make("div", cls);
  content.append(node);
  return node;
}
function link(text, page, subtitle) {
  const b = action("", () => openPage(page, current), "cell push");
  const span = make("span", "", text);
  if (subtitle) span.append(make("small", "", subtitle));
  b.append(span, icon("right"));
  content.append(b);
  return b;
}
function editor(title, value = "", limit = 24) {
  const node = label(make("input"), title);
  node.autocomplete = "off";
  node.spellcheck = false;
  node.maxLength = limit;
  node.placeholder = title;
  node.value = value;
  content.append(node);
  return node;
}

// Only saved shortcut labels enter the display as text. They are never commands.
const colors = {
  prime: ["#167bb3","PV"], netflix: ["#130e0f","N","#ff394b"], watchfree: ["#a64023","W+"],
  hulu: ["#102219","h","#55ef98"], pluto: ["#ffd851","P","#201809"], vudu: ["#286db2","V"],
  iheart: ["#c51636","iH"], crackle: ["#ffbe38","C","#1a1208"], xumo: ["#056153","X"],
  haystack: ["#37759b","H"], redbox: ["#a91d32","R"], disney: ["#16478a","D+"],
};
const title = key => prefs.names[key] || names[key];
const appKey = key => key in config.apps || ["home", "navhome", "livetv"].includes(key);
const hidden = key => prefs.hidden.includes(key) || (!prefs.apps && appKey(key));
const available = () => Object.keys(names).filter(key => !hidden(key));
function homeKey() {
  const key = prefs.apps ? prefs.home : prefs.homeInput;
  return hidden(key) ? (prefs.apps ? "home" : "") : key;
}
function logo(key) {
  const n = make("span","logo");
  if (colors[key]) {
    const [bg, letters, fg] = colors[key];
    n.textContent = letters;
    n.classList.add("app");
    n.style.background = bg;
    if (fg) n.style.color = fg;
  } else n.append(icon(key === "home" ? "apps" : "input"));
  return n;
}
function setPlay(playing) {
  isPlaying = playing;
  const b = $("play");
  b.dataset.key = playing ? "pause" : "play";
  b.replaceChildren(icon(b.dataset.key));
  label(b, playing ? "Pause" : "Play");
}
function drawPins() {
  $("channels").hidden = !prefs.channels;
  const buttons = [];
  for (const key of prefs.pins.filter(k => !hidden(k))) {
    const b = command("", key, "pin");
    label(b, title(key));
    const badge = make("span", "badge");
    badge.append(icon("display"));
    b.append(logo(key), make("span", "ellipsis", title(key)), badge);
    b.dataset.pin = key;
    buttons.push(b);
  }
  $("pins").replaceChildren(...buttons);
  const home = homeKey();
  $("home").dataset.key = home;
  if (home) delete $("home").dataset.open;
  else $("home").dataset.open = "home";
  label($("home"), home ? `Home · ${title(home)}` : "Choose Home input");
  update(state);
}
function save(change, after) {
  if (saving) return;
  const draft = JSON.parse(JSON.stringify(prefs));
  change(draft);
  saving = true;
  bridge.save(JSON.stringify(draft), ok => {
    saving = false;
    if (!ok) return toast("Couldn’t save this remote setting.");
    prefs = draft;
    drawPins();
    if (after) after();
  });
}
function flash(key) {
  for (const n of elements("[data-key]")) {
    if (n.dataset.key !== key || n.id === "stop") continue;
    n.classList.add("pressed");
    clearTimeout(n.removeFlash);
    n.removeFlash = setTimeout(() => n.classList.remove("pressed"), 220);
  }
  if (key === "play") setPlay(true);
  else if (isPlaying && (["pause", "back", "exit", "home", "stop"].includes(key) || key in config.apps)) {
    setPlay(false);
  }
}
function update(next) {
  if (isPlaying && next.input && next.input !== state.input) setPlay(false);
  state = next;
  document.body.classList.toggle("ready", !!state.ready);
  document.body.classList.toggle("active", !!state.busy);
  $("state").textContent = state.status || "Offline";
  $("source").textContent = state.input === "setup" ? "Setup" : state.input === "app" ? "Apps" :
    state.input === "component" && !prefs.names.component ? "COMP / AV" :
    state.input ? title(state.input) : state.wake ? "Standby" : "—";
  $("source").title = $("source").textContent;
  const reading = $("inputReading");
  if (reading) {
    reading.hidden = !state.input;
    const input = state.input in names ? title(state.input) : $("source").textContent;
    reading.textContent = [input, state.signal].filter(Boolean).join(" · ");
  }
  $("info").textContent = state.pendingPower ? "Waiting for standby…" :
    state.detail || state.signal || (state.wake ? "Lit buttons wake the TV" : "Lumo Remote");
  $("info").title = $("info").textContent;
  if (!state.ready) {
    release();
    if (current === "keyboard") closeSheet();
    if (isPlaying) setPlay(false);
  }
  const screen = $("screen");
  screen.dataset.key = state.screenOff ? "exit" : "screenoff";
  screen.classList.toggle("chosen", !!state.screenOff);
  label(screen, state.screenOff ? "Screen on" : "Screen off");
  if (state.holding) $("info").textContent = "Holding the key…";
  const level = state.audio?.level;
  $("volume").textContent = level ?? "–";
  $("level").style.height = `${level ?? 0}%`;
  const audioDetail = state.audio ? "Amplifier level " + level + (state.audio.muted ? " · Muted" : "") :
    "Waiting for the amplifier";
  label($("meter"), "TV menu · " + audioDetail);
  $("meter").classList.toggle("muted", !!state.audio?.muted);
  const mute = document.querySelector('[data-key="mute"]');
  mute.classList.toggle("chosen", !!state.audio?.muted);
  mute.setAttribute("aria-pressed", state.audio ? String(state.audio.muted) : "mixed");
  if (current === "keyboard") keyboardStatus();
  for (const b of elements("[data-key], [data-open='keyboard']")) {
    const key = b.dataset.key;
    const enabled = state.ready || (state.wake && config.wakeButtons.includes(key));
    b.disabled = !enabled || state.holding || (state.pendingPower && b === screen) ||
      (key === "power" && !state.power);
    if (key && key in config.inputs && b.id !== "home") {
      b.classList.toggle("chosen", key === state.input);
      if (b.dataset.pin) {
        const badge = b.querySelector(".badge");
        const mark = key === state.input ? "check" : "display";
        if (badge.dataset.icon !== mark) {
          badge.dataset.icon = mark;
          badge.replaceChildren(icon(mark));
        }
      }
    }
  }
}

// Local sheets share one Back action and never navigate the browser.
const pages = {};
let stack = [];
function openPage(page, from, scroll = 0) {
  if (!pages[page]) return;
  cancelDrag?.();
  release();
  if (from) stack.push([from, sheet.scrollTop]);
  else stack = [];
  current = page;
  face.hidden = true;
  sheet.hidden = false;
  content.replaceChildren();
  $("heading").textContent = pages[page][0];
  $("return").hidden = !stack.length;
  pages[page][1]();
  update(state);
  sheet.scrollTop = scroll;
}
function refresh() {
  const hold = stack;
  openPage(current, "", sheet.scrollTop);
  stack = hold;
  $("return").hidden = !stack.length;
}
function closeSheet() {
  cancelDrag?.();
  release();
  if (current === "keyboard") bridge.cancel();
  current = "";
  stack = [];
  content.replaceChildren();
  sheet.hidden = true;
  face.hidden = false;
  update(state);
}
function back() {
  if (!stack.length) return closeSheet();
  const [dest, pos] = stack.pop();
  const hold = stack;
  openPage(dest, "", pos);
  stack = hold;
  $("return").hidden = !stack.length;
}
$("return").onclick = back;
$("close").onclick = closeSheet;

function shortcut(key, options = {}) {
  const b = command("", key, "cell");
  const detail = make("span", "", title(key));
  if (title(key) !== names[key]) detail.append(make("small", "", names[key]));
  b.append(logo(key), detail);
  if (options.close) b.dataset.close = "true";
  return label(b, title(key));
}
pages.inputs = ["Current input", () => {
  const reading = make("p", "tip");
  reading.id = "inputReading";
  content.append(reading);
  const list = group("entries");
  for (const key of Object.keys(config.inputs).filter(key => !hidden(key))) {
    list.append(shortcut(key, {close: true}));
  }
  content.append(command("TV input list", "input"));
  link("Manage inputs", "ports", "Labels, visibility and Full UHD Color");
}];
pages.apps = ["Apps and shortcuts", () => {
  link("On the remote", "pins", "Rename, reorder or unpin");
  const home = homeKey();
  link(prefs.apps ? "Home button" : "Home input", "home", home ? title(home) : "Choose an input");
  const search = editor(prefs.apps ? "Search apps and inputs" : "Search inputs", "", 60);
  search.type = "search";
  const list = group("entries");
  function results() {
    list.replaceChildren();
    const needle = search.value.trim().toLowerCase();
    const keys = [...Object.keys(config.apps), ...Object.keys(config.inputs)];
    for (const key of keys) {
      if (hidden(key) || !`${names[key]} ${title(key)}`.toLowerCase().includes(needle)) continue;
      const row = make("div","row");
      const pinned = prefs.pins.includes(key);
      const pin = action(pinned ? "Unpin" : "Pin", () => save(p => {
        if (pinned) p.pins.splice(p.pins.indexOf(key), 1);
        else p.pins.push(key);
      }, results), pinned ? "pinned" : "");
      label(pin, `${pin.textContent} ${title(key)}`);
      pin.dataset.pinTarget = key;
      row.append(shortcut(key, {close: true}), pin);
      list.append(row);
    }
    if (!list.childElementCount) list.append(make("p","","No matching shortcuts"));
    update(state);
  }
  search.oninput = results;
  results();
  note(prefs.apps ? "These are the TV’s infrared shortcuts. App availability and playback depend on the firmware and connection."
                  : "App shortcuts are off. Turn them back on in Remote settings.");
}];
let editKey = "";
function rename(key) {
  editKey = key;
  openPage("rename", current);
}
pages.rename = ["Rename button", () => {
  note(`Original label · ${names[editKey]}`);
  const name = editor("Button name", prefs.names[editKey] || "");
  note("Shown on this PC. Clear to restore the original label.");
  function apply() {
    save(p => {
      if (name.value.trim()) p.names[editKey] = name.value.trim();
      else delete p.names[editKey];
    }, back);
  }
  name.onkeydown = event => { if (event.key === "Enter") apply(); };
  content.append(action("Save", apply, "primary"));
  name.focus();
  name.select();
}];
function movePin(from, to) {
  if (from !== to) save(p => p.pins.splice(to, 0, ...p.pins.splice(from, 1)), refresh);
}

// Preview the destination without moving the captured handle in the DOM.
// Only releasing the pointer commits the new order. A tap, Escape, a
// cancelled touch or a window switch leaves preferences alone.
let cancelDrag;
function startDrag(e) {
  const handle = e.target.closest(".grip");
  if (!handle || saving || cancelDrag || !e.isPrimary || e.button !== 0) return;
  const rows = elements(".row", e.currentTarget);
  const from = rows.indexOf(handle.parentNode);
  if (from < 0 || rows.length < 2) return;
  e.preventDefault();
  handle.setPointerCapture(e.pointerId);
  const rects = rows.map(r => r.getBoundingClientRect());
  const gap = rects[1].top - rects[0].bottom;
  const origin = rects[from];
  const top = $("heading").parentNode.getBoundingClientRect().bottom;
  const bottom = sheet.getBoundingClientRect().bottom;
  const start = e.clientY + sheet.scrollTop;
  const events = new AbortController();
  const opt = {signal: events.signal};
  let frame, to = from, y = e.clientY;
  rows[from].classList.add("moving");
  function preview() {
    const dy = Math.max(rects[0].top - origin.top, Math.min(rects.at(-1).bottom - origin.bottom,
      y + sheet.scrollTop - start));
    to = from;
    for (let i = 0; i < rows.length; ++i) {
      const middle = rects[i].top + rects[i].height / 2;
      let offset = 0;
      if (i < from && origin.top + dy < middle) {
        offset = origin.height + gap;
        to = Math.min(i, to);
      } else if (i > from && origin.bottom + dy > middle) {
        offset = -origin.height - gap;
        to = i;
      }
      rows[i].style.transform = "translateY(" + (i === from ? dy : offset) + "px)";
    }
  }
  function scroll() {
    const step = y < top + 20 ? -6 : y > bottom - 20 ? 6 : 0;
    const old = sheet.scrollTop;
    sheet.scrollTop += step;
    preview();
    if (sheet.scrollTop !== old) frame = requestAnimationFrame(scroll);
  }
  cancelDrag = () => {
    events.abort();
    cancelAnimationFrame(frame);
    if (handle.hasPointerCapture(e.pointerId)) handle.releasePointerCapture(e.pointerId);
    for (const row of rows) row.style.transform = "";
    rows[from].classList.remove("moving");
    cancelDrag = null;
  };
  handle.addEventListener("pointermove", event => {
    if (event.pointerId !== e.pointerId) return;
    y = event.clientY;
    cancelAnimationFrame(frame);
    frame = requestAnimationFrame(scroll);
  }, opt);
  handle.addEventListener("pointerup", event => {
    if (event.pointerId !== e.pointerId) return;
    y = event.clientY;
    preview();
    cancelDrag();
    movePin(from, to);
  }, opt);
  handle.addEventListener("lostpointercapture", cancelDrag, opt);
  handle.addEventListener("pointercancel", cancelDrag, opt);
}
pages.pins = ["On the remote", () => {
  if (!prefs.pins.length) note("Use Pin in Apps and shortcuts to add a favorite.");
  const list = group("entries");
  list.addEventListener("pointerdown", startDrag);
  for (const [index, key] of prefs.pins.entries()) {
    const row = make("div", "row");
    const text = title(key);
    if (prefs.pins.length > 1) {
      const handle = make("span", "grip");
      handle.title = `Drag ${text} to reorder`;
      handle.setAttribute("aria-hidden", "true");
      row.append(handle);
    }
    const titleButton = label(action("", () => rename(key), "cell"), `Rename ${text}`);
    titleButton.append(icon("edit"), make("span", "", text + (hidden(key) ? " · hidden" : "")));
    row.append(titleButton);
    for (const [name, amount] of [["up",-1],["down",1]]) {
      const to = index + amount;
      const arrow = glyph(name, `Move ${text} ${name}`, () => movePin(index, to));
      arrow.disabled = to < 0 || to >= prefs.pins.length;
      row.append(arrow);
    }
    row.append(glyph("close", `Unpin ${text}`, () => save(p => p.pins.splice(index,1), refresh)));
    list.append(row);
  }
  content.append(action("Done", back, "primary"));
  note("Drag the dotted handles or use the arrows to reorder. Select a name to edit it or × to unpin it.");
}];
pages.home = ["Home button", () => {
  note(prefs.apps ? "Choose the shortcut sent when you press Home. The stock SmartCast key stays available in More."
                  : "Choose an input for Home while app shortcuts are off. Your usual Home choice stays saved.");
  const list = group("entries");
  const field = prefs.apps ? "home" : "homeInput";
  for (const key of available()) {
    const b = action("", () => save(p => p[field] = key, back), "cell");
    b.append(logo(key), make("span", "", title(key)));
    if (key === prefs[field]) {
      b.classList.add("chosen");
      b.append(icon("check"));
    }
    list.append(b);
  }
  if (!list.childElementCount) link("Show an input", "ports");
  if (!prefs.apps && prefs.homeInput) {
    content.append(action("Clear Home input", () => save(p => p.homeInput = "", back)));
  }
}];
pages.ports = ["Manage inputs", () => {
  block("On the TV");
  note("Choose a port on the TV to edit its name, visibility or Full UHD Color where available.");
  block("On this remote");
  note("Local labels and hidden buttons stay on this PC. Hidden Home choices resume when shown again.");
  const list = group("entries");
  for (const key of Object.keys(config.inputs)) {
    if (key === "home") continue;
    const row = make("div", "row");
    const edit = action("", () => rename(key), "cell");
    edit.append(icon("edit"), make("span", "", title(key)));
    const hide = action(hidden(key) ? "Show" : "Hide", () => save(p => {
      if (hidden(key)) p.hidden.splice(p.hidden.indexOf(key),1);
      else p.hidden.push(key);
    }, refresh));
    label(hide, `${hide.textContent} ${title(key)}`);
    row.append(edit, hide);
    list.append(row);
  }
}];

pages.settings = ["Remote settings", () => {
  link("Apps and shortcuts", "apps", "Pinned buttons and Home");
  link("Manage inputs", "ports");
  block("Layout");
  function toggle(key, text) {
    const button = action("", () => save(p => p[key] = !p[key], refresh), "cell push");
    button.append(make("span", "", text), make("b", "", prefs[key] ? "On" : "Off"));
    button.setAttribute("role", "switch");
    button.setAttribute("aria-label", text);
    button.setAttribute("aria-checked", String(prefs[key]));
    content.append(button);
  }
  toggle("channels", "Show channel controls");
  note("The channel keys work in TV software that supports them.");
  toggle("apps", "Allow TV apps in Lumo");
  note("Turn off to hide app shortcuts and use a separate Home input. Your pins and the TV’s own menus stay intact.");
  block("This PC");
  note("Button labels, order and layout are saved here. Changes in the virtual TV last until you stop the emulator.");
  content.append(action("Reset remote layout…", () => openPage("reset", current)));
}];
pages.reset = ["Reset layout", () => {
  note("Restore the original buttons, labels, visibility and Home choice on this PC? This leaves the virtual TV alone.");
  content.append(action("Restore default layout", () => save(p => Object.assign(p,config.defaults), closeSheet), "primary"));
  content.append(action("Cancel", back));
}];
pages.guide = ["Lumo Remote", () => {
  if (config.demo) {
    note("The CPU demo receives virtual infrared through the C52 controller.", "tip");
    block("Orange diamond");
    note("Choose an HDMI source under Current input. Try volume or mute, then press OK for the blue background.");
    block("Color bars");
    note("On the blue background choose Current input → TV input list, or press Input below the screen.");
    block("Power");
    note("Press Power on any screen for standby. Press it again to restart the demo.");
    return;
  }
  note("This remote sends virtual infrared. The test driver handles HDMI, Input, volume, mute, screen and power. Other keys exercise the receiver. Apps and menus need a guest OS.", "tip");
  for (const [title, body] of [
    ["Current input","Tap to choose a source. The meter shows the amplifier register scaled from 0 to 100."],
    ["Apps and Home","Open the grid to search, pin or reorder shortcuts and choose where Home goes. A flash means a key was sent. The TV decides which apps open."],
    ["Press and hold","Hold Rewind or Fast forward to repeat. The display button sends a long Mute press."],
    ["Screen and sleep","The moon sends Sleep. After Screen Off, wait for release and press Exit to restore the picture."],
    ["Keyboard","Select a TV text field first. The remote sends infrared letters as you type. Closing the keyboard cancels unsent text."],
    ["Playback","Hold Rewind or Fast forward to repeat. Play and Pause follow your taps. Stop sends Back, as on Android. More includes the dedicated TV Stop key."],
    ["Power","Wait for Standby after pressing Power. The picture goes dark first. Press Power again to wake the TV. Closing the emulator discards any virtual disk changes."],
  ]) {
    block(title);
    note(body);
  }
}];
pages.more = ["TV controls", () => {
  link("Number pad","numbers");
  const groupKeys = (name, pairs) => {
    block(name);
    const list = group();
    for (const [key,text] of pairs) {
      if (prefs.apps || !appKey(key)) list.append(command(text,key));
    }
  };
  groupKeys("TV", [["input","Input"],["home","SmartCast"],["livetv","Live TV"],["link","LINK"],
                   ["wide","Aspect ratio"],["captions","Captions"],["pic","Picture"],["sleep","Sleep key"],
                   ["component","Component"],["av","AV key"],["navhome","Home key"]]);
  groupKeys("Channels", [["channeldown","CH−"],["channelup","CH+"],["previous","Previous"],["dash","Dash"]]);
  groupKeys("Playback", [["rewind","Rewind"],["forward","Fast forward"],["play","Play"],["pause","Pause"],
                         ["stop","Stop"],["back","Back"]]);
  note("These are individual infrared keys. Support depends on the TV screen and input.");
}];
pages.numbers = ["Number pad", () => {
  const pad = group("grid digits");
  for (const k of [1,2,3,4,5,6,7,8,9,"dash",0,"ok"]) {
    const name = k === "dash" ? "−" : k === "ok" ? "OK" : String(k);
    pad.append(command(name, typeof k === "number" ? `digit${k}` : k));
  }
  const nav = group("line");
  nav.append(command("CH−","channeldown"),command("Previous","previous"),command("CH+","channelup"));
  note("Digits go straight to the TV.");
}];

// A TV text field has no host cursor API. Appends and Backspace are the
// only edits the infrared keyboard can make without assuming its contents.
function keyboardStatus() {
  if ($("progress")) {
    const pending = state.pending + Number(!!state.busy);
    $("progress").textContent =
      pending ? `Sending · ${pending} remaining` : "Ready · Printable ASCII";
  }
}
pages.keyboard = ["Keyboard", () => {
  const limit = config.maxText;
  note("Focus a guest text field first. Each character sends a remote key. Use test data only.", "tip");
  const field = editor("Type here", "", limit);
  field.id = "text";
  field.autocapitalize = "off";
  let sent = "", upper = false, symbols = false;
  function edit(value, force = false) {
    if (value === sent && !force) return;
    let command;
    if (value.startsWith(sent) && !force) command = value.slice(sent.length);
    else if (sent.startsWith(value)) command = "\b".repeat(Math.max(1, sent.length - value.length));
    else {
      field.value = sent;
      field.setSelectionRange(sent.length, sent.length);
      return toast("The TV edits at the end. Use Backspace first.");
    }
    if (value.length > limit || /[^\x20-\x7e]/.test(value)) {
      field.value = sent;
      return toast(`Use up to ${limit} printable English characters.`);
    }
    sent = value;
    field.value = sent;
    bridge.edit(command, ok => {
      if (!ok && field.isConnected) {
        sent = field.value = "";
        toast("Text queue full or TV unavailable. Check the TV.");
      }
    });
  }
  field.addEventListener("input", () => edit(field.value));
  field.addEventListener("keydown", event => {
    if (event.key === "Backspace" && !field.value) {
      event.preventDefault();
      edit("",true);
    } else if (event.key === "Enter") {
      event.preventDefault();
    }
  });
  const status = make("p");
  status.id = "progress";
  content.append(status);
  const pad = group("keyboard");
  const sym = "!@#$%^&*()_+-=[]{}/\\|:;\"'<>?,.~`";
  function draw() {
    pad.replaceChildren();
    const letters = "qwertyuiopasdfghjklzxcvbnm";
    const layout = symbols ? sym : `1234567890${upper ? letters.toUpperCase() : letters},.?-`;
    for (const char of layout) pad.append(action(char, () => edit(sent + char)));
    if (symbols) {
      for (let i = layout.length; i % 10; i++) pad.append(make("span"));
    }
    const shift = glyph("shift", "Shift", () => { upper = !upper; draw(); });
    shift.className = "large" + (upper ? " chosen" : "");
    shift.disabled = symbols;
    const erase = glyph("erase", "Backspace", () => edit(sent.slice(0,-1),true));
    erase.className = "large";
    pad.append(shift,action("Space", () => edit(sent+" "), "wide"),erase);
  }
  draw();
  const line = group("line");
  const set = action("#+=", () => {
    symbols = !symbols;
    set.textContent = symbols ? "ABC" : "#+=";
    draw();
  });
  const privacy = action("Hide", () => {
    field.type = field.type === "password" ? "text" : "password";
    privacy.textContent = field.type === "password" ? "Show" : "Hide";
  });
  line.append(set, privacy, action("Cancel", () => {
    bridge.cancel();
    sent = field.value = "";
    field.focus();
  }));
  note("Cancel clears this field and stops unsent keys. The TV keeps any letters already received.");
  keyboardStatus();
  field.focus();
}];

function transmit(key, repeat = false) {
  if (repeat && state.busy) return;
  bridge.key(key, ok => {
    if (!ok && !repeat) toast("The remote is busy. Wait for IR ready.");
  });
}
let skip = null;
function release() {
  if (held) {
    clearTimeout(held.delay);
    clearInterval(held.repeat);
    held = null;
  }
}
document.addEventListener("pointerdown", event => {
  release();
  skip = null;
  if (event.button !== 0 || !event.isPrimary) return;
  const b = event.target.closest("button:enabled");
  if (!b || !bridge || !b.hasAttribute("data-repeat")) return;
  held = {button: b, id: event.pointerId};
  held.delay = setTimeout(() => {
    if (!held || b.disabled) return;
    skip = b;
    transmit(b.dataset.key, true);
    held.repeat = setInterval(() => transmit(b.dataset.key, true), 310);
  }, 480);
});
document.addEventListener("pointermove", event => {
  if (!held || event.pointerId !== held.id) return;
  const r = held.button.getBoundingClientRect();
  if (event.clientX < r.left || event.clientX > r.right || event.clientY < r.top || event.clientY > r.bottom) {
    skip = held.button;
    release();
  }
});
document.addEventListener("pointerup", release);
document.addEventListener("pointercancel", release);
function pause() {
  cancelDrag?.();
  release();
  if (bridge) bridge.cancel();
  if (current === "keyboard") closeSheet();
}
window.addEventListener("blur", pause);
document.addEventListener("visibilitychange", () => { if (document.hidden) pause(); });
document.addEventListener("click", event => {
  const b = event.target.closest("button:enabled");
  if (!bridge || !b) return;
  if (skip === b && event.detail) {
    skip = null;
    return;
  }
  if (b.dataset.open) openPage(b.dataset.open);
  else if (b.dataset.key) {
    transmit(b.dataset.key);
    if (b.dataset.close || current === "inputs") closeSheet();
  }
});
document.addEventListener("keydown", event => {
  if (event.key === "Escape" && current) {
    event.preventDefault();
    if (cancelDrag) cancelDrag();
    else back();
    return;
  }
  if (event.target.tagName === "INPUT" || current || !state.ready ||
      event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
  const key = {ArrowLeft:"left", ArrowRight:"right", ArrowUp:"up", ArrowDown:"down"}[event.key];
  if (key) {
    event.preventDefault();
    // After navigating the TV, Enter must select the item, even when
    // the last mouse click left focus on an unrelated key like Power.
    $("wheel").querySelector("[data-key=ok]").focus({preventScroll:true});
    if (!event.repeat) transmit(key);
  } else if (event.key === "Enter" && (!event.target.closest("button") || event.target.closest("#wheel"))) {
    event.preventDefault();
    if (!event.repeat) transmit("ok");
  }
});
new QWebChannel(qt.webChannelTransport, channel => {
  const remote = channel.objects.remote;
  remote.setup(raw => {
    config = JSON.parse(raw);
    $("tvName").textContent = config.model;
    document.title = "Lumo Remote · " + config.model;
    names = {...config.inputs, ...config.apps};
    prefs = config.prefs;
    bridge = remote;
    drawPins();
    remote.changed.connect(payload => update(JSON.parse(payload)));
    remote.pressed.connect(flash);
    remote.notice.connect(message => {
      if (current === "keyboard") closeSheet();
      toast(message);
    });
    remote.sync();
  });
});
