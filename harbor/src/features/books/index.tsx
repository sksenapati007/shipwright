// Books panel: list /books on the device with reading progress (from each book's state.json), add EPUB/TXT files
// with a progress bar, delete. ponytail: only the top level of /books is listed, sub-folders are shown but not opened.
import { useCallback, useEffect, useRef, useState } from 'preact/hooks';
import { describeError, type Client, type Entry } from '../../proto/client';
import { Icon } from '../../lib/icon';
import { registerPanel } from '../../lib/panels';
import { getClient, useConnection } from '../device/connection';
import { bookPath, fmtSize, isBookFile, parseState, stateFile, type BookState } from './logic';

interface Row {
  entry: Entry;
  path: string;
  state: BookState | null;
}

async function loadRows(c: Client): Promise<Row[]> {
  const entries = await c.list('/books');
  const rows: Row[] = [];
  for (const entry of entries) {
    if (entry.dir) {
      rows.push({ entry, path: `/books/${entry.name}`, state: null });
      continue;
    }
    if (!isBookFile(entry.name)) continue;
    const path = `/books/${entry.name}`;
    let state: BookState | null = null;
    try {
      state = parseState(await c.get(stateFile(path, entry.size)));
    } catch {
      // no progress file yet (not_found) or unreadable: shown as not started
    }
    rows.push({ entry, path, state });
  }
  rows.sort((a, b) => a.entry.name.localeCompare(b.entry.name));
  return rows;
}

function BooksPanel() {
  const conn = useConnection();
  const [rows, setRows] = useState<Row[] | null>(null);
  const [err, setErr] = useState<string | null>(null);
  const [up, setUp] = useState<{ name: string; sent: number; total: number } | null>(null);
  const [armed, setArmed] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const file = useRef<HTMLInputElement>(null);
  const connected = conn.status === 'connected';

  const refresh = useCallback(async () => {
    const c = getClient();
    if (!c) {
      setRows(null);
      return;
    }
    try {
      setRows(await loadRows(c));
      setErr(null);
    } catch (e) {
      setErr(describeError(e));
    }
  }, []);

  useEffect(() => {
    void refresh();
  }, [connected, refresh]);

  const add = async (f: File) => {
    const c = getClient();
    if (!c) return;
    setErr(null);
    const path = bookPath(f.name);
    if (!path) {
      setErr('That file name cannot be used on the device.');
      return;
    }
    const free = conn.hello?.free_kb;
    if (free !== undefined && f.size > Math.max(0, free - 4096) * 1024) {
      setErr('The device does not have room for that book.');
      return;
    }
    setBusy(true);
    setUp({ name: f.name, sent: 0, total: f.size });
    try {
      const data = new Uint8Array(await f.arrayBuffer());
      await c.put(path, data, { onProgress: (sent, total) => setUp({ name: f.name, sent, total }) });
      await refresh();
    } catch (e) {
      setErr(`${describeError(e)} If the link dropped, connect again and send the same file: it resumes.`);
    } finally {
      setUp(null);
      setBusy(false);
    }
  };

  const remove = async (r: Row) => {
    const c = getClient();
    if (!c) return;
    setArmed(null);
    try {
      await c.del(r.path);
      await refresh();
    } catch (e) {
      setErr(describeError(e));
    }
  };

  return (
    <div data-testid="books-panel">
      <h2>
        <Icon name="book-open" size={24} /> Books
      </h2>
      {!connected && <p class="muted">Connect to your device to see and add books.</p>}
      {connected && (
        <>
          <div class="row">
            <button class="btn" data-testid="book-add" disabled={busy} onClick={() => file.current?.click()}>
              <Icon name="upload" /> Add book
            </button>
            <button class="btn btn-ghost" data-testid="books-refresh" disabled={busy} onClick={() => void refresh()}>
              <Icon name="reload" /> Refresh
            </button>
            <input
              ref={file}
              type="file"
              accept=".epub,.txt,application/epub+zip,text/plain"
              data-testid="book-file"
              hidden
              onChange={(ev) => {
                const f = ev.currentTarget.files?.[0];
                ev.currentTarget.value = '';
                if (f) void add(f);
              }}
            />
          </div>
          {up && (
            <div data-testid="book-progress" role="status">
              <p>
                Sending {up.name}: {up.total ? Math.floor((up.sent * 100) / up.total) : 100}% ({fmtSize(up.sent)} of{' '}
                {fmtSize(up.total)})
              </p>
              <progress max={up.total || 1} value={up.sent} style="width:100%" />
            </div>
          )}
          {err && (
            <p role="alert" class="err" data-testid="books-error">
              {err}
            </p>
          )}
          {rows && rows.length === 0 && !up && <p class="muted" data-testid="books-empty">No books on the device yet.</p>}
          {rows && rows.length > 0 && (
            <ul class="plain list" data-testid="books-list">
              {rows.map((r) => (
                <li key={r.path} data-testid="book-row">
                  <div class="grow">
                    <strong>{r.state?.title || r.entry.name}</strong>
                    <div class="muted small">
                      {r.entry.dir ? (
                        'Folder'
                      ) : (
                        <>
                          {r.entry.name} · {fmtSize(r.entry.size)} ·{' '}
                          <span data-testid="book-pct">{r.state ? `${r.state.pct}% read` : 'Not started'}</span>
                          {r.state && r.state.marks > 0 ? ` · ${r.state.marks} bookmark${r.state.marks === 1 ? '' : 's'}` : ''}
                        </>
                      )}
                    </div>
                  </div>
                  {!r.entry.dir &&
                    (armed === r.path ? (
                      <span class="row">
                        <button class="btn" data-testid="book-delete-confirm" onClick={() => void remove(r)}>
                          Delete for sure
                        </button>
                        <button class="btn btn-ghost" onClick={() => setArmed(null)}>
                          Keep
                        </button>
                      </span>
                    ) : (
                      <button class="btn btn-ghost" data-testid="book-delete" aria-label={`Delete ${r.entry.name}`} onClick={() => setArmed(r.path)}>
                        Delete
                      </button>
                    ))}
                </li>
              ))}
            </ul>
          )}
        </>
      )}
    </div>
  );
}

registerPanel({ id: 'books', title: 'Books', order: 20, render: () => <BooksPanel /> });
