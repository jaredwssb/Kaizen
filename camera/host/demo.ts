// This file is only a display and simulated image service. All menu decisions
// go through the compiled C adapter, including clicks on recipe thumbnails.
type Button = 'quick' | 'ok' | 'push' | 'back' | 'left' | 'right' | 'half';
type Menu = Record<Button, () => void> & {
  count(): number;
  active(): number;
  confirming(): number;
  selected(): number;
  applied(): number;
  committed(): number;
  busy(): number;
  failed(): number;
  request(): number;
  complete(token: number, success: number): void;
};

const bytes = Uint8Array.from(atob('__WASM__'), (c) => c.charCodeAt(0));
const menu = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports as unknown as Menu;

// Illustrative CSS grades for the host photo. No camera processing or settings.
const looks = [
  ['Daylight', 'PROVIA · 5500K', 'none'],
  ['Chrome', 'CLASSIC CHROME · 5200K', 'saturate(.52) contrast(1.22) brightness(.91)'],
  ['Golden Hour', 'ASTIA · 7200K', 'sepia(.48) saturate(1.52) hue-rotate(-16deg) contrast(.96)'],
  ['Alpine', 'VELVIA · 4700K', 'hue-rotate(18deg) saturate(1.6) contrast(1.22) brightness(.92)'],
  ['Pastel', 'PRO Neg. Std · 6100K', 'contrast(.72) saturate(.75) brightness(1.24)'],
  ['Silver', 'MONOCHROME · AUTO', 'grayscale(1) contrast(1.38) brightness(.92)'],
  ['Amber', 'SEPIA · AUTO', 'grayscale(1) sepia(.89) contrast(1.23) brightness(.89)'],
];
if (looks.length !== menu.count()) throw new Error('Recipe count differs from the camera');

const element = (id: string) => document.getElementById(id)!;
const scene = element('scene') as HTMLImageElement;
const wheel = document.querySelector<HTMLButtonElement>('.wheel')!;
const quick = document.querySelector<HTMLButtonElement>('.q')!;
const controls = document.querySelectorAll<HTMLButtonElement>('button[data-key]');
const tiles = looks.map(([name, , filter], index) => {
  const tile = document.createElement('button');
  tile.className = 'thumb';
  tile.setAttribute('aria-pressed', 'false');
  tile.setAttribute('aria-label', `Preview C${index + 1} ${name}`);
  const photo = new Image();
  photo.alt = '';
  photo.src = scene.src;
  photo.draggable = false;
  photo.style.filter = filter;
  const label = document.createElement('span');
  label.textContent = `C${index + 1}`;
  tile.append(photo, label);
  tile.onclick = () => turn(index - menu.selected());
  element('strip').append(tile);
  return tile;
});

let failOnce = new URLSearchParams(location.search).get('fail') === '1';
let previousSelection = -1;
let previousApplied = -1;
let previousCommit = -1;
function refresh() {
  const token = menu.request();
  if (token) {
    // One outstanding preview. Completions also drive any queued restoration.
    requestAnimationFrame(() => {
      menu.complete(token, failOnce ? 0 : 1);
      failOnce = false;
      refresh();
    });
  }

  const active = Boolean(menu.active());
  const selected = menu.selected();
  const applied = menu.applied();
  const committed = menu.committed();
  const [name, detail] = looks[selected];
  if (quick.getAttribute('aria-expanded') !== String(active)) {
    quick.setAttribute('aria-expanded', String(active));
    element('heading').textContent = active ? 'FILM RECIPE' : 'AF-S';
    element('mode').textContent = active ? 'Q' : 'A';
    element('menu').hidden = !active;
    element('shoot').hidden = active;
    element('focus').hidden = active;
  }
  if (previousSelection !== selected) {
    element('slot').textContent = `C${selected + 1}`;
    element('name').textContent = name;
    element('detail').textContent = detail;
    tiles[previousSelection]?.setAttribute('aria-pressed', 'false');
    tiles[selected].setAttribute('aria-pressed', 'true');
    previousSelection = selected;
  }
  if (previousCommit !== committed) {
    tiles[previousCommit]?.removeAttribute('aria-current');
    tiles[committed].setAttribute('aria-current', 'true');
    previousCommit = committed;
  }
  if (previousApplied !== applied) {
    scene.style.filter = looks[applied][2];
    element('look').textContent = `C${applied + 1}  ${looks[applied][0]}`;
    previousApplied = applied;
  }
  let message = '';
  if (menu.failed())
    message = active ? 'Preview failed · OK to retry' : 'Restore failed · Q to retry';
  else if (menu.confirming()) message = 'Applying…';
  else if (!active && menu.busy()) message = 'Restoring…';
  if (element('message').textContent !== message) {
    element('message').hidden = !message;
    element('message').textContent = message;
  }
  const status = message || `${active ? 'Preview' : 'Shooting'} C${selected + 1} ${name}`;
  if (element('announce').textContent !== status) element('announce').textContent = status;
}

let rotation = 0;
function turn(steps: number) {
  rotation += steps;
  wheel.style.setProperty('--turn', `${rotation * 3}px`);
  for (let i = 0; i < Math.abs(steps); i++) menu[steps > 0 ? 'right' : 'left']();
  refresh();
}

let lockTimer = 0;
function press(button: Button) {
  if (button === 'left' || button === 'right') return turn(button === 'left' ? -1 : 1);
  menu[button]();
  if (button === 'half') {
    element('focus').classList.add('locked');
    clearTimeout(lockTimer);
    lockTimer = window.setTimeout(() => element('focus').classList.remove('locked'), 800);
  }
  refresh();
}

let dragStart = 0;
let turned = false;
wheel.onpointerdown = (event) => {
  if (event.button !== 0) return;
  wheel.setPointerCapture(event.pointerId);
  dragStart = event.clientX;
  turned = false;
};
wheel.onpointermove = (event) => {
  if (!wheel.hasPointerCapture(event.pointerId)) return;
  const step = Math.max(8, wheel.clientWidth / 6);
  const steps = Math.trunc((event.clientX - dragStart) / step);
  if (!steps) return;
  turned = true;
  dragStart += steps * step;
  turn(steps);
};

for (const control of controls) {
  control.onclick = (event) => {
    if (control === wheel && turned && event.detail !== 0) return;
    press(control.dataset.key as Button);
  };
}
document.addEventListener('click', (event) => {
  if (event.detail && event.target instanceof Element) event.target.closest('button')?.blur();
});
let scroll = 0;
const camera = document.querySelector<HTMLElement>('.camera')!;
camera.addEventListener(
  'wheel',
  (event) => {
    if (!menu.active() || event.ctrlKey) return;
    event.preventDefault();
    const delta = Math.abs(event.deltaX) > Math.abs(event.deltaY) ? event.deltaX : event.deltaY;
    if (Math.sign(delta) !== Math.sign(scroll)) scroll = 0;
    scroll += delta;
    if (event.deltaMode || Math.abs(scroll) >= 42) {
      press(scroll > 0 ? 'right' : 'left');
      scroll = 0;
    }
  },
  { passive: false },
);

const shortcuts: Record<string, Button> = {
  q: 'quick',
  ArrowLeft: 'left',
  ArrowRight: 'right',
  Enter: 'ok',
  Escape: 'back',
  ' ': 'half',
};
document.addEventListener('keydown', (event) => {
  if (event.metaKey || event.ctrlKey || event.altKey) return;
  const button = shortcuts[event.key === 'Q' ? 'q' : event.key];
  if (!button) return;
  if (event.target instanceof HTMLButtonElement && ['Enter', ' '].includes(event.key)) return;
  event.preventDefault();
  if (event.repeat && button !== 'left' && button !== 'right') return;
  press(button);
});

// Start with Q open. The C state itself starts in shooting mode.
press('quick');
