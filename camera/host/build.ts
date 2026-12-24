// Bundle a file:// demo with no server, network requests or runtime dependencies.
import { readFileSync, writeFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';

const [output, wasm, photo, ...album] = process.argv.slice(2);
const source = (file: string) => readFileSync(new URL(file, import.meta.url), 'utf8');
const data = (path: string) => readFileSync(path).toString('base64');
const script = stripTypeScriptTypes(source('demo.ts')).replace('__WASM__', () => data(wasm))
  .replace("['__ALBUM__']", () => JSON.stringify(album.map(data)));
const html = source('demo.html')
  .replace('/* STYLE */', () => source('demo.css'))
  .replace('__PHOTO__', () => data(photo))
  .replace('<!-- SCRIPT -->', () => `<script>\n${script}\n</script>`);
writeFileSync(output, html);
