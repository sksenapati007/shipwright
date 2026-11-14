// Pages setup: a 128-bit random ntfy topic, the "pages" secret and the snippet an agent session needs.
export const DEFAULT_BASE = 'https://ntfy.sh';

/** "sw-" + 32 hex digits = 128 random bits. `rand` is injectable for tests. */
export function newTopic(rand: (n: number) => Uint8Array = (n) => crypto.getRandomValues(new Uint8Array(n))): string {
  return 'sw-' + [...rand(16)].map((b) => b.toString(16).padStart(2, '0')).join('');
}
export const topicOk = (t: string) => /^[A-Za-z0-9_-]{1,64}$/.test(t);

/** Normalises a server address. '' means the default. Returns null when it is not an http(s) origin. */
export function normalizeBase(s: string): string | null {
  const t = s.trim().replace(/\/+$/, '');
  if (t === '') return DEFAULT_BASE;
  return /^https?:\/\/[A-Za-z0-9.-]+(:\d{1,5})?$/.test(t) && t.length <= 100 ? t : null;
}

export function pagesSecret(topic: string, base: string): Record<string, unknown> {
  return base === DEFAULT_BASE ? { topic } : { topic, base };
}

export function agentSnippet(topic: string, base: string): string {
  return [
    `export SHIPWRIGHT_PAGE_TOPIC=${topic}`,
    ...(base === DEFAULT_BASE ? [] : [`export SHIPWRIGHT_PAGE_BASE=${base}`]),
    'shipwright-page send "Build finished"',
    'shipwright-page ask "Deploy?" --choices yes,no --wait 600',
  ].join('\n');
}
