import { createRequire } from 'module';
import { resolve, dirname } from 'path';
import { fileURLToPath } from 'url';
import { copyFileSync, mkdirSync, existsSync, writeFileSync } from 'fs';

import { extensionArchive } from './scripts/build/extension-archive.mjs';
import { extensionStatusOrigin } from './scripts/build/d04-origin.mjs';

process.env.VITE_CJS_IGNORE_WARNING = '1';
const _require = createRequire(import.meta.url);
const { build } = _require('vite');

const __dirname = dirname(fileURLToPath(import.meta.url));
const watchMode = process.argv.includes('--watch');
const version = '7.0.1';
const d04ProviderOrigin = extensionStatusOrigin(process.env.D04_PROVIDER_ORIGIN);
const outDir = 'dist';
const output = path => resolve(__dirname, outDir, path);
const defaultTikuBaseUrl = process.env.DEFAULT_TIKU_BASE_URL ?? 'https://tiku.zelly.cn/';

function copyStaticFiles() {
  mkdirSync(output(''), { recursive: true });

  const chaoxingHosts = [
    '*://*.chaoxing.com/*'
  ];

  const contentCoverage = { matches: chaoxingHosts, world: 'ISOLATED', all_frames: true,
    match_about_blank: true, match_origin_as_fallback: true };

  const manifest = {
    manifest_version: 3,
    default_locale: 'zh_CN',
    name: '超星学习助手',
    version,
    description: '给超星网站使用的自动学习与自动搜题扩展。',
    icons: {
      '512': 'icon_512X512.png'
    },
    permissions: ['storage', 'alarms', 'nativeMessaging'],
    optional_permissions: ['activeTab'],
    background: { service_worker: 'extension-worker.js', type: 'module' },
    host_permissions: chaoxingHosts,
    action: {
      default_popup: 'popup.html'
    },
    content_scripts: [
      { ...contentCoverage, js: ['extension-agreement-view.js', 'extension-agreement-content.js',
        'ordinary-provider.js', 'extension-entry.js'], run_at: 'document_start' },
      // Static library imports may require <head>; keep privileged runtime isolated and run after DOM creation.
      { ...contentCoverage, js: ['chaoxing-plus.js'], run_at: 'document_end' },
      // No network, credentials or commands in this narrow, read-only MAIN script.
      { matches: ['*://*.chaoxing.com/knowledge/cards*'], world: 'MAIN',
        js: ['extension-course-metadata.js'], run_at: 'document_start', all_frames: true }
    ],
    web_accessible_resources: [
      { matches: chaoxingHosts, resources: ['extension-tiku-settings.html'] },
      { matches: chaoxingHosts, resources: ['extension-agreement-panel.html'] },
      { matches: chaoxingHosts, resources: ['extension-deep-thinking-settings.html'] },
      {
        matches: ['<all_urls>'],
        resources: ['vendor/sweetalert2.min.css', 'vendor/sweetalert2.all.min.js']
      }
    ]
  };

  writeFileSync(output('manifest.json'), JSON.stringify(manifest, null, 2));
  mkdirSync(output('_locales/zh_CN'), { recursive: true });
  writeFileSync(output('_locales/zh_CN/messages.json'), JSON.stringify({}, null, 2));

  if (existsSync('src/extension-entry.js')) {
    copyFileSync('src/extension-entry.js', output('extension-entry.js'));
  }
  for (const file of [
    'extension-tab-pause.js', 'extension-worker.js', 'extension-question-images.js', 'extension-agreement-core.js', 'extension-exam-preview.js',
    'extension-agreement-worker.js', 'extension-switch-state.js', 'ordinary-native-authority.js', 'ordinary-provider.js', 'ordinary-question-cache.js', 'extension-agreement-view.js', 'extension-agreement-content.js',
    'extension-onboarding.js',
    'extension-agreement.html', 'extension-course-metadata.js',
    'extension-deep-thinking.js', 'extension-deep-thinking-worker.js',
    'extension-deep-thinking-settings.html', 'extension-deep-thinking-settings.js'
  ]) {
    copyFileSync('src/' + file, output(file));
  }

  for (const file of ['extension-tiku-settings.html', 'extension-tiku-settings.css', 'extension-tiku-settings.js',
      'extension-agreement-panel.html', 'extension-agreement-panel.js']) {
    copyFileSync('src/' + file, output(file));
  }

  writeFileSync(output('extension-agreement-config.js'), [
    'export const defaultBase = ' + JSON.stringify(defaultTikuBaseUrl) + ';',
    "export const ordinaryNative = globalThis.chrome?.runtime?.getManifest?.()?.version_name === '普通 Windows 原生通道 v1';",
    'export const d04ProviderOrigin = ' + JSON.stringify(d04ProviderOrigin) + ';', ''
  ].join('\n'));

  copyFileSync('src/extension-diagnostic-receipt.js', output('extension-diagnostic-receipt.js'));
  copyFileSync('src/extension-run-log.js', output('extension-run-log.js'));
  mkdirSync(output('runtime'), { recursive: true });
  copyFileSync('src/runtime/diagnostic-outbox.js', output('runtime/diagnostic-outbox.js'));

  if (existsSync('icon/icon_512X512.png')) {
    copyFileSync('icon/icon_512X512.png', output('icon_512X512.png'));
  }

  if (existsSync('src/popup.html')) {
    copyFileSync('src/popup.html', output('popup.html'));
  }

  if (existsSync('src/popup.js')) {
    copyFileSync('src/popup.js', output('popup.js'));
  }

  if (existsSync('node_modules/sweetalert2/dist/sweetalert2.min.css')) {
    mkdirSync(output('vendor'), { recursive: true });
    copyFileSync('node_modules/sweetalert2/dist/sweetalert2.min.css', output('vendor/sweetalert2.min.css'));
  }

  if (existsSync('node_modules/sweetalert2/dist/sweetalert2.all.min.js')) {
    mkdirSync(output('vendor'), { recursive: true });
    copyFileSync('node_modules/sweetalert2/dist/sweetalert2.all.min.js', output('vendor/sweetalert2.all.min.js'));
  }
}

async function main() {
  await build({
    configFile: false,
    // src/core 下同时存在 .ts 与 .js，而 .js 是历史上手工分叉出来的影子文件：
    // 它们停留在 2026-05 到 2026-10 的不同时间点，缺了 .ts 后来新增的逻辑
    // （最严重的是 request.ts 里 tikuAdapter 的余额封锁前置、错误码映射与
    // 响应体 error 识别，这三段从来没进过构建产物）。
    //
    // vite 默认把 .js 排在 .ts 前面，所以源码里 'from "./x.js"' 一律解析到影子
    // 文件。这里显式让 .ts 优先，让源码只认 .ts；.js 影子保留是因为有测试直接
    // 引用它们当源码文本夹具，删掉要连带改测试，另行处理。
    resolve: { extensions: ['.ts', '.mts', '.js', '.mjs', '.json'] },
    define: {
      __DEFAULT_TIKU_BASE_URL__: JSON.stringify(defaultTikuBaseUrl),
      __CXPLUS_WINDOWS_INJECTION_LOG__: 'false',
      __CXPLUS_BROWSER_AGREEMENT_GATE__: 'true',
      __CXPLUS_ORDINARY_NATIVE__: 'globalThis.__CXPLUS_ORDINARY_HOST__'
    },
    build: {
      watch: watchMode ? {} : null,
      lib: {
        entry: resolve(__dirname, 'src/index.ts'),
        formats: ['iife'],
        name: 'ChaoxingPlusScript',
        fileName: () => 'chaoxing-plus.js'
      },
      rollupOptions: {
        output: {
          entryFileNames: 'chaoxing-plus.js',
          // Defer the whole bundle, including static module initialization, until the
          // isolated bootstrapping script confirms this tab's extension switch.
          banner: 'void Promise.resolve(globalThis.__CXPLUS_EXTENSION_BOOT__).then(enabled => { if (!enabled) return;',
          footer: '});'
        }
      },
      outDir,
      emptyOutDir: true
    }
  });

  copyStaticFiles();
  if (!watchMode) {
    const archive = resolve(__dirname, 'chaoxing-plus-' + version + '.zip');
    writeFileSync(archive, extensionArchive(output('')));
    console.log('浏览器扩展 ZIP', archive);
  }
}

main().catch((err) => {
  console.error('Build failed:', err);
  process.exit(1);
});
