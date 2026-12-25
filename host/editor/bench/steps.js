/* What a tap on a key runs. A key such as Mic has states ("live" and "muted"), and each of them may have its own steps;
   one that has none uses the steps of the key itself. */
import { same } from './same.js';

const hasOwn = (state) => !!state.actions;

/* One list of steps for each state; a key without states has one list. */
const listsOf = ({ actions = [], states }) =>
  states?.length ? states.map((state) => state.actions || actions) : [actions];

/* The steps, when every state runs the same ones. Null when that depends on the state. */
export function stepsOf(key) {
  const [first, ...others] = listsOf(key);
  return others.every((steps) => same(steps, first)) ? first : null;
}

/* [{label, steps}], for a key whose steps depend on its state. */
export const stepsByState = (key) =>
  key.states.map(({ label }, i) => ({ label: label || `State ${i + 1}`, steps: listsOf(key)[i] }));

/* The changes that do the same to the steps of every state. */
function changeSteps({ actions = [], states }, change) {
  if (!states?.length) return { actions: change(actions) };
  return {
    states: states.map((state) => (hasOwn(state) ? { ...state, actions: change(state.actions) } : state)),
    ...(states.every(hasOwn) ? {} : { actions: change(actions) }),
  };
}
export const addSteps = (key, more) => changeSteps(key, (steps) => [...steps, ...more]);
export const removeLastStep = (key) => changeSteps(key, (steps) => steps.slice(0, -1));

/* Only when it is the same step in every state, and not the only one. */
export function canRemoveLastStep(key) {
  const lists = listsOf(key);
  return lists.every((steps) => steps.length > 1 && same(steps.at(-1), lists[0].at(-1)));
}
export const runsCommand = (key) => listsOf(key).some((steps) => steps.some((step) => step.type === 'shell'));

/* The panel shows the names of the states, so those get the new name too. */
export const newName = ({ states }, label) => ({
  label,
  ...(states?.length ? { states: states.map((state) => ({ ...state, label })) } : {}),
});
