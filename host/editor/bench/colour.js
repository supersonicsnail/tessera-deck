const colours = {};
/* '#rrggbb' as three numbers from 0 to 1; such a list is passed on as it is. */
export function rgb(colour) {
  if (Array.isArray(colour)) return colour;
  return (colours[colour] ??= [1, 3, 5].map((i) => parseInt(colour.slice(i, i + 2), 16) / 255));
}
