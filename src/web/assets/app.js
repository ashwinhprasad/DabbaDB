// DabbaDB web UI: two pages (Query, Catalog) over the JSON API of `dabbadb-web`.
// No framework and no build step. Everything shown is put in with textContent, never
// as HTML, because the values come from the database.
'use strict';

/* ── small helpers ───────────────────────────────────────── */

// h('div', {class: 'x', onclick: fn}, 'text', child, [more children])
function h(tag, props, ...children) {
  const node = document.createElement(tag);
  for (const [key, value] of Object.entries(props || {})) {
    if (value === null || value === undefined || value === false) continue;
    if (key === 'class') node.className = value;
    else if (key.startsWith('on')) node.addEventListener(key.slice(2), value);
    else if (key === 'text') node.textContent = value;
    else node.setAttribute(key, value === true ? '' : value);
  }
  const add = (child) => {
    if (child === null || child === undefined || child === false) return;
    if (Array.isArray(child)) child.forEach(add);
    else node.append(child instanceof Node ? child : document.createTextNode(String(child)));
  };
  children.forEach(add);
  return node;
}

function formatDuration(ms) {
  if (ms >= 1000) return (ms / 1000).toFixed(ms >= 10000 ? 1 : 2) + ' s';
  if (ms >= 100) return ms.toFixed(0) + ' ms';
  if (ms >= 10) return ms.toFixed(1) + ' ms';
  return ms.toFixed(2) + ' ms';
}

function plural(count, word) {
  return count + ' ' + word + (count === 1 ? '' : 's');
}

function store(key, value) {
  try {
    if (value === undefined) return JSON.parse(localStorage.getItem(key));
    localStorage.setItem(key, JSON.stringify(value));
  } catch (e) { /* private mode or blocked: the UI just forgets */ }
  return null;
}

// Calls the JSON API. Returns {status, body}; throws only if dabbadb-web itself is
// unreachable.
async function api(path, options) {
  let response;
  try {
    response = await fetch(path, options);
  } catch (e) {
    throw new Error('Cannot reach the dabbadb-web server (' + e.message + ')');
  }
  let body = null;
  try { body = await response.json(); } catch (e) { /* not JSON */ }
  return { status: response.status, body };
}

/* ── connection status ───────────────────────────────────── */

const connection = { up: null, listeners: [] };

async function checkHealth() {
  let up = false;
  let text = '';
  try {
    const { body } = await api('/api/health');
    up = !!(body && body.connected);
    text = up
      ? 'Connected to ' + body.server + ' · v' + body.server_version
      : 'Database server ' + (body && body.server ? body.server : '') + ' is not reachable';
  } catch (e) {
    text = 'dabbadb-web is not reachable';
  }
  const pill = document.getElementById('status');
  pill.className = 'status ' + (up ? 'up' : 'down');
  document.getElementById('status-text').textContent = text;
  const banner = document.getElementById('banner');
  banner.hidden = up;
  banner.textContent = up ? '' : text + '. Retrying…';

  const changed = connection.up !== up;
  const wasDown = connection.up === false;
  connection.up = up;
  if (changed && up && wasDown) connection.listeners.forEach((fn) => fn());
}

/* ── router ──────────────────────────────────────────────── */

const pages = { query: renderQuery, catalog: renderCatalog };
let disposePage = null;

function route() {
  const hash = location.hash.replace(/^#\/?/, '');
  const [name, queryString] = hash.split('?');
  const page = pages[name] ? name : 'query';
  const params = new URLSearchParams(queryString || '');

  document.querySelectorAll('.tabs a').forEach((a) => {
    a.classList.toggle('active', a.dataset.route === page);
  });
  if (disposePage) disposePage();
  connection.listeners.length = 0;
  const view = document.getElementById('view');
  view.replaceChildren();
  disposePage = pages[page](view, params) || null;
}

/* ── shared: tables of data ──────────────────────────────── */

// A result as a table. columns: [{name, type_text, numeric}], rows: [[string]].
function dataTable(columns, rows, opts) {
  const options = opts || {};
  const head = h('tr', null, columns.map((c) =>
    h('th', { class: (c.numeric ? 'num ' : '') + (options.plainHeaders ? 'plain' : '') },
      c.name, c.type_text && !options.hideTypes ? h('span', { class: 'type' }, c.type_text) : null)));
  const body = rows.map((row) => h('tr', null, row.map((cell, i) =>
    h('td', { class: columns[i] && columns[i].numeric ? 'num' : '' }, cell))));
  return h('div', { class: 'table-wrap' }, h('table', { class: 'data' }, h('thead', null, head), h('tbody', null, body)));
}

/* ── Query page ──────────────────────────────────────────── */

const HISTORY_KEY = 'dabbadb.history';
const DRAFT_KEY = 'dabbadb.draft';
const HISTORY_MAX = 40;

function renderQuery(root, params) {
  let outcomes = [];
  let active = 0;
  let running = false;
  let transactionId = '0'; // the open transaction of this page, '0' when there is none
  let failure = null; // a request-level problem: {message}
  let tables = [];
  let history = store(HISTORY_KEY) || [];

  const editor = h('textarea', {
    class: 'editor', spellcheck: 'false', autocomplete: 'off', 'aria-label': 'SQL',
    placeholder: "CREATE TABLE people (id INT, name VARCHAR(20));\nINSERT INTO people VALUES (1, 'Ada'), (2, 'Grace');\nSELECT * FROM people;",
  });
  const runButton = h('button', { class: 'primary', onclick: run }, 'Run ', h('kbd', null, navigator.platform.includes('Mac') ? '⌘↵' : 'Ctrl+↵'));
  const clearButton = h('button', { onclick: () => { editor.value = ''; store(DRAFT_KEY, ''); editor.focus(); } }, 'Clear');
  const runInfo = h('span', { class: 'dim small' });
  const results = h('div', null);
  const tablesList = h('ul', { class: 'side-list' });
  const historyList = h('ul', { class: 'side-list' });

  editor.value = params.get('sql') || store(DRAFT_KEY) || '';
  editor.addEventListener('input', () => store(DRAFT_KEY, editor.value));
  editor.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) { e.preventDefault(); run(); }
  });

  root.append(h('div', { class: 'query-layout' },
    h('div', null,
      h('div', { class: 'card' }, editor, h('div', { class: 'editor-actions' }, runButton, clearButton, h('span', { class: 'spacer' }), runInfo)),
      h('div', { class: 'card', id: 'results-card', hidden: true }, results)),
    h('aside', { class: 'sidebar' },
      h('div', { class: 'card' },
        h('div', { class: 'card-head' }, h('h3', null, 'Tables'), h('span', { class: 'spacer' }),
          h('a', { href: '#/catalog', class: 'small' }, 'Catalog')),
        tablesList),
      h('div', { class: 'card' },
        h('div', { class: 'card-head' }, h('h3', null, 'History'), h('span', { class: 'spacer' }),
          h('button', { class: 'link small', onclick: () => { history = []; store(HISTORY_KEY, history); drawHistory(); } }, 'Clear')),
        historyList))));

  const resultsCard = root.querySelector('#results-card');

  function insertText(text) {
    const start = editor.selectionStart;
    const before = editor.value.slice(0, editor.selectionStart);
    const needsBreak = before.length > 0 && !before.endsWith('\n');
    const insertion = (needsBreak ? '\n' : '') + text;
    editor.setRangeText(insertion, start, editor.selectionEnd, 'end');
    store(DRAFT_KEY, editor.value);
    editor.focus();
  }

  function drawTables() {
    if (!tables.length) {
      tablesList.replaceChildren(h('li', { class: 'empty small' }, 'No tables yet'));
      return;
    }
    tablesList.replaceChildren(...tables.map((t) => h('li', null,
      h('button', { class: 'side-item', title: 'Insert SELECT * FROM ' + t.name, onclick: () => insertText('SELECT * FROM ' + t.name + ';') },
        t.name, h('span', { class: 'cols' }, t.columns.map((c) => c.name + ' ' + c.type_text).join(', '))))));
  }

  function drawHistory() {
    if (!history.length) {
      historyList.replaceChildren(h('li', { class: 'empty small' }, 'Nothing run yet'));
      return;
    }
    historyList.replaceChildren(...history.map((entry) => h('li', null,
      h('button', { class: 'side-item hist' + (entry.ok ? '' : ' bad'), title: entry.sql, onclick: () => { editor.value = entry.sql; store(DRAFT_KEY, entry.sql); editor.focus(); } },
        entry.sql.replace(/\s+/g, ' ').trim()))));
  }

  async function loadTables() {
    try {
      const { status, body } = await api('/api/catalog' + (transactionId !== '0' ? '?transaction_id=' + transactionId : ''));
      if (status === 200) { tables = body.tables; drawTables(); }
    } catch (e) { /* the status pill already says so */ }
  }

  function remember(sql, ok) {
    history = [{ sql, ok }, ...history.filter((e) => e.sql !== sql)].slice(0, HISTORY_MAX);
    store(HISTORY_KEY, history);
    drawHistory();
  }

  async function run() {
    const sql = editor.value;
    if (running || !sql.trim()) return;
    running = true;
    runButton.disabled = true;
    runInfo.textContent = 'Running…';
    const started = performance.now();
    failure = null;
    try {
      const { status, body } = await api('/api/execute', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ sql, transaction_id: transactionId }),
      });
      outcomes = (body && body.outcomes) || [];
      if (body && typeof body.transaction_id === 'string') transactionId = body.transaction_id;
      if (body && body.error && !outcomes.some((o) => o.error)) failure = body.error;
      active = Math.max(0, outcomes.length - 1);
      const failed = status !== 200 || outcomes.some((o) => o.error);
      remember(sql, !failed);
      if (outcomes.some((o) => o.result && /TABLE$|^(COMMIT|ROLLBACK)$/.test(o.result.command_tag))) loadTables();
      runInfo.textContent = (transactionId !== '0' ? 'Transaction ' + transactionId + ' open · ' : '') + 'Round trip ' + formatDuration(performance.now() - started);
    } catch (e) {
      outcomes = [];
      failure = { stage: 'transport', code: 'Unreachable', message: e.message };
      runInfo.textContent = '';
    } finally {
      running = false;
      runButton.disabled = false;
    }
    drawResults();
  }

  function errorPanel(error, sql) {
    const panel = h('div', { class: 'error-panel' },
      h('div', { class: 'title' }, 'Error (' + error.stage + ')' + (error.code ? ' · ' + error.code : '')),
      h('div', null, error.message));
    if (error.line && sql) {
      const lines = sql.split('\n');
      const text = lines[error.line - 1];
      if (text !== undefined) {
        const label = 'LINE ' + error.line + ': ';
        panel.append(h('pre', null, label + text + '\n',
          h('span', { class: 'caret' }, ' '.repeat(label.length + Math.max(0, error.column - 1)) + '^')));
      }
    }
    return panel;
  }

  function drawOutcome(outcome) {
    if (outcome.error) return errorPanel(outcome.error, outcome.sql);
    const r = outcome.result;
    if (r.columns.length > 0) {
      const shown = r.rows.length;
      return h('div', null,
        dataTable(r.columns, r.rows),
        r.truncated ? h('div', { class: 'note' }, 'Showing the first ' + shown + ' of ' + r.total_rows + ' rows: the server cuts results off.') : null,
        r.warning ? h('div', { class: 'note' }, r.warning) : null,
        h('div', { class: 'table-foot' }, plural(r.total_rows, 'row') + ' · ' + formatDuration(r.elapsed_ms)));
    }
    const tag = ['INSERT', 'UPDATE', 'DELETE'].includes(r.command_tag) ? r.command_tag + ' ' + r.rows_affected : r.command_tag;
    return h('div', null,
      h('div', { class: 'message ok' }, '✓ ' + tag, h('span', { class: 'dim' }, formatDuration(r.elapsed_ms))),
      r.warning ? h('div', { class: 'note' }, r.warning) : null);
  }

  function drawResults() {
    resultsCard.hidden = false;
    const parts = [];
    if (outcomes.length > 1) {
      parts.push(h('div', { class: 'outcome-tabs' }, outcomes.map((o, i) =>
        h('button', { class: (i === active ? 'active ' : '') + (o.error ? 'bad' : ''), title: o.sql, onclick: () => { active = i; drawResults(); } },
          (i + 1) + ' · ' + (o.error ? 'error' : o.result.command_tag)))));
    }
    if (outcomes.length) parts.push(drawOutcome(outcomes[active]));
    if (failure) parts.push(errorPanel(failure, null));
    results.replaceChildren(...parts);
  }

  drawTables();
  drawHistory();
  loadTables();
  connection.listeners.push(loadTables);
  if (params.get('run') === '1') run(); else editor.focus();
}

/* ── Catalog page ────────────────────────────────────────── */

function renderCatalog(root) {
  let catalog = null;
  let error = null;
  let tab = 'tables';
  const expanded = new Set();
  const content = h('div', null);

  const tabs = [['tables', 'Tables'], ['dabbadb_tables', 'dabbadb_tables'], ['dabbadb_columns', 'dabbadb_columns']];
  const seg = h('div', { class: 'seg', role: 'tablist' }, tabs.map(([id, label]) =>
    h('button', { 'data-tab': id, role: 'tab', onclick: () => { tab = id; draw(); } }, label)));
  const refreshButton = h('button', { onclick: load }, '↻ Refresh');

  root.append(
    h('div', { class: 'page-head' }, h('h1', null, 'System catalog'), seg, h('span', { class: 'spacer' }), refreshButton),
    content);

  async function load() {
    refreshButton.disabled = true;
    try {
      const { status, body } = await api('/api/catalog');
      if (status === 200) { catalog = body; error = null; }
      else error = (body && body.error && body.error.message) || 'The catalog could not be read';
    } catch (e) {
      error = e.message;
    }
    refreshButton.disabled = false;
    draw();
  }

  function browseLink(name) {
    return h('a', { class: 'button', href: '#/query?run=1&sql=' + encodeURIComponent('SELECT * FROM ' + name + ';') }, 'Browse rows');
  }

  function columnsTable(columns) {
    return dataTable(
      [{ name: 'ordinal' }, { name: 'column' }, { name: 'type' }, { name: 'length' }],
      columns.map((c) => [String(c.ordinal), c.name, c.type, c.length ? String(c.length) : '–']),
      { plainHeaders: true });
  }

  function tablesTab() {
    const all = [
      ...catalog.system_tables.map((t) => ({ ...t, system: true })),
      ...catalog.tables.map((t) => ({ ...t, system: false })),
    ];
    const rows = [];
    for (const t of all) {
      const open = expanded.has(t.name);
      rows.push(h('tr', null,
        h('td', { class: 'plain' }, h('button', { class: 'caret-btn', 'aria-label': (open ? 'Hide' : 'Show') + ' columns of ' + t.name,
          onclick: () => { open ? expanded.delete(t.name) : expanded.add(t.name); draw(); } }, open ? '▾' : '▸')),
        h('td', { class: 'num' }, String(t.table_id)),
        h('td', null, t.name, ' ', t.system ? h('span', { class: 'badge system' }, 'system') : null),
        h('td', null, t.file_name),
        h('td', { class: 'num' }, String(t.columns.length)),
        h('td', { class: 'plain' }, t.system ? null : browseLink(t.name))));
      if (open) {
        rows.push(h('tr', { class: 'sub' }, h('td', { colspan: 6 }, h('div', { class: 'inner' }, columnsTable(t.columns)))));
      }
    }
    const head = h('tr', null, ['', 'table_id', 'table_name', 'file_name', 'columns', ''].map((label, i) =>
      h('th', { class: 'plain' + (i === 1 || i === 4 ? ' num' : '') }, label)));
    return h('div', { class: 'card' },
      h('div', { class: 'card-head' }, h('h2', null, plural(catalog.tables.length, 'table')),
        h('span', { class: 'dim small' }, '+ ' + catalog.system_tables.length + ' system tables, which hold the catalog itself')),
      catalog.tables.length === 0 ? h('div', { class: 'empty' }, 'No tables yet. Create one on the ', h('a', { href: '#/query' }, 'Query page'), '.') : null,
      h('div', { class: 'table-wrap' }, h('table', { class: 'data' }, h('thead', null, head), h('tbody', null, rows))));
  }

  // The two catalog tables as the catalog stores them: dabbadb_tables has a row per table,
  // dabbadb_columns a row per column. The rows are rebuilt from the same listing.
  function systemTab(name) {
    const definition = catalog.system_tables.find((t) => t.name === name);
    const columns = definition.columns.map((c) => ({ name: c.name, type_text: c.type_text, numeric: c.type !== 'VARCHAR' && c.type !== 'CHAR' }));
    let rows;
    if (name === 'dabbadb_tables') {
      rows = catalog.tables.map((t) => [String(t.table_id), t.name, t.file_name]);
    } else {
      rows = catalog.tables.flatMap((t) => t.columns.map((c) => [String(t.table_id), c.name, c.type, String(c.length), String(c.ordinal)]));
    }
    return h('div', { class: 'card' },
      h('div', { class: 'card-head' }, h('h2', { class: 'mono' }, name),
        h('span', { class: 'badge system' }, 'system'),
        h('span', { class: 'dim small' }, 'table_id ' + definition.table_id + ' · file "' + definition.file_name + '"')),
      h('div', { class: 'schema-line' }, name + ' (' + definition.columns.map((c) => c.name + ' ' + c.type_text).join(', ') + ')'),
      rows.length ? dataTable(columns, rows, { hideTypes: false }) : h('div', { class: 'empty' }, 'No rows: nothing is registered yet.'),
      h('div', { class: 'table-foot' }, plural(rows.length, 'row') +
        (name === 'dabbadb_columns' ? ' · column_type is shown by name; the catalog stores it as a number.' : '')));
  }

  function draw() {
    seg.querySelectorAll('button').forEach((b) => {
      b.classList.toggle('active', b.dataset.tab === tab);
      b.setAttribute('aria-selected', String(b.dataset.tab === tab));
    });
    if (error) {
      content.replaceChildren(h('div', { class: 'card' }, h('div', { class: 'error-panel' }, h('div', { class: 'title' }, 'Cannot read the catalog'), h('div', null, error))));
    } else if (!catalog) {
      content.replaceChildren(h('div', { class: 'empty' }, 'Loading…'));
    } else {
      content.replaceChildren(tab === 'tables' ? tablesTab() : systemTab(tab));
    }
  }

  draw();
  load();
  connection.listeners.push(load);
}

/* ── start ───────────────────────────────────────────────── */

window.addEventListener('hashchange', route);
route();
checkHealth();
setInterval(checkHealth, 4000);
