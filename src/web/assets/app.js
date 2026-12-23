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
  const [path, queryString] = hash.split('?');
  const [name, ...rest] = path.split('/');
  let sub = '';
  try { sub = decodeURIComponent(rest.join('/')); } catch (e) { /* malformed: ignore */ }
  const page = pages[name] ? name : 'query';
  const params = new URLSearchParams(queryString || '');

  document.querySelectorAll('.tabs a').forEach((a) => {
    a.classList.toggle('active', a.dataset.route === page);
  });
  if (disposePage) disposePage();
  connection.listeners.length = 0;
  const view = document.getElementById('view');
  view.replaceChildren();
  disposePage = pages[page](view, params, sub) || null;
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

  const disposeComplete = attachAutocomplete(editor, () => tables);
  editor.addEventListener('focus', () => loadTables()); // the schema may have changed elsewhere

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
  return disposeComplete;
}

/* ── Catalog page ────────────────────────────────────────── */
// #/catalog          a grid of the user's tables
// #/catalog/<table>  one table: its columns, a CREATE TABLE statement and shortcuts

const TYPE_KINDS = {
  INT32: ['number', '#'], INT64: ['number', '#'], DOUBLE: ['number', '1.5'],
  VARCHAR: ['text', 'Aa'], CHAR: ['text', 'Aa'], BOOLEAN: ['bool', '✓'],
};

function typeKind(column) { return TYPE_KINDS[column.type] || ['other', '?']; }

function typeChip(column) {
  const [kind, glyph] = typeKind(column);
  return h('span', { class: 'type-chip ' + kind, title: column.type_text }, h('span', { class: 'glyph' }, glyph), column.type_text);
}

// The type as the SQL parser spells it, so the generated statement can be pasted back.
function sqlType(column) {
  if (column.type === 'INT32') return 'INT';
  if (column.type === 'INT64') return 'BIGINT';
  return column.type_text;
}

function createStatement(table) {
  return 'CREATE TABLE ' + table.name + ' (\n' +
    table.columns.map((c) => '  ' + c.name + ' ' + sqlType(c)).join(',\n') + '\n);';
}

function queryLink(sql, run) {
  return '#/query?' + (run ? 'run=1&' : '') + 'sql=' + encodeURIComponent(sql);
}

function copyButton(label, text) {
  const button = h('button', { class: 'button' }, label);
  button.addEventListener('click', async () => {
    try { await navigator.clipboard.writeText(text); button.textContent = 'Copied ✓'; }
    catch (e) { button.textContent = 'Copy failed'; }
    setTimeout(() => { button.textContent = label; }, 1400);
  });
  return button;
}

function renderCatalog(root, params, selected) {
  let catalog = null;
  let error = null;
  let filter = '';
  const content = h('div', null);
  const refreshButton = h('button', { onclick: load, title: 'Reload the catalog' }, '↻ Refresh');
  root.append(content);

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

  function matches(table) {
    const needle = filter.trim().toLowerCase();
    return !needle || table.name.toLowerCase().includes(needle) ||
      table.columns.some((c) => c.name.toLowerCase().includes(needle));
  }

  function searchBox(onInput, placeholder) {
    const input = h('input', { type: 'search', class: 'search', placeholder, value: filter, 'aria-label': placeholder });
    input.addEventListener('input', () => { filter = input.value; onInput(); });
    return input;
  }

  /* — the grid of tables — */

  function tableCard(table) {
    const shown = table.columns.slice(0, 4);
    const more = table.columns.length - shown.length;
    return h('a', { class: 'table-card', href: '#/catalog/' + encodeURIComponent(table.name) },
      h('div', { class: 'tc-top' }, h('span', { class: 'tc-icon' }, '▦'), h('span', { class: 'tc-name' }, table.name)),
      h('div', { class: 'tc-cols' }, shown.map((c) => h('span', { class: 'col-pill ' + typeKind(c)[0], title: c.type_text }, c.name)),
        more > 0 ? h('span', { class: 'col-pill more' }, '+' + more) : null),
      h('div', { class: 'tc-foot' }, h('span', null, plural(table.columns.length, 'column')), h('span', { class: 'tc-open' }, 'Open →')));
  }

  function gridView() {
    const grid = h('div', { class: 'card-grid' });
    const count = h('span', { class: 'dim small' });
    function fill() {
      const visible = catalog.tables.filter(matches);
      count.textContent = filter ? visible.length + ' of ' + catalog.tables.length : plural(catalog.tables.length, 'table');
      grid.replaceChildren(...visible.map(tableCard));
      if (catalog.tables.length && !visible.length) {
        grid.replaceChildren(h('div', { class: 'empty wide' }, 'Nothing matches “' + filter + '”.'));
      }
    }
    fill();
    if (!catalog.tables.length) {
      return h('div', null,
        h('div', { class: 'page-head' }, h('h1', null, 'Tables'), h('span', { class: 'spacer' }), refreshButton),
        h('div', { class: 'card hero-empty' },
          h('div', { class: 'big' }, '▦'),
          h('h2', null, 'No tables yet'),
          h('p', { class: 'dim' }, 'Tables you create show up here, with their columns and types.'),
          h('a', { class: 'button primary', href: queryLink('CREATE TABLE people (id INT, name VARCHAR(20));') }, 'Create your first table')));
    }
    return h('div', null,
      h('div', { class: 'page-head' }, h('h1', null, 'Tables'), count, h('span', { class: 'spacer' }),
        searchBox(fill, 'Search tables or columns…'), refreshButton),
      grid);
  }

  /* — one table — */

  function railList(current) {
    const list = h('nav', { class: 'rail-list', 'aria-label': 'Tables' });
    function fill() {
      const visible = catalog.tables.filter(matches);
      list.replaceChildren(...visible.map((t) =>
        h('a', { class: 'rail-item' + (t.name === current ? ' active' : ''), href: '#/catalog/' + encodeURIComponent(t.name) },
          h('span', { class: 'rail-name' }, t.name), h('span', { class: 'rail-n' }, String(t.columns.length)))));
      if (!visible.length) list.replaceChildren(h('div', { class: 'dim small rail-empty' }, 'No match'));
    }
    fill();
    return h('aside', { class: 'rail' },
      h('a', { class: 'back', href: '#/catalog' }, '← All tables'),
      searchBox(fill, 'Filter…'),
      list);
  }

  function detailView(table) {
    const maxLength = Math.max(1, ...table.columns.map((c) => c.length || 0));
    const ddl = createStatement(table);
    const names = table.columns.map((c) => c.name).join(', ');

    const rows = table.columns.map((c) => h('div', { class: 'col-row' },
      h('span', { class: 'col-ord' }, String(c.ordinal + 1)),
      h('span', { class: 'col-name' }, c.name),
      typeChip(c),
      c.length
        ? h('span', { class: 'col-len', title: 'Maximum length: ' + c.length },
            h('span', { class: 'bar' }, h('span', { style: 'width:' + Math.max(6, Math.round(100 * c.length / maxLength)) + '%' })), c.length + ' chars')
        : h('span', { class: 'col-len dim' }, c.type === 'DOUBLE' || c.type === 'BOOLEAN' ? 'fixed size' : '')));

    return h('div', { class: 'detail-layout' },
      railList(table.name),
      h('section', { class: 'detail' },
        h('div', { class: 'crumbs' }, h('a', { href: '#/catalog' }, 'Catalog'), ' / ', h('strong', null, table.name)),
        h('div', { class: 'detail-head' },
          h('div', null,
            h('h1', { class: 'mono' }, table.name),
            h('div', { class: 'facts dim small' },
              h('span', null, plural(table.columns.length, 'column')),
              h('span', null, 'id ' + table.table_id),
              h('span', null, 'file ', h('code', null, table.file_name)))),
          h('span', { class: 'spacer' }),
          h('a', { class: 'button primary', href: queryLink('SELECT * FROM ' + table.name + ';', true) }, '▶ Browse rows'),
          h('a', { class: 'button', href: queryLink('INSERT INTO ' + table.name + ' (' + names + ')\nVALUES (' + table.columns.map((c) => typeKind(c)[0] === 'text' ? "''" : typeKind(c)[0] === 'bool' ? 'FALSE' : '0').join(', ') + ');') }, '+ Insert row'),
          refreshButton),
        h('div', { class: 'card' },
          h('div', { class: 'card-head' }, h('h2', null, 'Columns')),
          h('div', { class: 'col-list' }, rows)),
        h('div', { class: 'card' },
          h('div', { class: 'card-head' }, h('h2', null, 'Definition'), h('span', { class: 'spacer' }),
            copyButton('Copy SQL', ddl)),
          h('pre', { class: 'ddl' }, ddl))));
  }

  function draw() {
    if (error) {
      content.replaceChildren(h('div', { class: 'page-head' }, h('h1', null, 'Tables'), h('span', { class: 'spacer' }), refreshButton),
        h('div', { class: 'card' }, h('div', { class: 'error-panel' }, h('div', { class: 'title' }, 'Cannot read the catalog'), h('div', null, error))));
    } else if (!catalog) {
      content.replaceChildren(h('div', { class: 'empty' }, 'Loading…'));
    } else if (selected) {
      const table = catalog.tables.find((t) => t.name === selected);
      content.replaceChildren(table ? detailView(table) : h('div', { class: 'card hero-empty' },
        h('div', { class: 'big' }, '?'), h('h2', null, 'No table named “' + selected + '”'),
        h('p', { class: 'dim' }, 'It may have been dropped, or never existed.'),
        h('a', { class: 'button primary', href: '#/catalog' }, '← All tables')));
    } else {
      content.replaceChildren(gridView());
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
