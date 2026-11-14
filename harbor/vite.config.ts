import { defineConfig } from 'vitest/config';
import preact from '@preact/preset-vite';
import { VitePWA } from 'vite-plugin-pwa';

// Static site, no backend. Relative base so it can sit on any static host path
// (default plan: GitHub Pages of the user's repository).
export default defineConfig({
  base: './',
  plugins: [
    preact(),
    VitePWA({
      registerType: 'autoUpdate',
      injectRegister: false, // main.tsx registers explicitly
      manifest: false, // public/manifest.webmanifest is the source of truth
      includeAssets: ['manifest.webmanifest', 'icons/*.png', 'fonts/*.woff2'],
      workbox: {
        globPatterns: ['**/*.{js,css,html,woff2,png,svg,webmanifest}'],
        navigateFallback: 'index.html',
        cleanupOutdatedCaches: true,
      },
    }),
  ],
  build: { outDir: 'dist', target: 'es2022' },
  test: {
    include: ['src/**/*.test.ts', 'tests/**/*.test.ts'],
    environment: 'node',
  },
});
