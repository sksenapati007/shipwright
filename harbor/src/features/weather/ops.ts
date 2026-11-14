// Weather sync: fetch from Open-Meteo in the browser, then PUT /data/weather.json and /data/place.json.
import type { Client } from '../../proto/client';
import { forecastUrl, geocodeUrl, parseGeocode, toPlaceFile, toWeatherFile, type GeoHit, type Place, type Units } from '../../lib/openmeteo';

export const WEATHER_PATH = '/data/weather.json';
export const PLACE_PATH = '/data/place.json';
const enc = new TextEncoder();

export async function searchCity(query: string, fetchFn: typeof fetch = fetch): Promise<GeoHit[]> {
  if (query.trim().length < 2) throw new Error('Type at least two letters of a city name.');
  const r = await fetchFn(geocodeUrl(query));
  if (!r.ok) throw new Error(`City search failed (${r.status}).`);
  return parseGeocode(await r.json());
}

export async function syncWeather(
  c: Pick<Client, 'put'>,
  p: Place,
  units: Units,
  opts: { fetchFn?: typeof fetch; nowUnix?: number } = {},
): Promise<{ days: number }> {
  const f = opts.fetchFn ?? fetch;
  const r = await f(forecastUrl(p, units));
  if (!r.ok) throw new Error(`Open-Meteo answered ${r.status}.`);
  const w = toWeatherFile(await r.json(), p, units, opts.nowUnix ?? Math.floor(Date.now() / 1000));
  await c.put(PLACE_PATH, enc.encode(JSON.stringify(toPlaceFile(p, units))));
  await c.put(WEATHER_PATH, enc.encode(JSON.stringify(w)));
  return { days: w.days.length };
}
