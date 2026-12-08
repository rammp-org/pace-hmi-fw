// Bundle the virtual chair's pages, each ONE self-contained file (no CDN, works offline): three.js
// + app.js + both consoles' CAD (base_linkage/web/src/assets and STEM_V3/web/src/assets from a
// prototype-fw checkout). ../chair3d.html for the script (the real joystick) and
// ../virtual_joystick.html (opened as a file: + ../hmi_screen.wasm and ../base_sim.wasm inside).
//   npm install && PROTOTYPE_FW=C:/path/to/prototype-fw npm run build
import {build} from 'esbuild';
import {readFileSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const here = (p) => new URL(p, import.meta.url);
const fw = process.env.PROTOTYPE_FW;
if (!fw) throw new Error('set PROTOTYPE_FW to the prototype-fw checkout');
const app = await build({entryPoints: [here('app.js').pathname], bundle: true, format: 'esm', minify: true, write: false, target: 'es2022',
  loader: {'.worker': 'text'}}); // vjoy.worker + chair_local.worker: the virtual joystick's thread, as text
const js = app.outputFiles[0].text.replace(/<\/script/gi, '<\\/script');
const shell = readFileSync(here('shell.html'), 'utf8');
const assets = {
  __BASE_SCENE__: readFileSync(join(fw, 'base_linkage/web/src/assets/scene.json'), 'utf8').trim(),
  __BASE_MESH__: readFileSync(join(fw, 'base_linkage/web/src/assets/mesh.b64'), 'utf8').trim(),
  __STEM_SCENE__: readFileSync(join(fw, 'STEM_V3/web/src/assets/scene.json'), 'utf8').trim(),
  __STEM_MESH__: readFileSync(join(fw, 'STEM_V3/web/src/assets/mesh.gz.b64'), 'utf8').trim(),
  __APP__: js,
};
// Two pages: the script's (the real joystick) and the virtual joystick's (opened as a file: the
// joystick's screens and the base firmware's pose code are in it, base64).
const pages = {
  'chair3d.html': {
    __MODE__: 'script', __TITLE__: 'Virtual chair · real joystick', __H1__: 'Virtual chair',
    __SUB__: 'Lift Drive base + STEM seat, driven by the real joystick (virtual_chair.py)',
    __HMI_WASM__: '', __BASE_WASM__: '',
  },
  'virtual_joystick.html': {
    __MODE__: 'virtual', __TITLE__: 'Virtual joystick · virtual chair', __H1__: 'Virtual joystick',
    __SUB__: 'The joystick\'s own screens driving the virtual chair, all in this page',
    __HMI_WASM__: readFileSync(here('../hmi_screen.wasm')).toString('base64'),
    __BASE_WASM__: readFileSync(here('../base_sim.wasm')).toString('base64'),
  },
};
for (const [name, fill] of Object.entries(pages)) {
  let html = shell;
  for (const [k, v] of Object.entries({...fill, ...assets})) {
    if (!html.includes(k)) throw new Error(`shell.html has no ${k} placeholder`);
    html = html.split(k).join('\u0000').replace(/\u0000/g, () => v); // every occurrence, no $-patterns
  }
  writeFileSync(here('../' + name), html);
  console.log(`${name}: ${(html.length / 1e6).toFixed(2)} MB`);
}
