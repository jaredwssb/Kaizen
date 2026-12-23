// This file is only a display and simulated image service. All menu decisions
// go through the compiled C adapter, including clicks on recipe thumbnails.
type Button = 'quick' | 'ok' | 'push' | 'back' | 'left' | 'right' | 'half';
type Menu = Record<Button, () => void> & {
  memory: WebAssembly.Memory;
  layout(): number;
  label(slot: number): number;
  thumbnails(): number;
  frame(): number;
  dirty(): number;
  draw(): number;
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

// The same host-only SVG grades are applied to the photo and the input
// thumbnails. WebKit does not consistently implement canvas context filters.
function grade(saturation: number, contrast: number, brightness: number, tint = '', hue = 0) {
  const slope = contrast * brightness;
  const offset = ((1 - contrast) * brightness) / 2;
  const rgb = ['R', 'G', 'B'].map(
    (channel) => `<feFunc${channel} type="linear" slope="${slope}" intercept="${offset}"/>`,
  );
  return (
    tint +
    `<feColorMatrix type="saturate" values="${saturation}"/>` +
    `<feColorMatrix type="hueRotate" values="${hue}"/>` +
    `<feComponentTransfer>${rgb.join('')}</feComponentTransfer>`
  );
}
function sepia(amount: number) {
  const values = [
    0.393, 0.769, 0.189, 0, 0, 0.349, 0.686, 0.168, 0, 0, 0.272, 0.534, 0.131, 0, 0, 0, 0, 0, 1, 0,
  ].map((v, i) => amount * v + (i % 6 === 0 ? 1 - amount : 0));
  return `<feColorMatrix values="${values.join(' ')}"/>`;
}
const grades = [
  grade(1, 1, 1),
  grade(0.52, 1.22, 0.91),
  grade(1.52, 0.96, 1, sepia(0.48), -16),
  grade(1.6, 1.22, 0.92, '', 18),
  grade(0.75, 0.72, 1.24),
  grade(0, 1.38, 0.92),
  grade(1, 1.23, 0.89, sepia(0.89)),
].map(
  (effect, i) => `<filter id="grade${i}" color-interpolation-filters="sRGB">${effect}</filter>`,
);
if (grades.length !== menu.count()) throw new Error('Recipe count differs from the camera');

const element = (id: string) => document.getElementById(id)!;
const scene = element('scene') as HTMLImageElement;
const wheel = document.querySelector<HTMLButtonElement>('.wheel')!;
const quick = document.querySelector<HTMLButtonElement>('.q')!;
const controls = document.querySelectorAll<HTMLButtonElement>('button[data-key]');
const canvas = element('overlay') as HTMLCanvasElement;
const memory = menu.memory.buffer;
const [width, height, thumbW, thumbH, tileX, tileY, step] = new Uint16Array(
  memory,
  menu.layout(),
  7,
);
canvas.width = width;
canvas.height = height;
const context = canvas.getContext('2d')!;
const frame = new ImageData(
  new Uint8ClampedArray(memory, menu.frame(), width * height * 4),
  width,
  height,
);
const rects = new Uint16Array(memory, menu.dirty(), (menu.count() + 1) * 4);
const names = grades.map((_, i) => {
  const bytes = new Uint8Array(memory, menu.label(i));
  return new TextDecoder().decode(bytes.subarray(0, bytes.indexOf(0)));
});
element('grades').innerHTML = grades.join('');

// Only the hit targets and accessible names live in the DOM.
const tiles = names.map((name, index) => {
  const tile = document.createElement('button');
  tile.className = 'thumb';
  tile.setAttribute('aria-pressed', 'false');
  tile.setAttribute('aria-label', `Preview C${index + 1} ${name}`);
  tile.style.left = `${(100 * (tileX + step * index)) / width}%`;
  tile.style.top = `${(100 * tileY) / height}%`;
  tile.style.width = `${(100 * thumbW) / width}%`;
  tile.style.height = `${(100 * thumbH) / height}%`;
  tile.onclick = () => turn(index - menu.selected());
  element('strip').append(tile);
  return tile;
});

async function prepareThumbnails() {
  const scratch = document.createElement('canvas');
  scratch.width = thumbW;
  scratch.height = thumbH;
  const ctx = scratch.getContext('2d', { willReadFrequently: true })!;
  const size = thumbW * thumbH * 4;
  const output = new Uint8Array(memory, menu.thumbnails(), size * menu.count());
  await Promise.all(
    grades.map(async (filter, i) => {
      const photo = new Image();
      const svg = `<svg xmlns="http://www.w3.org/2000/svg" width="${thumbW}" height="${thumbH}">
      ${filter}<image width="100%" height="100%" preserveAspectRatio="xMinYMid slice"
        filter="url(#grade${i})" href="${scene.src}"/></svg>`;
      photo.src = 'data:image/svg+xml,' + encodeURIComponent(svg);
      await photo.decode();
      ctx.drawImage(photo, 0, 0);
      output.set(ctx.getImageData(0, 0, thumbW, thumbH).data, i * size);
    }),
  );
}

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
  const name = names[selected];
  const count = menu.draw();
  for (let i = 0; i < count * 4; i += 4)
    context.putImageData(frame, 0, 0, rects[i], rects[i + 1], rects[i + 2], rects[i + 3]);
  if (quick.getAttribute('aria-expanded') !== String(active)) {
    quick.setAttribute('aria-expanded', String(active));
    element('heading').textContent = active ? 'FILM RECIPE' : 'AF-S';
    element('mode').textContent = active ? 'Q' : 'A';
    element('menu').hidden = !active;
    element('shoot').hidden = active;
    element('focus').hidden = active;
  }
  if (previousSelection !== selected) {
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
    scene.style.filter = applied === 0 ? 'none' : `url(#grade${applied})`;
    element('look').textContent = `C${applied + 1}  ${names[applied]}`;
    previousApplied = applied;
  }
  let message = '';
  if (menu.failed())
    message = active ? 'Preview failed · OK to retry' : 'Restore failed · Q to retry';
  else if (menu.confirming()) message = 'Applying…';
  else if (!active && menu.busy()) message = 'Restoring…';
  if (element('message').textContent !== message) {
    element('message').hidden = active || !message;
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
camera.inert = true;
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
  if (camera.inert || event.metaKey || event.ctrlKey || event.altKey) return;
  const button = shortcuts[event.key === 'Q' ? 'q' : event.key];
  if (!button) return;
  if (event.target instanceof HTMLButtonElement && ['Enter', ' '].includes(event.key)) return;
  event.preventDefault();
  if (event.repeat && button !== 'left' && button !== 'right') return;
  press(button);
});

// Load images once, before the first C draw.
prepareThumbnails()
  .then(() => {
    press('quick');
    camera.inert = false;
  })
  .catch((error) => {
    element('message').hidden = false;
    element('message').textContent = 'Unable to prepare thumbnails';
    console.error(error);
  });
