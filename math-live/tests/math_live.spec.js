// @ts-check
/**
 * math-live Playwright tests.
 *
 * Prerequisites: the agent+app must be running on http://localhost:7654.
 *   cd math-live && make run
 *
 * Then in another terminal:
 *   npx playwright test
 *
 * Two test suites:
 *   1. HTTP API — direct fetch, no browser.
 *   2. Browser UI — Playwright page interactions.
 */

const { test, expect, request } = require('@playwright/test');

// ─── Helpers ────────────────────────────────────────────────────────────────

/** POST /control with a JSON body and return the parsed response. */
async function control(apiCtx, body) {
  const r = await apiCtx.post('/control', {
    headers: { 'Content-Type': 'application/json' },
    data: body,
  });
  expect(r.status()).toBe(200);
  return r.json();
}

/** GET /status and return the parsed JSON. */
async function status(apiCtx) {
  const r = await apiCtx.get('/status');
  expect(r.status()).toBe(200);
  return r.json();
}

/** Reset all modes and counters to a clean baseline. */
async function resetAll(apiCtx) {
  await control(apiCtx, { method: 'resetCounters' });
  await control(apiCtx, { method: 'setMinMode',   arg: 0 });
  await control(apiCtx, { method: 'setMaxMode',   arg: 0 });
  await control(apiCtx, { method: 'setAbsMode',   arg: 0 });
  await control(apiCtx, { method: 'setFloorMode', arg: 0 });
  await control(apiCtx, { method: 'setRandomOverride', enabled: false, value: 0.42 });
}

// ─── Suite 1: HTTP API ───────────────────────────────────────────────────────

test.describe('HTTP API', () => {
  let api;

  test.beforeAll(async ({ playwright }) => {
    api = await request.newContext({ baseURL: 'http://localhost:7654' });
  });

  test.afterAll(async () => {
    await api.dispose();
  });

  test.beforeEach(async () => {
    await resetAll(api);
  });

  // ── GET / ────────────────────────────────────────────────────────────────

  test('GET / returns HTML with expected title', async () => {
    const r = await api.get('/');
    expect(r.status()).toBe(200);
    expect(r.headers()['content-type']).toContain('text/html');
    const body = await r.text();
    expect(body).toContain('math-live');
    expect(body).toContain('alpine');       // Alpine.js
    expect(body).toContain('d3');           // D3.js
    expect(body).toContain('/status');      // polling endpoint
  });

  test('GET /index.html also serves the UI', async () => {
    const r = await api.get('/index.html');
    expect(r.status()).toBe(200);
    const body = await r.text();
    expect(body).toContain('math-live');
  });

  // ── GET /status ──────────────────────────────────────────────────────────

  test('GET /status returns valid JSON structure', async () => {
    const d = await status(api);
    expect(d.agent_loaded).toBe(true);
    expect(typeof d.min_mode).toBe('number');
    expect(typeof d.max_mode).toBe('number');
    expect(typeof d.abs_mode).toBe('number');
    expect(typeof d.floor_mode).toBe('number');
    expect(typeof d.random_override).toBe('boolean');
    expect(typeof d.random_value).toBe('number');
    expect(d.calls).toBeDefined();
    for (const key of ['min', 'max', 'random', 'abs', 'floor']) {
      expect(typeof d.calls[key]).toBe('number');
    }
  });

  test('GET /status initial state has all modes 0 and no random override', async () => {
    const d = await status(api);
    expect(d.min_mode).toBe(0);
    expect(d.max_mode).toBe(0);
    expect(d.abs_mode).toBe(0);
    expect(d.floor_mode).toBe(0);
    expect(d.random_override).toBe(false);
  });

  // ── CORS ─────────────────────────────────────────────────────────────────

  test('responses include CORS headers', async () => {
    const r = await api.get('/status');
    expect(r.headers()['access-control-allow-origin']).toBe('*');
  });

  test('OPTIONS preflight returns 204', async () => {
    const r = await api.fetch('/control', { method: 'OPTIONS' });
    expect(r.status()).toBe(204);
  });

  // ── POST /control — mode changes ─────────────────────────────────────────

  test('setMinMode stores mode 1', async () => {
    await control(api, { method: 'setMinMode', arg: 1 });
    const d = await status(api);
    expect(d.min_mode).toBe(1);
  });

  test('setMinMode stores mode 2 (swapped)', async () => {
    await control(api, { method: 'setMinMode', arg: 2 });
    const d = await status(api);
    expect(d.min_mode).toBe(2);
  });

  test('setMaxMode stores mode 1', async () => {
    await control(api, { method: 'setMaxMode', arg: 1 });
    const d = await status(api);
    expect(d.max_mode).toBe(1);
  });

  test('setMaxMode stores mode 2', async () => {
    await control(api, { method: 'setMaxMode', arg: 2 });
    const d = await status(api);
    expect(d.max_mode).toBe(2);
  });

  test('setAbsMode stores mode 1', async () => {
    await control(api, { method: 'setAbsMode', arg: 1 });
    const d = await status(api);
    expect(d.abs_mode).toBe(1);
  });

  test('setFloorMode stores mode 1', async () => {
    await control(api, { method: 'setFloorMode', arg: 1 });
    const d = await status(api);
    expect(d.floor_mode).toBe(1);
  });

  test('setMode back to 0 (normal) clears the override', async () => {
    await control(api, { method: 'setMinMode', arg: 2 });
    await control(api, { method: 'setMinMode', arg: 0 });
    const d = await status(api);
    expect(d.min_mode).toBe(0);
  });

  test('control returns {ok:true}', async () => {
    const reply = await control(api, { method: 'setMinMode', arg: 1 });
    expect(reply.ok).toBe(true);
  });

  // ── Random override ───────────────────────────────────────────────────────

  test('setRandomOverride enables override and stores value', async () => {
    await control(api, { method: 'setRandomOverride', enabled: true, value: 0.777 });
    const d = await status(api);
    expect(d.random_override).toBe(true);
    expect(d.random_value).toBeCloseTo(0.777, 3);
  });

  test('setRandomOverride can be disabled', async () => {
    await control(api, { method: 'setRandomOverride', enabled: true,  value: 0.5 });
    await control(api, { method: 'setRandomOverride', enabled: false, value: 0.5 });
    const d = await status(api);
    expect(d.random_override).toBe(false);
  });

  // ── resetCounters ─────────────────────────────────────────────────────────

  test('resetCounters returns ok', async () => {
    const reply = await control(api, { method: 'resetCounters' });
    expect(reply.ok).toBe(true);
  });

  test('resetCounters zeros all call counts', async () => {
    // resetAll already called resetCounters; verify all zero
    const d = await status(api);
    for (const key of ['min', 'max', 'random', 'abs', 'floor']) {
      expect(d.calls[key]).toBe(0);
    }
  });

  // ── Unknown method ────────────────────────────────────────────────────────

  test('unknown control method returns error', async () => {
    const r = await api.post('/control', {
      headers: { 'Content-Type': 'application/json' },
      data: { method: 'doesNotExist' },
    });
    expect(r.status()).toBe(200);
    const body = await r.json();
    expect(body.error).toBeDefined();
  });

  // ── 404 ───────────────────────────────────────────────────────────────────

  test('unknown path returns 404', async () => {
    const r = await api.get('/does-not-exist');
    expect(r.status()).toBe(404);
  });
});

// ─── Suite 2: Browser UI ─────────────────────────────────────────────────────

test.describe('Browser UI', () => {
  let api;

  test.beforeAll(async ({ playwright }) => {
    api = await request.newContext({ baseURL: 'http://localhost:7654' });
  });

  test.afterAll(async () => {
    await api.dispose();
  });

  test.beforeEach(async () => {
    await resetAll(api);
  });

  test('page loads with correct title', async ({ page }) => {
    await page.goto('/');
    await expect(page).toHaveTitle(/math-live/i);
  });

  test('connection badge shows LIVE when agent is running', async ({ page }) => {
    await page.goto('/');
    // Give Alpine.js + first poll time to complete
    await expect(page.locator('.badge.live')).toBeVisible({ timeout: 5000 });
    await expect(page.locator('.badge.live')).toContainText('LIVE');
  });

  test('five method cards are displayed', async ({ page }) => {
    await page.goto('/');
    // Wait for Alpine to render
    await page.waitForSelector('.method-card', { timeout: 5000 });
    const cards = page.locator('.method-card');
    await expect(cards).toHaveCount(5);
  });

  test('method names are visible in method cards', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('.method-name', { timeout: 5000 });
    const names = await page.locator('.method-name').allTextContents();
    expect(names.join(' ')).toMatch(/Math\.min/);
    expect(names.join(' ')).toMatch(/Math\.max/);
    expect(names.join(' ')).toMatch(/Math\.abs/);
    expect(names.join(' ')).toMatch(/Math\.floor/);
    expect(names.join(' ')).toMatch(/Math\.random/);
  });

  test('mode badges default to "normal"', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('.mode-badge', { timeout: 5000 });
    const badges = await page.locator('.mode-badge').allTextContents();
    for (const b of badges) {
      expect(b.toLowerCase()).toContain('normal');
    }
  });

  test('changing min mode via dropdown updates the mode badge', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('select', { timeout: 5000 });

    // Select "Always return 0" (value=1) for the first select (min)
    const minSelect = page.locator('select').first();
    await minSelect.selectOption('1');

    // Wait for the server round-trip + next Alpine poll (up to 1s for the POST + 500ms poll)
    await page.waitForTimeout(1200);

    // The first method card's badge should now say "always 0"
    const firstBadge = page.locator('.method-card').first().locator('.mode-badge');
    await expect(firstBadge).toContainText('always 0', { timeout: 3000 });
  });

  test('changing max mode to Swapped updates the mode badge', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('select', { timeout: 5000 });

    const maxSelect = page.locator('select').nth(1);
    await maxSelect.selectOption('2');
    await page.waitForTimeout(1200);

    const maxCard = page.locator('.method-card').nth(1);
    const badge = maxCard.locator('.mode-badge');
    await expect(badge).toContainText('swapped', { timeout: 3000 });
  });

  test('random override toggle button exists and can be clicked', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('.toggle-btn', { timeout: 5000 });
    const toggleBtn = page.locator('.toggle-btn');
    await expect(toggleBtn).toBeVisible();
    await toggleBtn.click();
    // After clicking, button should show "Override ON"
    await expect(toggleBtn).toContainText('Override ON', { timeout: 3000 });
  });

  test('random value slider appears when override is ON', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('.toggle-btn', { timeout: 5000 });

    // Initially hidden
    const rangeInput = page.locator('input[type="range"]');
    await expect(rangeInput).toBeHidden();

    await page.locator('.toggle-btn').click();
    await expect(rangeInput).toBeVisible({ timeout: 3000 });
  });

  test('vtable D3 diagram renders SVG slots', async ({ page }) => {
    await page.goto('/');
    // D3 draws after a 300ms timeout
    await page.waitForTimeout(800);
    // There should be 5 slot rectangles
    const rects = page.locator('#vtable-svg rect');
    await expect(rects).toHaveCount(5, { timeout: 5000 });
  });

  test('event log panel is present', async ({ page }) => {
    await page.goto('/');
    await expect(page.locator('.log-area')).toBeVisible({ timeout: 5000 });
  });

  test('reset counters button is present and clickable', async ({ page }) => {
    await page.goto('/');
    await page.waitForSelector('button.danger', { timeout: 5000 });
    const btn = page.locator('button.danger');
    await expect(btn).toBeVisible();
    await btn.click();
    // Should not throw, and event log should record "counters reset"
    await page.waitForTimeout(800);
    const logText = await page.locator('.log-area').textContent();
    expect(logText).toContain('counters reset');
  });

  test('vtable slot color changes when mode is set to RETURN_ZERO', async ({ page }) => {
    await page.goto('/');
    await page.waitForTimeout(800); // D3 init

    // Set min mode to RETURN_ZERO via API to avoid race with dropdown
    await control(api, { method: 'setMinMode', arg: 1 });

    // Wait for the next poll to update the diagram (500ms poll + rendering)
    await page.waitForTimeout(1200);

    // Slot 0 rect fill should be the yellow/zero color (#2a2200 or similar)
    const slotFill = await page.locator('#slot-rect-0').getAttribute('fill');
    expect(slotFill).toBe('#2a2200');
  });

  test('vtable slot color changes when mode is set to SWAPPED', async ({ page }) => {
    await page.goto('/');
    await page.waitForTimeout(800);

    await control(api, { method: 'setMaxMode', arg: 2 });
    await page.waitForTimeout(1200);

    // Slot 1 (max) should be the red/swap color
    const slotFill = await page.locator('#slot-rect-1').getAttribute('fill');
    expect(slotFill).toBe('#2a1e1e');
  });

  test('clear log button empties the event log', async ({ page }) => {
    await page.goto('/');
    // Wait for at least one poll event to appear in log
    await page.waitForTimeout(2000);

    await page.locator('.log-panel button', { hasText: 'clear' }).click();
    // Log should now be empty
    const logText = await page.locator('.log-area').textContent();
    expect(logText?.trim()).toBe('');
  });
});
