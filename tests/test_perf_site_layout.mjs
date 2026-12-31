import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { chromium } from 'playwright-core';

// Measure authored lines even when the page allows wrapping.
function measureCodeOverflow(el) {
  el.style.whiteSpace = 'pre';
  const excess = el.scrollWidth - el.clientWidth;
  el.style.removeProperty('white-space');
  return excess;
}

const [index, executablePath] = process.argv.slice(2);
assert.ok(index && executablePath, 'usage: node test_perf_site_layout.mjs INDEX CHROME');
assert.ok(
  existsSync(resolve(index, '..', 'styles.css')),
  'staged perf-site must include styles.css',
);
assert.ok(existsSync(resolve(index, '..', 'app.js')), 'staged perf-site must include app.js');
const status = JSON.parse(
  readFileSync(new URL('../docs/data/current-status.json', import.meta.url), 'utf8'),
);
const guide = readFileSync(
  new URL('../docs/guides/build-from-source.md', import.meta.url),
  'utf8',
).replaceAll('\r\n', '\n');
const runtimeTag = 'v' + status.runtime.version;
const siteTag = status.stable?.tag ?? runtimeTag;
const checkout = guide.match(/```sh\n(git clone --recurse-submodules\b[\s\S]*?)\n```/);
assert.ok(checkout, 'The build guide must include the release checkout commands');
assert.ok(checkout[1].includes('--branch ' + runtimeTag));
assert.ok(guide.includes('git fetch origin ' + status.performance.sourceCommit));
const siteManualCheckout = checkout[1].replace('--branch ' + runtimeTag, '--branch ' + siteTag);
const browser = await chromium.launch({ executablePath, headless: true });
try {
  for (const width of [320, 375, 390, 431, 1280]) {
    const page = await browser.newPage({ viewport: { width, height: 850 } });
    // Keep external web fonts and analytics out of the offline page fixture.
    await page.route(/^https?:/, (route) => route.abort());
    await page.addInitScript(() => {
      Object.defineProperty(navigator, 'clipboard', {
        value: {
          writeText: async (text) => {
            window.copiedCommand = text;
          },
        },
      });
    });
    await page.goto(pathToFileURL(resolve(index)).href);
    for (const [tab, command] of [
      ['manual', siteManualCheckout],
      ['docker', 'docker pull ghcr.io/rowanellis-113/workerlet:' + siteTag],
    ]) {
      await page.locator('#hero-inst-' + tab).click();
      assert.equal(await page.locator('#install-cmd').textContent(), command);
      await page.locator('#copy-install-btn').click();
      assert.equal(await page.evaluate(() => window.copiedCommand), command);
    }
    const cold = page.locator('#btab-cold');
    assert.equal(await cold.getAttribute('aria-selected'), 'true');
    assert.ok(await page.locator('#cold-chart svg').isVisible());
    assert.ok(await page.locator('#code-panel-binding').isVisible());
    await page.locator('#btab-throughput').click();
    assert.equal(await cold.getAttribute('aria-selected'), 'false');
    assert.ok(await page.locator('#qps-eff-chart svg').isVisible());
    const recordSelect = page.locator('#record-select');
    const defaultRecord = await recordSelect.inputValue();
    const v070Option = await recordSelect
      .locator('option', { hasText: '0.7.0 (2a1a5f8)' })
      .getAttribute('value');
    assert.ok(v070Option !== null, 'expected verified 0.7.0 option in #record-select');
    await recordSelect.selectOption(v070Option);
    assert.ok(
      (await page.locator('#app-density-source').textContent()).includes(
        status.performance.sourceCommit.slice(0, 8),
      ),
      'The independent app measurements keep their own source when the record changes',
    );
    assert.ok(
      (await page.locator('#stability-source').textContent()).includes(
        status.performance.sourceCommit.slice(0, 8),
      ),
      'The stream tests keep their measured build when the record changes',
    );
    const comparison = page.locator('#matched-table');
    await comparison.waitFor({ state: 'visible' });
    assert.equal(
      await comparison.evaluate((el) => el.scrollWidth - el.clientWidth),
      0,
      `fixed-bundle results overflow at ${width}px`,
    );
    await recordSelect.selectOption(defaultRecord);
    for (const tab of ['js', 'binding', 'ws', 'cpp']) {
      await page.locator(`#code-tab-${tab}`).click();
      const panel = page.locator(`#code-panel-${tab}`);
      await panel.waitFor({ state: 'visible' });
      const overflow = await panel.evaluate(measureCodeOverflow);
      assert.equal(overflow, 0, `${tab} example wraps at ${width}px`);
    }
    for (const mode of ['base64', 'brotli', 'base64']) {
      const brotli = mode === 'brotli';
      const button = page.locator('#node-' + mode);
      await button.click();
      assert.equal(await button.getAttribute('aria-pressed'), 'true');
      const notes = page.locator('#nodejs .node-notes:visible');
      assert.equal(await notes.count(), 1);
      assert.equal(await notes.getAttribute('id'), `node-${mode}-notes`);
      assert.equal(await page.locator('#node-curl-box').isVisible(), brotli);
      const handler = brotli ? 'node-stream-handler' : 'node-handler';
      const snippets = [
        ['manifest', 'node-manifest'],
        ['handler', handler],
        ['start', 'node-start'],
      ];
      if (brotli) snippets.push(['curl', 'node-curl']);
      for (const [control, id] of snippets) {
        const code = page.locator('#' + id);
        assert.ok(await code.isVisible(), id);
        const overflow = await code.evaluate(measureCodeOverflow);
        assert.equal(overflow, 0, `${id} wraps at ${width}px`);
        await page.locator('#copy-node-' + control).click();
        assert.equal(await page.evaluate(() => window.copiedCommand), await code.textContent());
      }
    }
    for (const platform of ['windows', 'macos', 'linux']) {
      const button = page.locator('#managed-' + platform);
      await button.click();
      assert.equal(await button.getAttribute('aria-pressed'), 'true');
      assert.equal(await page.locator('#managed [aria-pressed="true"]').count(), 1);
      const windows = platform === 'windows';
      const command = page.locator('#managed .qs-code:visible');
      assert.equal(await command.count(), 1);
      const contents = await command.textContent();
      assert.match(contents, windows ? /Get-Command/ : /command -v/);
      assert.ok(contents.includes('--data-dir'));
      await page.locator('#copy-managed').click();
      assert.equal(await page.evaluate(() => window.copiedCommand), contents);
      const overflow = await command.evaluate(measureCodeOverflow);
      assert.equal(overflow, 0, platform + ' startup command wraps at ' + width + 'px');
      assert.ok(
        (await page.locator('#managed-template').getAttribute('href')).endsWith(
          'host-managed.json',
        ),
      );
      const anchor = windows ? '#windows' : '#linux-and-macos';
      assert.ok((await page.locator('#managed-setup').getAttribute('href')).endsWith(anchor));
    }
    const label = page.getByText('GlobalEvictionCoordinator', { exact: true });
    for (const theme of ['dark', 'light']) {
      if (theme === 'light') await page.locator('#theme-toggle').click();
      const metrics = await label.evaluate((el) => {
        const root = document.documentElement;
        const text = document.createRange();
        text.selectNodeContents(el);
        const box = text.getBoundingClientRect();
        return {
          theme: root.dataset.theme,
          viewport: root.clientWidth,
          inner: innerWidth,
          scroll: root.scrollWidth,
          left: box.left,
          right: box.right,
        };
      });
      const context = JSON.stringify({ width, ...metrics });
      assert.equal(
        await page.locator('#stability-table').evaluate((el) => el.scrollWidth - el.clientWidth),
        0,
        `Stream results overflow at ${width}px in ${theme} mode`,
      );
      assert.equal(metrics.theme, theme, context);
      assert.equal(metrics.inner, width, context);
      assert.ok(metrics.viewport >= width - 30 && metrics.viewport <= width, context);
      assert.equal(metrics.scroll, metrics.viewport, context);
      assert.ok(
        metrics.left >= 0 && metrics.right > metrics.left && metrics.right <= metrics.viewport + 1,
        context,
      );
      console.log(context);
    }
    await page.close();
  }
} finally {
  await browser.close();
}
