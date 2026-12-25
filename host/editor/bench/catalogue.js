/* Useful keys that are not programs, with the words people use for them. */
export const BLUE = '#64B5F6',
  CYAN = '#4DD0E1',
  GREEN = '#35D07F',
  PURPLE = '#B388FF',
  ORANGE = '#FFB74D',
  RED = '#FF8A80',
  GREY = '#90A4AE';

export const hot = (label, icon, color, keys) => ({ label, icon, color, actions: [{ type: 'hotkey', keys }] });
export const open = (label, icon, color, target) => ({ label, icon, color, actions: [{ type: 'open', target }] });
export const audio = (label, icon, color, target, op) => ({
  label,
  icon,
  color,
  actions: [{ type: 'audio', target, op, ...(op === 'toggle' ? {} : { step: 5 }) }],
});
const widget = (label, icon, live) => ({ label, icon, color: CYAN, span: 2, live, actions: [] });
const win = (label, icon, op) => ({ label, icon, color: GREY, actions: [{ type: 'window', op }] });

export function timerKey(seconds) {
  const label = seconds % 60 ? `${seconds} sec` : seconds % 3600 ? `${seconds / 60} min` : `${seconds / 3600} hour`;
  const name = `timer-${seconds}`,
    full = `${label} timer`;
  return {
    label: full.length <= 14 ? full : label,
    icon: 'lc:e1e0',
    color: ORANGE,
    span: 2,
    live: `timer:${name}`,
    actions: [{ type: 'timer', name, op: 'toggle', seconds, notify: `${full} finished`, sound: true }],
    hold_actions: [{ type: 'timer', name, op: 'stop' }],
  };
}

const LIST = [
  ['This PC', 'lock computer away', hot('Lock PC', 'lc:e10b', GREY, 'win+l')],
  [
    'This PC',
    'sleep suspend standby',
    {
      label: 'Sleep',
      icon: 'lc:e11e',
      color: PURPLE,
      confirm: true,
      actions: [{ type: 'shell', command: 'rundll32.exe powrprof.dll,SetSuspendState 0,1,0' }],
    },
  ],
  ['This PC', 'screen capture snip picture snipping', hot('Screenshot', 'lc:e064', GREEN, 'win+shift+s')],
  ['This PC', 'record screen video game bar', hot('Record screen', 'lc:e1a5', RED, 'win+alt+r')],
  ['This PC', 'show desktop hide windows', hot('Show desktop', 'lc:e11d', BLUE, 'win+d')],
  ['This PC', 'task manager processes', hot('Task Manager', 'lc:e038', GREY, 'ctrl+shift+esc')],
  ['This PC', 'search find', hot('Search', 'lc:e151', BLUE, 'win+s')],
  ['This PC', 'project second screen monitor display', hot('Displays', 'lc:e066', BLUE, 'win+p')],
  ['This PC', 'notifications centre alerts', hot('Notifications', 'lc:e059', ORANGE, 'win+n')],
  ['Sound', 'louder sound up', audio('Volume up', 'lc:e1ab', GREEN, 'speaker', 'up')],
  ['Sound', 'quieter sound down', audio('Volume down', 'lc:e1aa', GREEN, 'speaker', 'down')],
  ['Sound', 'mute sound silence speaker volume', audio('Mute sound', 'lc:e1ac', RED, 'speaker', 'toggle')],
  ['Sound', 'mic mute microphone', audio('Mute mic', 'lc:e119', RED, 'mic', 'toggle')],
  ['Music', 'play pause music media', hot('Play or pause', 'lc:e13c', PURPLE, 'playpause')],
  ['Music', 'next track song skip', hot('Next track', 'lc:e160', PURPLE, 'medianext')],
  ['Music', 'previous track song back', hot('Previous track', 'lc:e15f', PURPLE, 'mediaprev')],
  ['Live', 'timer countdown pomodoro focus', timerKey(1500)],
  ['Live', 'timer countdown tea', timerKey(300)],
  ['Live', 'time clock', widget('Clock', 'lc:e087', 'clock')],
  ['Live', 'cpu processor load usage', widget('Processor', 'lc:e0a9', 'cpu')],
  ['Live', 'ram memory usage', widget('Memory', 'lc:e445', 'ram')],
  ['Live', 'gpu graphics card usage', widget('Graphics card', 'lc:e1bf', 'gpu')],
  ['Live', 'date day today', widget('Date', 'lc:e063', 'date')],
  ['Editing', 'copy', hot('Copy', 'lc:e09e', BLUE, 'ctrl+c')],
  ['Editing', 'cut', hot('Cut', 'lc:e14e', BLUE, 'ctrl+x')],
  ['Editing', 'paste', hot('Paste', 'lc:e3e8', BLUE, 'ctrl+v')],
  ['Editing', 'undo', hot('Undo', 'lc:e2a1', BLUE, 'ctrl+z')],
  ['Editing', 'redo', hot('Redo', 'lc:e2a0', BLUE, 'ctrl+y')],
  ['Editing', 'save', hot('Save', 'lc:e14d', BLUE, 'ctrl+s')],
  ['Editing', 'clipboard history', hot('Clipboard history', 'lc:e086', BLUE, 'win+v')],
  ['Editing', 'emoji smiley symbols', hot('Emoji', 'lc:e164', ORANGE, 'win+period')],
  ['Windows', 'minimise minimize window', win('Minimise window', 'lc:e11b', 'minimize')],
  ['Windows', 'maximise maximize window', win('Maximise window', 'lc:e113', 'maximize')],
  ['Windows', 'close window quit', win('Close window', 'lc:e1b2', 'close')],
  ['Windows', 'next monitor move window', win('Other monitor', 'lc:e049', 'next_monitor')],
  ['Open', 'settings options', open('Settings', 'lc:e154', GREY, 'ms-settings:')],
  ['Open', 'night light blue warm', open('Night light', 'lc:e299', ORANGE, 'ms-settings:nightlight')],
  ['Open', 'bluetooth headphones', open('Bluetooth', 'lc:e05c', BLUE, 'ms-settings:bluetooth')],
  ['Open', 'wifi wi-fi internet network', open('Wi-Fi', 'lc:e1ae', BLUE, 'ms-settings:network-wifi')],
  ['Open', 'recycle bin rubbish trash deleted', open('Recycle Bin', 'lc:e18e', GREY, 'shell:RecycleBinFolder')],
  ['Open', 'downloads folder', open('Downloads', 'lc:e0b2', GREEN, 'shell:Downloads')],
  ['Open', 'calculator sums', open('Calculator', 'lc:e1bc', GREY, 'calc.exe')],
];
export const catalogue = () => LIST.map(([group, words, key]) => ({ group, words, key: structuredClone(key) }));
