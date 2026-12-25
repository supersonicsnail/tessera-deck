/* The last change is still being saved when someone closes the window right after it. */
import { isUnsaved, saveNow } from './history.js';

/* The Tessera window (host/platform_windows/editor_window.py) asks this before it closes. True: something would be lost. */
globalThis.flushBeforeClose = () => {
  document.activeElement?.blur(); // a name that is being written counts too
  return saveNow();
};

/* A browser tab asks by itself. */
addEventListener('beforeunload', (event) => {
  document.activeElement?.blur();
  if (isUnsaved()) event.preventDefault();
});
