// cui_key values (include/cui/cui.h) for KeyboardEvent.code, and the cursor names for cui_cursor.
// The same table as the docs site's preview.js (which cannot be imported: it builds DOM at load).
export const MODKEYS = new Set(['Shift', 'Control', 'Alt', 'Meta']);
export const KEYS = { Tab: 1, Enter: 2, NumpadEnter: 2, Escape: 3, Backspace: 4, Delete: 5, Space: 6,
  ArrowLeft: 7, ArrowRight: 8, ArrowUp: 9, ArrowDown: 10, Home: 11, End: 12, PageUp: 13, PageDown: 14,
  Minus: 51, Equal: 52, Comma: 53, Period: 54, Slash: 55,
  BracketLeft: 68, BracketRight: 69, Semicolon: 70, Quote: 71, Backslash: 72, Backquote: 73 };
for (let i = 0; i < 26; i++) KEYS['Key' + String.fromCharCode(65 + i)] = 15 + i;
for (let i = 0; i < 10; i++) { KEYS['Digit' + i] = 41 + i; KEYS['Numpad' + i] = 41 + i; }
for (let i = 1; i <= 12; i++) KEYS['F' + i] = 55 + i;
export const CURSORS = ['default', 'pointer', 'text', 'ew-resize', 'ns-resize', 'move', 'not-allowed'];
