/* The message just above the tray, where people are looking. A problem stays until it is clicked away. */
import { changed } from './state.js';

const box = document.getElementById('message'),
  spoken = document.getElementById('said'); // for screen readers
let timer = 0;
box.onclick = () => (box.hidden = true);

function show(text, { isProblem = false, stays = isProblem } = {}) {
  spoken.textContent = text;
  box.textContent = text;
  box.hidden = false;
  box.classList.toggle('problem', isProblem);
  clearTimeout(timer);
  if (!stays) timer = setTimeout(() => (box.hidden = true), 4500);
}
export const say = (text) => show(text);
export const sayProblem = (text) => show(text, { isProblem: true });

/* For a job that may take a while: the message comes after a moment, and stays until the job calls the function this gives. */
export function sayWaiting(text) {
  const wait = setTimeout(() => show(text, { stays: true }), 200);
  return () => {
    clearTimeout(wait);
    if (box.textContent === text) box.hidden = true;
  };
}

/* Does a job and says what went wrong, if anything did. The bench is drawn again, as the job may have stopped halfway. */
export async function attempt(job) {
  try {
    await job();
  } catch (error) {
    changed();
    sayProblem(error.message);
  }
}
