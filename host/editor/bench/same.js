/* Text that is equal for equal values, whatever order their fields were written in. */
export function stable(value) {
  if (Array.isArray(value)) return `[${value.map(stable).join()}]`;
  if (!value || typeof value !== 'object') return JSON.stringify(value) ?? 'null';
  return `{${Object.keys(value)
    .sort()
    .filter((name) => value[name] !== undefined)
    .map((name) => `${name}:${stable(value[name])}`)
    .join()}}`;
}

export const same = (a, b) => stable(a) === stable(b);
