/* Starting: fills the tray, loads the keys, and watches the connection. */
// ---- starting ----
function trayParts() {
  const ids = Object.fromEntries(TRAY.map(([kind]) => [kind, []])),
    known = GrabWords.catalogue();
  const add = (kind, name, key, program, iconId) => {
    const id = (program ? 'program ' : '') + name;
    ACT[id] = {
      id,
      kind,
      name,
      key,
      program,
      desc: key ? GrabModel.describe(key) : `Opens ${name}`,
      icon: linesOf(icons[iconId || key.icon] || icons['lc:e11d']),
      span: 1,
    };
    ids[kind].push(id);
  };
  for (const kind in PARTS)
    for (const [label, name] of PARTS[kind]) {
      const found = known.find((k) => k.key.label === label);
      if (found) add(kind, name, found.key);
    }
  for (const [text, name] of TIMES) {
    const key = GrabWords.read(text, context())[0]?.do.key;
    if (key) add('time', name, key);
  }
  const rank = (p) => {
    const i = FAVOURITES.indexOf(p.name);
    return i < 0 ? 99 : i;
  };
  [...programs]
    .sort((a, b) => rank(a) - rank(b))
    .slice(0, 10)
    .forEach((p) => add('open', p.name, null, p.target, PROGRAM_ICONS.find(([test]) => test.test(p.name))?.[1] || 'lc:e11d'));
  return ids;
}
async function start() {
  const loaded = await GrabBackend.load();
  ({ config, revision, icons } = loaded);
  programs = loaded.programs || [];
  link = loaded.link;
  page = GrabModel.pages(config)[0];
  await Promise.race([
    Promise.all(['500 14px Rubik', '700 14px Rubik'].map((f) => document.fonts.load(f))),
    new Promise((r) => setTimeout(r, 1500)),
  ]);
  fillTray(trayParts());
  lay();
  arrive();
  paper();
  size();
  setInterval(async () => {
    const now = await GrabBackend.status().catch(() => 'off');
    if (now !== link) {
      link = now;
      show();
    }
  }, 4000);
}
start().catch((e) => {
  const f = document.getElementById('fail');
  f.textContent = 'Tessera could not start: ' + e.message;
  f.style.display = 'grid';
});
$('#message').onclick = () => ($('#message').hidden = true);
