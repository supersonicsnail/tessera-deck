/* Starts the workbench: loads the keys, fills the tray, and keeps an eye on the connection. */
import './closing.js';
import './finder.js';
import { fitWindow, wake } from './frame.js';
import { drawHands } from './hands.js';
import { layOutTray } from './layout.js';
import { pages } from './model.js';
import { dropIn } from './motion.js';
import { drawPaper } from './paper.js';
import { trayParts } from './parts.js';
import * as pc from './pc.js';
import './pointer.js';
import { bench, changed, connect } from './state.js';
import { matchTiles } from './tiles.js';

const FONT_WAIT = 1500,
  STATUS_INTERVAL = 4000;

/* Words are painted into pictures, so the font has to be there first. */
function loadFonts() {
  const fonts = ['500', '600', '700'].map((weight) => document.fonts.load(`${weight} 14px Rubik`));
  return Promise.race([Promise.all(fonts), new Promise((done) => setTimeout(done, FONT_WAIT))]);
}

async function watchConnection() {
  const link = await pc.status().catch(() => 'off');
  if (link !== bench.link) {
    bench.link = link;
    changed();
  }
  setTimeout(watchConnection, STATUS_INTERVAL);
}

async function start() {
  Object.assign(bench, await pc.load());
  bench.page = pages(bench.config)[0];
  await loadFonts();
  bench.tray = layOutTray(trayParts());
  matchTiles();
  dropIn();
  connect({ paper: drawPaper, hands: drawHands, picture: wake });
  fitWindow();
  changed();
  setTimeout(watchConnection, STATUS_INTERVAL);
}

start().catch((error) => {
  const box = document.getElementById('fail');
  box.textContent = 'Tessera could not start: ' + error.message;
  box.hidden = false;
});
