// Runs the script of the file-sharing page (lib/xcore/src/FileSharePage.cpp)
// against a stand-in for the browser and for the device's server: enough of a
// document for the script's own calls, and a fetch that answers from a made-up
// card. Checks what the page asks the device for when its buttons are pressed.
//
//   node --test tests/host/share_page.test.mjs
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const source = fs.readFileSync(path.join(here, "../../lib/xcore/src/FileSharePage.cpp"), "utf8");
const page = source.slice(source.indexOf('R"PAGE(') + 7, source.indexOf(')PAGE"'));
const script = page.slice(page.indexOf("<script>") + 8, page.indexOf("</script>"));

class Node {
  constructor(tag) {
    this.tag = tag;
    this.children = [];
    this.attrs = {};
    this.className = "";
    this.hidden = false;
    this.disabled = false;
    this.style = {};
    this.handlers = {};
    this._text = "";
    // As much of the DOM as the editor's reading of a note needs.
    this.nodeType = tag === "#text" ? 3 : 1;
    this.nodeName = tag.toUpperCase();
    this.nodeValue = null;
  }
  get childNodes() {
    return this.children;
  }
  get firstChild() {
    return this.children[0] || null;
  }
  addEventListener(type, fn) {
    (this.handlers[type] ||= []).push(fn);
  }
  fire(type, event = {}) {
    for (const fn of this.handlers[type] || []) fn(event);
  }
  focus() {}
  get textContent() {
    if (this.nodeType === 3) return this.nodeValue;
    return this._text + this.children.map((c) => c.textContent).join("");
  }
  set textContent(v) {
    this._text = String(v);
    this.children = [];
  }
  appendChild(c) {
    this.children.push(c);
    return c;
  }
  setAttribute(k, v) {
    this.attrs[k] = String(v);
  }
  cloneNode() {
    return new Node(this.tag);
  }
  click() {
    if (this.disabled) throw new Error(`click on a disabled ${this.tag} (${this.attrs["aria-label"] || this.textContent})`);
    return this.onclick && this.onclick.call(this);
  }
  all() {
    return this.children.flatMap((c) => [c, ...c.all()]);
  }
}

// The page's fixed elements, by id, as the HTML declares them.
function makeDocument() {
  const ids = {};
  const html = page.slice(0, page.indexOf("<script>"));
  for (const m of html.matchAll(/<(\w+)(\s[^>]*)>/g)) {
    const id = /\sid="([\w-]+)"/.exec(m[2]);
    if (!id) continue;
    const node = new Node(m[1]);
    node.hidden = /\shidden(\s|$)/.test(m[2]);
    if (m[1] === "template") node.content = new Node("svg");
    ids[id[1]] = node;
  }
  const commands = [];
  return {
    ids,
    commands,
    getElementById: (id) => ids[id],
    createElement: (tag) => new Node(tag),
    createTextNode: (text) => Object.assign(new Node("#text"), { nodeValue: String(text) }),
    execCommand: (...args) => commands.push(args),
    addEventListener() {},
  };
}

// Elements as a browser might leave them in the editor, for ser() to read.
const T = (text) => Object.assign(new Node("#text"), { nodeValue: text });
const E = (tag, ...kids) => {
  const node = new Node(tag);
  for (const k of kids) node.appendChild(typeof k === "string" ? T(k) : k);
  return node;
};
const styled = (node, style) => Object.assign(node, { style });
// What the editor holds, as tags: "<p>a<b>b</b></p>".
const shape = (n) =>
  n.nodeType === 3 ? n.nodeValue : `<${n.tag}>${n.children.map(shape).join("")}</${n.tag}>`;
const K = (n) => String.fromCharCode(n); // a paragraph's kind code
const S = (bits) => String.fromCharCode(16 | bits); // a style code

// A made-up card, and a server over it that records what it was asked.
function makeEnv(hash = "", storage = undefined) {
  const card = {
    "/XType/notes": [
      { n: "Morning pages.rtf", d: 0, s: 2048 },
      { n: "ideas.md", d: 0, s: 90 },
    ],
    "/": [
      { n: "Books", d: 1, s: 0 },
      { n: "Dune.epub", d: 0, s: 3145728 },
    ],
    "/Books": [{ n: "Sci Fi", d: 1, s: 0 }],
    "/Books/Sci Fi": [],
  };
  const calls = [];
  const document = makeDocument();
  const answers = { confirm: true, prompt: null };
  // Notes as the device holds them, by path; what the editor saved lands here too.
  const notes = { "/XType/notes/Morning pages.rtf": "" };
  const saved = [];
  const fail = { save: null };
  const windowEvents = {};
  const nextcloud = { url: "", user: "", category: "XType", hasPassword: false, connected: false, lastSync: 0 };
  const nextcloudPosted = [];
  const env = {
    document,
    location: { hash },
    calls,
    answers,
    nextcloud,
    nextcloudPosted,
    confirm: () => answers.confirm,
    prompt: () => answers.prompt,
    fetch: (url, opts = {}) => {
      const method = opts.method || "GET";
      calls.push(`${method} ${decodeURIComponent(url)}`);
      const u = new URL(url, "http://device");
      if (u.pathname === "/api/nextcloud" && method === "GET") {
        return Promise.resolve({
          ok: true,
          status: 200,
          json: () => Promise.resolve({ ...nextcloud }),
          text: () => Promise.resolve(JSON.stringify(nextcloud)),
        });
      }
      if (u.pathname === "/api/nextcloud" && method === "POST") {
        const sent = JSON.parse(opts.body);
        nextcloudPosted.push(sent);
        nextcloud.url = sent.url.replace(/\/+$/, "");
        nextcloud.user = sent.user;
        nextcloud.category = sent.category || "XType";
        if (sent.password) nextcloud.hasPassword = true;
        nextcloud.connected = nextcloud.hasPassword && nextcloud.url.startsWith("https://");
        return Promise.resolve({
          ok: true,
          status: 200,
          json: () => Promise.resolve({ ...nextcloud }),
          text: () => Promise.resolve(JSON.stringify(nextcloud)),
        });
      }
      if (u.pathname === "/api/nextcloud/forget" && method === "POST") {
        nextcloud.hasPassword = false;
        nextcloud.connected = false;
        nextcloud.lastSync = 0;
        return Promise.resolve({
          ok: true,
          status: 200,
          json: () => Promise.resolve({ ...nextcloud }),
          text: () => Promise.resolve(JSON.stringify(nextcloud)),
        });
      }
      if (u.pathname === "/api/list") {
        const entries = card[u.searchParams.get("dir")];
        return Promise.resolve({
          ok: !!entries,
          status: entries ? 200 : 404,
          json: () => Promise.resolve({ dir: u.searchParams.get("dir"), entries: entries.map((e) => ({ ...e })) }),
          text: () => Promise.resolve("There is no such folder on the card."),
        });
      }
      if (u.pathname === "/api/note" && method === "GET") {
        const text = notes[u.searchParams.get("path")];
        return Promise.resolve({
          ok: text !== undefined,
          status: text !== undefined ? 200 : 404,
          text: () => Promise.resolve(text !== undefined ? text : "That note is no longer on the card."),
        });
      }
      if (u.pathname === "/api/note" && method === "POST") {
        if (fail.save === "network") return Promise.reject(new TypeError("Failed to fetch"));
        if (fail.save) return Promise.resolve({ ok: false, status: 413, text: () => Promise.resolve(fail.save) });
        saved.push({ path: u.searchParams.get("path"), text: opts.body.parts[0].text });
      }
      return Promise.resolve({ ok: true, status: 200, text: () => Promise.resolve("ok") });
    },
    FormData: class {
      constructor() {
        this.parts = [];
      }
      append(_name, value) {
        this.parts.push(value);
      }
    },
    XMLHttpRequest: class {},
    Blob: class {
      constructor(parts) {
        this.text = parts.join("");
      }
    },
    window: {
      localStorage: storage,
      events: windowEvents,
      addEventListener: (type, fn) => (windowEvents[type] = fn),
      getSelection: () => ({ anchorNode: null, rangeCount: 0, isCollapsed: true }),
    },
    notes,
    saved,
    fail,
  };
  new Function("document", "location", "fetch", "confirm", "prompt", "FormData", "XMLHttpRequest", "Blob", "window", script)(
    env.document, env.location, env.fetch, env.confirm, env.prompt, env.FormData, env.XMLHttpRequest, env.Blob, env.window,
  );
  return env;
}

const settle = () => new Promise((r) => setTimeout(r, 0));
const rows = (env) => env.document.ids.list.children;
const names = (env) => rows(env).map((li) => li.children[0].textContent);
const button = (li, label) => li.all().find((c) => c.attrs["aria-label"] === label);
const rowOf = (env, name) => rows(env).find((li) => li.children[0].textContent.startsWith(name));

test("the page's script and its drawings are all there", () => {
  for (const id of ["tn", "tc", "tnc", "up", "mk", "pick", "mv", "mvt", "mvgo", "mvno", "where", "hint", "msg", "list",
    "nc", "nc-url", "nc-user", "nc-pass", "nc-pw", "nc-cat", "nc-save", "nc-clear", "nc-state"]) {
    assert.ok(page.includes(`id="${id}"`), `missing #${id}`);
  }
  for (const id of ["i-dl", "i-rn", "i-mv", "i-rm"]) assert.ok(page.includes(`<template id="${id}">`), `missing ${id}`);
  assert.ok(page.indexOf('id="up"') < page.indexOf('id="list"'), "upload comes before the list");
  // The download button is a link, not a button: the rule that sizes the small
  // buttons has to name it, or the link's own padding squeezes its drawing.
  assert.ok(page.includes("button.i,a.i{padding:0;"), "small buttons and the download link share one size rule");
});

test("notes: listed in order, each with download, rename and delete, and no move", async () => {
  const env = makeEnv();
  await settle();
  assert.deepEqual(env.calls, ["GET /api/list?dir=/XType/notes"]);
  assert.deepEqual(names(env), ["ideas.md", "Morning pages.rtf"]);
  const li = rowOf(env, "Morning pages");
  assert.equal(button(li, "Download").attrs.href || button(li, "Download").href, "/api/get?path=%2FXType%2Fnotes%2FMorning%20pages.rtf");
  assert.ok(button(li, "Rename") && button(li, "Delete"));
  assert.equal(button(li, "Move to another folder"), undefined);
  assert.equal(env.document.ids.mk.hidden, true, "no folders among the notes");
  assert.equal(env.document.ids.up.hidden, false);
});

test("renaming a note asks for the name without .rtf and keeps the .rtf", async () => {
  const env = makeEnv();
  await settle();
  env.answers.prompt = "Evening pages";
  button(rowOf(env, "Morning pages"), "Rename").click();
  await settle();
  assert.equal(env.calls[1], "POST /api/move?from=/XType/notes/Morning pages.rtf&to=/XType/notes/Evening pages.rtf");
  // Cancelled, or left as it was: nothing is asked of the device.
  const before = env.calls.length;
  env.answers.prompt = null;
  button(rowOf(env, "Morning pages"), "Rename").click();
  env.answers.prompt = "Morning pages";
  button(rowOf(env, "Morning pages"), "Rename").click();
  await settle();
  assert.equal(env.calls.length, before);
});

test("deleting asks first", async () => {
  const env = makeEnv();
  await settle();
  env.answers.confirm = false;
  button(rowOf(env, "ideas.md"), "Delete").click();
  await settle();
  assert.equal(env.calls.length, 1);
  env.answers.confirm = true;
  button(rowOf(env, "ideas.md"), "Delete").click();
  await settle();
  assert.equal(env.calls[1], "POST /api/delete?path=/XType/notes/ideas.md");
});

test("books: folders first, new folder offered, files rename with their extension", async () => {
  const env = makeEnv();
  await settle();
  env.document.ids.tc.click();
  await settle();
  assert.deepEqual(names(env), ["Books /", "Dune.epub"]);
  assert.equal(env.document.ids.mk.hidden, false);
  assert.equal(button(rowOf(env, "Books"), "Download"), undefined, "a folder is not downloaded");
  env.answers.prompt = "Dune (Herbert).epub";
  button(rowOf(env, "Dune.epub"), "Rename").click();
  await settle();
  assert.equal(env.calls.at(-2), "POST /api/move?from=/Dune.epub&to=/Dune (Herbert).epub");
  env.answers.prompt = "Library";
  env.document.ids.mk.click();
  await settle();
  assert.equal(env.calls.at(-2), "POST /api/mkdir?path=/Library");
});

test("moving: pick the file, walk to the folder, move here", async () => {
  const env = makeEnv();
  await settle();
  env.document.ids.tc.click();
  await settle();
  const ids = env.document.ids;
  assert.equal(ids.mv.hidden, true);
  button(rowOf(env, "Dune.epub"), "Move to another folder").click();
  await settle();
  // The page is now only for finding the folder: no file buttons, no upload, no leaving for the notes.
  assert.equal(ids.mv.hidden, false);
  assert.match(ids.mvt.textContent, /Dune\.epub/);
  assert.equal(ids.mvgo.disabled, true, "it is already in this folder");
  assert.equal(ids.up.hidden, true);
  assert.equal(ids.tn.disabled, true);
  assert.equal(button(rowOf(env, "Dune.epub"), "Delete"), undefined);
  rowOf(env, "Books").children[0].click();
  await settle();
  assert.equal(ids.mvgo.disabled, false);
  rowOf(env, "Sci Fi").children[0].click();
  await settle();
  ids.mvgo.click();
  await settle();
  assert.ok(env.calls.includes("POST /api/move?from=/Dune.epub&to=/Books/Sci Fi/Dune.epub"));
  assert.equal(ids.mv.hidden, true);
  assert.equal(ids.tn.disabled, false);
  assert.match(ids.msg.textContent, /Moved Dune\.epub/);
});

test("moving a folder: not into itself, and cancel leaves everything alone", async () => {
  const env = makeEnv();
  await settle();
  env.document.ids.tc.click();
  await settle();
  const ids = env.document.ids;
  button(rowOf(env, "Books"), "Move to another folder").click();
  await settle();
  assert.equal(rowOf(env, "Books").children[0].disabled, true, "the folder being moved cannot be opened");
  const before = env.calls.filter((c) => c.startsWith("POST")).length;
  ids.mvno.click();
  await settle();
  assert.equal(ids.mv.hidden, true);
  assert.equal(env.calls.filter((c) => c.startsWith("POST")).length, before);
  assert.ok(button(rowOf(env, "Dune.epub"), "Delete"), "the file buttons are back");
});

test("#books opens on the card", async () => {
  const env = makeEnv("#books");
  await settle();
  assert.deepEqual(env.calls, ["GET /api/list?dir=/"]);
});

// --- A note opened in the page: read, edited, saved ---------------------------------

// Opens "Morning pages" holding `text`; returns the environment once it shows.
async function openNote(text) {
  const env = makeEnv();
  env.notes["/XType/notes/Morning pages.rtf"] = text;
  await settle();
  rowOf(env, "Morning pages").children[0].click();
  await settle();
  return env;
}
async function saveAndRead(env) {
  env.document.ids.es.click();
  await settle();
  return env.saved.at(-1)?.text;
}

test("a note's name opens it; other files in the notes do not open", async () => {
  const env = makeEnv();
  await settle();
  assert.equal(rowOf(env, "Morning pages").children[0].tag, "button");
  assert.equal(rowOf(env, "ideas.md").children[0].tag, "button", "a .md note opens in the editor");
  env.document.ids.tc.click();
  await settle();
  assert.equal(rowOf(env, "Dune.epub").children[0].tag, "span", "a book is not opened");
});

test("opening a note shows it in place of the list, with its formatting", async () => {
  const text = [
    K(1) + "Title",
    "Plain " + S(1) + "bold" + S(3) + " both" + S(0) + " plain again",
    "",
    K(4) + "one",
    K(4) + "two",
    K(5) + "first",
    K(6) + "quoted " + S(8) + "code",
    K(7),
    S(4) + "underlined",
  ].join("\n");
  const env = await openNote(text);
  const ids = env.document.ids;
  assert.ok(env.calls.includes("GET /api/note?path=/XType/notes/Morning pages.rtf"));
  assert.equal(ids.ev.hidden, false);
  assert.equal(ids.doc.hidden, false);
  assert.equal(ids.lv.hidden, true);
  assert.equal(ids.list.hidden, true);
  assert.equal(ids.en.textContent, "Morning pages");
  assert.equal(ids.tn.disabled && ids.tc.disabled, true, "the tabs wait until the note is closed");
  assert.equal(
    ids.doc.children.map(shape).join(""),
    "<h1>Title</h1>" +
      "<p>Plain <b>bold</b><b><i> both</i></b> plain again</p>" +
      "<p><br></br></p>" +
      "<ul><li>one</li><li>two</li></ul>" +
      "<ol><li>first</li></ol>" +
      "<blockquote>quoted <code>code</code></blockquote>" +
      "<hr></hr>" +
      "<p><u>underlined</u></p>",
  );
  // Saved untouched, it goes back exactly as it came.
  assert.equal(await saveAndRead(env), text);
  assert.equal(env.saved.at(-1).path, "/XType/notes/Morning pages.rtf");
  assert.match(ids.msg.textContent, /Saved/);
});

test("notes go back as they came: every kind and every style", async () => {
  const cases = [
    "",
    "one line",
    "two\nlines",
    "ends with a newline\n",
    "\n\nblank lines first",
    "tab\there",
    "caf\u00e9 \u2014 \u201cquotes\u201d \ud83d\ude42",
    "a < b & c > d",
    K(2) + "Heading two\n" + K(3) + "Heading three",
    K(4) + "bullet\n" + K(5) + "number\n" + K(4) + "bullet again\n" + K(5) + "one\n" + K(5) + "two",
    K(4) + "\n" + K(5) + "\n" + K(6) + "\n" + K(1),
    K(7) + "\n" + K(7) + "\nafter two rules",
    ...Array.from({ length: 16 }, (_, bits) => "x" + S(bits) + "styled" + (bits ? S(0) : "") + "y").filter((t, i) => i > 0),
    S(1) + "bold from the start\nplain on the next line",
    K(6) + S(2) + "italic quote",
  ];
  for (const text of cases) {
    const env = await openNote(text);
    assert.equal(await saveAndRead(env), text, JSON.stringify(text));
  }
});

test("what a browser makes of editing is read back as a note", async () => {
  const cases = [
    // [what the editor holds, the note it is]
    [[E("p", "typed")], "typed"],
    [[E("div", "a div"), E("div", E("br"))], "a div\n"],
    [[E("p", "line", E("br"), "break")], "line\nbreak"],
    [[E("p", "placeholder", E("br"))], "placeholder"],
    [[E("p")], ""],
    [[E("p", E("br")), E("p", E("br"))], "\n"],
    [[T("loose text"), E("p", "then a paragraph")], "loose text\nthen a paragraph"],
    [[E("p", "pasted\nlines")], "pasted\nlines"],
    [[E("p", "a", E("strong", "b"), E("em", "c"), "d")], "a" + S(1) + "b" + S(2) + "c" + S(0) + "d"],
    [[E("p", E("b", E("i", E("u", "all three"))))], S(7) + "all three"],
    [[E("p", E("b", "same"), E("b", " style"))], S(1) + "same style"],
    [[E("p", styled(E("span", "css bold"), { fontWeight: "700" }), " ", styled(E("span", "css italic"), { fontStyle: "italic" }))],
      S(1) + "css bold" + S(0) + " " + S(2) + "css italic"],
    [[E("p", E("b", "bold ", styled(E("span", "not"), { fontWeight: "normal" })))], S(1) + "bold " + S(0) + "not"],
    [[E("p", styled(E("span", "under"), { textDecoration: "underline" }))], S(4) + "under"],
    [[E("h1", "Title"), E("h4", "deep heading")], K(1) + "Title\n" + K(3) + "deep heading"],
    [[E("ul", E("li", "a"), E("li", "b")), E("ol", E("li", "c"))], K(4) + "a\n" + K(4) + "b\n" + K(5) + "c"],
    [[E("ul", E("li", "outer", E("ul", E("li", "inner"))))], K(4) + "outer\n" + K(4) + "inner"],
    [[E("ul", E("li", E("p", "wrapped")))], K(4) + "wrapped"],
    [[E("ul", E("li", E("br")))], K(4)],
    [[E("blockquote", "bare")], K(6) + "bare"],
    [[E("blockquote", E("p", "one"), E("p", "two"))], K(6) + "one\n" + K(6) + "two"],
    [[E("blockquote", E("div", "q", E("br"), "r"))], K(6) + "q\n" + K(6) + "r"],
    [[E("p", "before"), E("hr"), E("p", "after")], "before\n" + K(7) + "\nafter"],
    [[E("p", "has", T(""), " an empty node")], "has an empty node"],
    [[E("p", "ctl\u0001\u0010\u007f chars")], "ctl chars"],
    [[E("p", E("code", "x = 1"), " and ", E("tt", "y"))], S(8) + "x = 1" + S(0) + " and " + S(8) + "y"],
    [[], ""],
    [[E("br")], ""],
  ];
  const env = await openNote("start");
  for (const [nodes, want] of cases) {
    env.document.ids.doc.children = nodes;
    assert.equal(await saveAndRead(env), want, nodes.map(shape).join(""));
  }
});

test("unsaved changes: the Save button says so, leaving asks, and writing keeps sharing awake", async () => {
  const env = await openNote("text");
  const ids = env.document.ids;
  assert.equal(ids.es.className, "");
  assert.equal(env.calls.filter((c) => c.includes("/api/ping")).length, 0);
  ids.doc.fire("input");
  ids.doc.fire("input");
  assert.equal(ids.es.className, "on");
  assert.equal(env.calls.filter((c) => c.includes("/api/ping")).length, 1, "one ping, not one a keystroke");
  // Closing the tab is questioned, and so is going back to the list.
  const unload = { preventDefault() { this.stopped = true; } };
  env.window.events.beforeunload(unload);
  assert.equal(unload.stopped, true);
  env.answers.confirm = false;
  ids.ex.click();
  assert.equal(ids.ev.hidden, false, "still in the note");
  // Saved, there is nothing to ask about.
  await saveAndRead(env);
  assert.equal(ids.es.className, "");
  const quiet = { preventDefault() { this.stopped = true; } };
  env.window.events.beforeunload(quiet);
  assert.equal(quiet.stopped, undefined);
  ids.ex.click();
  await settle();
  assert.equal(ids.ev.hidden, true);
  assert.equal(ids.doc.hidden, true);
  assert.equal(ids.lv.hidden, false);
  assert.equal(ids.tn.disabled || ids.tc.disabled, false);
  assert.deepEqual(names(env), ["ideas.md", "Morning pages.rtf"]);
});

test("a save that fails says so and keeps the text on the page", async () => {
  const env = await openNote("text");
  const ids = env.document.ids;
  ids.doc.fire("input");
  env.fail.save = "The note is longer than this device can hold.";
  ids.es.click();
  await settle();
  assert.match(ids.msg.textContent, /longer than this device can hold.*Not saved/);
  assert.equal(ids.es.className, "on");
  assert.equal(ids.ev.hidden, false);
  env.fail.save = "network";
  ids.es.click();
  await settle();
  assert.match(ids.msg.textContent, /did not answer.*Not saved/);
  assert.equal(env.saved.length, 0);
  env.fail.save = null;
  assert.equal(await saveAndRead(env), "text");
});

test("Ctrl/Cmd+S saves; other keys are left alone", async () => {
  const env = await openNote("text");
  const key = (init) => ({ preventDefault() { this.stopped = true; }, ...init });
  const plain = key({ key: "s" });
  env.document.ids.doc.fire("keydown", plain);
  await settle();
  assert.equal(env.saved.length, 0);
  assert.equal(plain.stopped, undefined);
  const combo = key({ key: "s", metaKey: true });
  env.document.ids.doc.fire("keydown", combo);
  await settle();
  assert.equal(combo.stopped, true);
  assert.equal(env.saved.length, 1);
});

test("the formatting buttons are there, named, and keep the selection", async () => {
  const env = await openNote("text");
  const bar = env.document.ids.et.children;
  assert.deepEqual(
    bar.map((b) => b.attrs["aria-label"]),
    ["Bold", "Italic", "Underline", "Code", "Heading 1", "Heading 2", "Heading 3", "Plain paragraph", "Bullet list",
      "Numbered list", "Quote", "Rule", "Show in sans-serif"],
  );
  const down = { preventDefault() { this.stopped = true; } };
  bar[0].onmousedown(down);
  assert.equal(down.stopped, true, "pressing a button must not take the selection out of the note");
  env.document.commands.length = 0;
  bar[0].onclick();
  bar[4].onclick();
  bar[8].onclick();
  assert.deepEqual(env.document.commands, [["bold", false, undefined], ["formatBlock", false, "<h1>"], ["insertUnorderedList", false, undefined]]);
});

test("Nextcloud settings: saved on the device, never sent back, and saving does not sync", async () => {
  const env = makeEnv();
  await settle();
  const ids = env.document.ids;
  assert.equal(ids.nc.hidden, true);
  ids.tnc.click();
  await settle();
  assert.equal(ids.nc.hidden, false);
  assert.equal(ids.list.hidden, true);
  assert.equal(env.calls.at(-1), "GET /api/nextcloud");
  assert.equal(ids["nc-pass"].value, "", "the password is never put on the page");
  assert.equal(ids["nc-clear"].hidden, true);

  ids["nc-url"].value = "https://cloud.example.com/";
  ids["nc-user"].value = "alice";
  ids["nc-pass"].value = "abcd-efgh-ijkl";
  ids["nc-cat"].value = "";
  ids["nc-save"].click();
  await settle();
  await settle();
  assert.equal(env.calls.at(-1), "POST /api/nextcloud");
  assert.deepEqual(env.nextcloudPosted, [
    { url: "https://cloud.example.com/", user: "alice", category: "", password: "abcd-efgh-ijkl" },
  ]);
  assert.equal(ids["nc-pass"].value, "", "the password is cleared from the field once saved");
  assert.equal(ids["nc-clear"].hidden, false);
  assert.match(ids["nc-state"].textContent, /Connected as alice/);
  assert.match(ids.msg.textContent, /Nothing was uploaded/);
  // Only the setup endpoints were used: nothing consults or triggers a sync.
  assert.ok(env.calls.slice(1).every((c) => c === "GET /api/nextcloud" || c === "POST /api/nextcloud"));
  assert.equal(env.document.ids.nc.hidden, false);

  // Saving again with the password empty keeps the one already stored.
  ids["nc-user"].value = "alice2";
  ids["nc-save"].click();
  await settle();
  await settle();
  assert.equal(env.nextcloudPosted.at(-1).password, "");
  assert.equal(env.nextcloud.hasPassword, true);
  assert.equal(ids["nc-pass"].value, "");

  env.answers.confirm = false;
  const before = env.calls.length;
  ids["nc-clear"].click();
  await settle();
  assert.equal(env.calls.length, before, "forgetting asks first");
  env.answers.confirm = true;
  ids["nc-clear"].click();
  await settle();
  await settle();
  assert.equal(env.calls.at(-1), "POST /api/nextcloud/forget");
  assert.equal(env.nextcloud.hasPassword, false);
  assert.equal(ids["nc-clear"].hidden, true);
  assert.match(ids["nc-state"].textContent, /Not set up/);
});

test("serif or sans-serif: how the note is shown, kept by the browser, and nothing to save", async () => {
  const kept = {};
  const storage = { getItem: (k) => kept[k] ?? null, setItem: (k, v) => (kept[k] = v) };
  const env = makeEnv("", storage);
  env.notes["/XType/notes/Morning pages.rtf"] = "text";
  await settle();
  rowOf(env, "Morning pages").children[0].click();
  await settle();
  const ids = env.document.ids;
  const toggle = ids.et.children.at(-1);
  assert.equal(toggle.textContent, "Aa");
  assert.equal(ids.doc.style.fontFamily, "", "serif, the page's own, to begin with");
  assert.match(toggle.style.fontFamily, /^$/, "the button is in sans-serif: the face it changes to");
  const down = { preventDefault() { this.stopped = true; } };
  toggle.onmousedown(down);
  assert.equal(down.stopped, true);
  toggle.onclick();
  assert.match(ids.doc.style.fontFamily, /sans-serif/);
  assert.match(toggle.style.fontFamily, /serif/);
  assert.equal(toggle.attrs["aria-label"], "Show in serif");
  assert.equal(kept["xtype-face"], "sans");
  assert.equal(ids.es.className, "", "the note has not changed");
  assert.equal(env.saved.length, 0);
  toggle.onclick();
  assert.equal(ids.doc.style.fontFamily, "");
  assert.equal(toggle.attrs["aria-label"], "Show in sans-serif");
  assert.equal(kept["xtype-face"], "serif");
  // The next visit starts as the last one was left.
  kept["xtype-face"] = "sans";
  const again = makeEnv("", storage);
  assert.match(again.document.ids.doc.style.fontFamily, /sans-serif/);
  assert.equal(again.document.ids.et.children.at(-1).attrs["aria-label"], "Show in serif");
  // A browser that keeps nothing (private windows may refuse) still toggles.
  const none = makeEnv("", { getItem() { throw new Error("no storage"); }, setItem() { throw new Error("no storage"); } });
  none.document.ids.et.children.at(-1).onclick();
  assert.match(none.document.ids.doc.style.fontFamily, /sans-serif/);
});
