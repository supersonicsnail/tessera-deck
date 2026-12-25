import { defineConfig } from '@playwright/test';

export default defineConfig({
  testDir: '.',
  fullyParallel: true,
  forbidOnly: !!process.env.CI,
  retries: 0, // a check that only sometimes passes has to be seen
  timeout: 60_000,
  expect: { timeout: 10_000 },
  reporter: process.env.CI ? [['list'], ['github']] : 'list',
  use: {
    viewport: { width: 1366, height: 768 },
    contextOptions: { reducedMotion: 'reduce' }, // nothing to wait for; timing.spec.js has the animation on
    trace: { mode: 'retain-on-failure', screenshots: false }, // pictures of every step would take most of the time
    launchOptions: {
      executablePath: process.env.CHROMIUM || undefined,
      args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader'], // draws the bench without a graphics card
    },
  },
});
