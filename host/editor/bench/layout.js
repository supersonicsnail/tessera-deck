/* Where everything lies on the bench, in bench units (see view.js). Places on the panel are counted from 0 here. */
import { COLUMNS, COUNT } from './model.js';

export const TILE = { width: 88, height: 98, depth: 30 };
export const PANEL = { left: 172, top: 94, width: 840, height: 514 };
export const GRID = { left: 322, top: 136, column: 97, row: 112 };
export const TILE_Z = 5 + TILE.depth / 2; // the middle of a tile that lies in its place
export const SCREEN_LIST = { x: 246, hiddenX: 88, top: 136, step: 64, width: 124, height: 56 };
export const MAT = { left: 1030, top: 94, width: 318, height: 342, tileX: 1189, tileY: 284 }; // for a key that is turned over
export const OFFSTAGE = { x: 1450, y: 532, z: TILE.depth * 2.5 }; // where new tiles come from and old ones go
export const TRAY = { left: 12, top: 619, width: 1342, height: 143, cellWidth: 75, cellHeight: 54, edge: 8 };
export const AERIAL = { x: 262, y: 87 };
export const USB = { x: 905, y: 73 };
export const UNDO_KNOB = { x: 46, y: 44 };
export const SOUND_SWITCH = { x: 122, y: 44 };

export const PLACES = Array.from({ length: COUNT }, (_, place) => place);

/* The middle of a place on the panel. */
export const placeCentre = (place) => [
  GRID.left + GRID.column * ((place % COLUMNS) + 0.5),
  GRID.top + GRID.row * (Math.floor(place / COLUMNS) + 0.5),
];
/* The middle of a tile that starts in a place and may be several places wide. */
export function tileCentre(place, span) {
  const [x, y] = placeCentre(place);
  return [x + ((span - 1) * GRID.column) / 2, y];
}
export const tileWidth = (span) => TILE.width + (span - 1) * GRID.column;
export const screenY = (index) => SCREEN_LIST.top + SCREEN_LIST.step * (index + 0.5);
export const isOnMat = (x, y) =>
  x > MAT.left && x < MAT.left + MAT.width && y > MAT.top - 20 && y < MAT.top + MAT.height;
export const isOffPanel = (x, y) =>
  x < PANEL.left || x > PANEL.left + PANEL.width || y < PANEL.top - 20 || y > PANEL.top + PANEL.height - 4;

/* Gives every part its cell. `compartments` is a list of {kind, columns, parts}. */
export function layOutTray(compartments) {
  const cells = {};
  let left = TRAY.left + TRAY.edge;
  const groups = compartments.map(({ kind, columns, parts }) => {
    const group = { kind, parts, left };
    parts.forEach((id, i) => {
      cells[id] = [
        left + TRAY.cellWidth * ((i % columns) + 0.5),
        TRAY.top + 41 + Math.floor(i / columns) * TRAY.cellHeight,
      ];
    });
    left += columns * TRAY.cellWidth + 10;
    return group;
  });
  return { groups, cells };
}
