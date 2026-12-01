// Checks the page's choice of graphics API (game/web/wwwroot/graphics.js) for every combination of what a browser
// offers. Run with: node --test game/web/tests/graphics.test.mjs
import assert from 'node:assert/strict';
import { test } from 'node:test';

import {
  DEFAULT_GRAPHICS_POLICY,
  WEBGL2,
  WEBGPU,
  decideGraphics,
  describeFailure,
  isFallbackReason,
  isPhoneBrowser,
  isSoftwareRendererName,
  makeDeviceArguments,
  makeGraphicsArguments,
  probeWebGL2,
  probeWebGPU,
  readGraphicsArguments,
} from '../wwwroot/graphics.js';

const BOTH = { ...DEFAULT_GRAPHICS_POLICY, backends: [WEBGPU, WEBGL2] };
const WEBGL2_ONLY = { ...DEFAULT_GRAPHICS_POLICY, backends: [WEBGL2] };
const HARDWARE_WEBGPU = { isUsable: true };
const SOFTWARE_WEBGPU = { isUsable: false, reason: 'software_adapter' };
const HARDWARE_WEBGL2 = { isUsable: true };
const SOFTWARE_WEBGL2 = { isUsable: false, problem: 'webgl2_software' };
const NO_WEBGL2 = { isUsable: false, problem: 'webgl2_missing' };

function decide(policy, webgpu, webgl2, forced = null) {
  return decideGraphics({ policy, forced, webgpu, webgl2 });
}

/// A page's global object whose WebGPU gives `adapter` (or throws `error`) when asked.
function makeWebGPUPage(adapter, { error = null, isSecureContext = true } = {}) {
  const gpu = { requestAdapter: async () => { if (error) { throw error; } return adapter; } };
  return { isSecureContext, navigator: { gpu } };
}

/// A WebGL 2 context named `renderer` that offers `extensions`.
function makeWebGL2Context(renderer, extensions) {
  const RENDERER = 0x1f01;
  return {
    RENDERER,
    getParameter: (parameter) => (parameter === RENDERER ? renderer : null),
    getExtension: (name) => (extensions.includes(name) || name === 'WEBGL_lose_context' ? { loseContext() {} } : null),
    getSupportedExtensions: () => extensions,
  };
}

/// A context factory that gives `hardware` where the page refuses software contexts, `software` elsewhere.
function makeContextFactory(hardware, software) {
  return (attributes) => (attributes.failIfMajorPerformanceCaveat ? hardware : software);
}

const FULL_WEBGL2_EXTENSIONS = ['EXT_color_buffer_float', 'WEBGL_compressed_texture_s3tc', 'EXT_texture_compression_rgtc'];

test('WebGPU on the graphics card wins wherever the build allows it', () => {
  assert.deepEqual(decide(BOTH, HARDWARE_WEBGPU, HARDWARE_WEBGL2), { backend: WEBGPU, reason: 'none' });
  assert.deepEqual(decide(DEFAULT_GRAPHICS_POLICY, HARDWARE_WEBGPU, undefined), { backend: WEBGPU, reason: 'none' });
});

test('WebGL 2 stands in with the reason WebGPU is unavailable', () => {
  for (const reason of ['insecure_page', 'api_missing', 'no_adapter', 'device_failed', 'software_adapter']) {
    assert.deepEqual(decide(BOTH, { isUsable: false, reason }, HARDWARE_WEBGL2), { backend: WEBGL2, reason });
    assert.ok(isFallbackReason(reason));
  }
});

test('an API without the graphics card counts as unavailable', () => {
  assert.deepEqual(decide(BOTH, SOFTWARE_WEBGPU, HARDWARE_WEBGL2), { backend: WEBGL2, reason: 'software_adapter' });
  const neither = decide(BOTH, SOFTWARE_WEBGPU, SOFTWARE_WEBGL2);
  assert.deepEqual(neither, { backend: null, reason: 'software_adapter', webgl2Problem: 'webgl2_software' });
  assert.match(describeFailure(neither),
    /WebGPU would draw without the graphics card\. .*WebGL 2 would draw without the graphics card\. Turn on hardware acceleration/);
  assert.deepEqual(decide(DEFAULT_GRAPHICS_POLICY, SOFTWARE_WEBGPU, undefined),
    { backend: null, reason: 'software_adapter', webgl2Problem: undefined });
  assert.match(describeFailure(decide(WEBGL2_ONLY, undefined, SOFTWARE_WEBGL2)), /Turn on hardware acceleration/);
  assert.ok(isSoftwareRendererName('Google SwiftShader') && isSoftwareRendererName('Microsoft Basic Render Driver'));
  assert.ok(!isSoftwareRendererName('ANGLE (NVIDIA, NVIDIA GeForce RTX 4090 Direct3D11 vs_5_0 ps_5_0, D3D11)'));
});

test('the WebGPU probe takes only an adapter on the graphics card', async () => {
  assert.deepEqual(await probeWebGPU({ isSecureContext: false }), { isUsable: false, reason: 'insecure_page' });
  assert.deepEqual(await probeWebGPU({ isSecureContext: true, navigator: {} }), { isUsable: false, reason: 'api_missing' });
  assert.deepEqual(await probeWebGPU(makeWebGPUPage(null)), { isUsable: false, reason: 'no_adapter' });
  assert.deepEqual(await probeWebGPU(makeWebGPUPage(null, { error: new Error('blocked') })),
    { isUsable: false, reason: 'no_adapter' });
  const fallback = { info: { vendor: 'google', isFallbackAdapter: true } };
  assert.deepEqual(await probeWebGPU(makeWebGPUPage(fallback)), { isUsable: false, reason: 'software_adapter' });
  const basicRender = { info: { vendor: 'microsoft', description: 'Microsoft Basic Render Driver', isFallbackAdapter: false } };
  assert.deepEqual(await probeWebGPU(makeWebGPUPage(basicRender)), { isUsable: false, reason: 'software_adapter' });
  const hardware = { info: { vendor: 'nvidia', architecture: 'lovelace', isFallbackAdapter: false } };
  const usable = await probeWebGPU(makeWebGPUPage(hardware));
  assert.equal(usable.isUsable, true);
  assert.equal(usable.adapter, hardware);
  assert.equal(usable.name, 'nvidia lovelace');
});

test('the WebGL 2 probe takes only a context on the graphics card that renders to float images', () => {
  assert.deepEqual(probeWebGL2(makeContextFactory(null, null)), { isUsable: false, problem: 'webgl2_missing' });
  const software = makeWebGL2Context('Google SwiftShader', FULL_WEBGL2_EXTENSIONS);
  assert.deepEqual(probeWebGL2(makeContextFactory(null, software)), { isUsable: false, problem: 'webgl2_software' });
  assert.deepEqual(probeWebGL2(makeContextFactory(software, software)), { isUsable: false, problem: 'webgl2_software' });
  const noFloat = makeWebGL2Context('ANGLE (NVIDIA)', ['WEBGL_compressed_texture_s3tc']);
  assert.deepEqual(probeWebGL2(makeContextFactory(noFloat, noFloat)), { isUsable: false, problem: 'webgl2_float_targets' });
  const hardware = makeWebGL2Context('ANGLE (NVIDIA)', FULL_WEBGL2_EXTENSIONS);
  const usable = probeWebGL2(makeContextFactory(hardware, hardware));
  assert.equal(usable.isUsable, true);
  assert.equal(usable.name, 'ANGLE (NVIDIA)');
  assert.deepEqual([...usable.textureSets], ['bc']);
});

test('a WebGL 2 only build starts WebGL 2 without a fallback reason', () => {
  assert.deepEqual(decide(WEBGL2_ONLY, undefined, HARDWARE_WEBGL2), { backend: WEBGL2, reason: 'none' });
  assert.equal(isFallbackReason('none'), false);
});

test('neither API: no backend, with both reasons for the error screen', () => {
  const choice = decide(BOTH, { isUsable: false, reason: 'no_adapter' }, NO_WEBGL2);
  assert.deepEqual(choice, { backend: null, reason: 'no_adapter', webgl2Problem: 'webgl2_missing' });
  assert.match(describeFailure(choice), /turned WebGPU off.*does not offer WebGL 2.*hardware acceleration/);
  const webgpuOnly = decide(DEFAULT_GRAPHICS_POLICY, { isUsable: false, reason: 'api_missing' }, undefined);
  assert.deepEqual(webgpuOnly, { backend: null, reason: 'api_missing', webgl2Problem: undefined });
  assert.equal(describeFailure(webgpuOnly), 'This browser does not offer WebGPU. Update the browser, or play in a browser that offers WebGPU.');
  const noFloatTargets = decide(WEBGL2_ONLY, undefined, { isUsable: false, problem: 'webgl2_float_targets' });
  assert.match(describeFailure(noFloatTargets), /floating-point images the game renders to\. Update the browser and the graphics driver\./);
});

test('the address forces an API the build ships, and nothing else', () => {
  assert.deepEqual(decide(BOTH, HARDWARE_WEBGPU, HARDWARE_WEBGL2, WEBGL2), { backend: WEBGL2, reason: 'forced' });
  assert.equal(isFallbackReason('forced'), false);
  assert.deepEqual(decide(BOTH, SOFTWARE_WEBGPU, HARDWARE_WEBGL2, WEBGPU), { backend: null, reason: 'software_adapter' });
  assert.deepEqual(decide(BOTH, HARDWARE_WEBGPU, SOFTWARE_WEBGL2, WEBGL2),
    { backend: null, reason: 'forced', webgl2Problem: 'webgl2_software' });
  assert.deepEqual(decide(DEFAULT_GRAPHICS_POLICY, HARDWARE_WEBGPU, undefined, WEBGL2), { backend: WEBGPU, reason: 'none' });
  assert.deepEqual(decide(BOTH, HARDWARE_WEBGPU, NO_WEBGL2, WEBGL2),
    { backend: null, reason: 'forced', webgl2Problem: 'webgl2_missing' });
});

test('the page reads the forced API from graphics= or the engine arguments and passes its own', () => {
  assert.deepEqual(readGraphicsArguments('?graphics=webgl2&arg=--log-level&arg=trace'),
    { args: ['--log-level', 'trace'], forced: WEBGL2 });
  assert.deepEqual(readGraphicsArguments('?arg=--graphics&arg=webgl2&arg=--novsync'), { args: ['--novsync'], forced: WEBGL2 });
  assert.deepEqual(readGraphicsArguments('?arg=--graphics=webgpu&arg=--graphics-fallback&arg=forced'), { args: [], forced: WEBGPU });
  assert.deepEqual(readGraphicsArguments('?graphics=vulkan'), { args: [], forced: null });
  assert.deepEqual(makeGraphicsArguments({ backend: WEBGPU, reason: 'none' }), ['--graphics', WEBGPU]);
  assert.deepEqual(makeGraphicsArguments({ backend: WEBGL2, reason: 'no_adapter' }),
    ['--graphics', WEBGL2, '--graphics-fallback', 'no_adapter']);
  assert.deepEqual(makeGraphicsArguments({ backend: WEBGL2, reason: 'none' }), ['--graphics', WEBGL2]);
});

test('the page tells the game it runs in the browser of a phone or tablet', () => {
  const ANDROID_CHROME = 'Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/158.0.0.0 Mobile Safari/537.36';
  const ANDROID_TABLET = 'Mozilla/5.0 (Linux; Android 14; SM-X910) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/158.0.0.0 Safari/537.36';
  const IPHONE = 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_7 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.7 Mobile/15E148 Safari/604.1';
  const MAC = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.7 Safari/605.1.15';
  const WINDOWS = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/158.0.0.0 Safari/537.36';
  const DESKTOP_SITE = 'Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/158.0.0.0 Safari/537.36';
  const CHROMEBOOK = 'Mozilla/5.0 (X11; CrOS x86_64 14541.0.0) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/158.0.0.0 Safari/537.36';
  assert.equal(isPhoneBrowser({ userAgent: ANDROID_CHROME, userAgentData: { mobile: true } }), true);
  assert.equal(isPhoneBrowser({ userAgent: ANDROID_TABLET, userAgentData: { mobile: false } }), true, 'an Android tablet');
  assert.equal(isPhoneBrowser({ userAgent: IPHONE }), true);
  assert.equal(isPhoneBrowser({ userAgent: MAC, maxTouchPoints: 5 }), true, 'an iPad, which names itself a Mac');
  assert.equal(isPhoneBrowser({ userAgent: MAC, maxTouchPoints: 0 }), false);
  assert.equal(isPhoneBrowser({ userAgent: WINDOWS, userAgentData: { mobile: false }, maxTouchPoints: 10 }), false,
    'a computer with a touch screen');
  assert.equal(isPhoneBrowser({ userAgent: DESKTOP_SITE, userAgentData: { mobile: false, platform: 'Android' }, maxTouchPoints: 5 }),
    true, 'an Android tablet showing the desktop site');
  assert.equal(isPhoneBrowser({ userAgent: DESKTOP_SITE, maxTouchPoints: 5 }), true,
    'and one whose browser gives no hints');
  assert.equal(isPhoneBrowser({ userAgent: DESKTOP_SITE, userAgentData: { mobile: false, platform: 'Linux' } }), false,
    'a Linux computer');
  assert.equal(isPhoneBrowser({ userAgent: CHROMEBOOK, userAgentData: { mobile: false, platform: 'Chrome OS' }, maxTouchPoints: 10 }),
    false, 'a Chromebook with a touch screen');
  assert.equal(isPhoneBrowser({}), false);
  assert.deepEqual(makeDeviceArguments({ userAgent: IPHONE }), ['--phone']);
  assert.deepEqual(makeDeviceArguments({ userAgent: WINDOWS }), []);
});
